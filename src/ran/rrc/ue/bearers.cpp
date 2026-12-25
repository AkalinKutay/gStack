#include "ran/rrc/ue/bearers.h"

#include <algorithm>
#include <array>
#include <bit>
#include <tuple>
#include <utility>

namespace gstack::ran::rrc {
namespace {

constexpr uint8_t kVoice = 1, kImsSignalling = 5;  // 5QIs

// The longest time that four transmissions take (ran-protocols.md 2.4.1). A GBR flow whose delay
// budget is shorter cannot be kept.
constexpr uint16_t kHarqMs = 21;

// RLC UM where a loss is better than the wait for a retransmission (6.8.2).
bool uses_um(const FlowQos& qos) { return qos.gbr && qos.per_exponent <= 3; }

// ran-protocols.md 3.6, 6.8.2
constexpr RlcConfig kAm{.mode = RlcConfig::Mode::Am,
                        .sn_bits = 18,
                        .t_poll_retransmit_ms = 45,
                        .poll_pdu = 64,
                        .poll_byte = 500'000,
                        .max_retx_threshold = 32,
                        .t_reassembly_ms = 35,
                        .t_status_prohibit_ms = 10,
                        .discard_ms = 0};

uint16_t discard_ms(const FlowQos& qos) {
  if (qos.five_qi == kImsSignalling) return kInf16;
  if (!qos.gbr) return 150;
  // The largest value of discardTimer (TS 38.331 V17.18.0 6.3.2) within the delay budget
  constexpr std::array<uint16_t, 15> kValues{1500, 750, 500, 300, 250, 200, 150, 100,
                                             75,   60,  50,  40,  30,  20,  10};
  const auto* const value = std::find_if(kValues.begin(), kValues.end(),
                                         [&](uint16_t ms) { return ms <= qos.an_pdb_ms; });
  return value != kValues.end() ? *value : kValues.back();
}

RlcConfig rlc_of(const FlowQos& qos, const UeCapabilities& capabilities) {
  if (!uses_um(qos)) return kAm;
  RlcConfig rlc{};
  rlc.mode = RlcConfig::Mode::Um;
  rlc.sn_bits = qos.five_qi == kVoice && capabilities.um_short_sn ? 6 : 12;
  rlc.t_reassembly_ms = 35;
  rlc.discard_ms = discard_ms(qos);
  return rlc;
}

PdcpConfig pdcp_of(const FlowQos& qos, const BearerRules& rules) {
  const bool um = uses_um(qos);
  PdcpConfig pdcp{};
  pdcp.sn_bits = um ? 12 : 18;
  pdcp.rlc_am = pdcp.status_report_required = !um;
  pdcp.discard_ms = discard_ms(qos);
  pdcp.t_reordering_ms = um ? 40 : 80;
  if (qos.five_qi == kVoice && um && rules.header_compression && rules.capabilities.rohc_rtp &&
      rules.capabilities.rohc_max_contexts > 0) {  // 4.6
    pdcp.rohc_max_cid =
        static_cast<uint8_t>(std::min<uint16_t>(15, rules.capabilities.rohc_max_contexts));
    pdcp.rohc_rtp = true;
    pdcp.rohc_udp = rules.capabilities.rohc_udp;
  }
  return pdcp;
}

bool same_rohc(const PdcpConfig& a, const PdcpConfig& b) {
  return a.rohc_max_cid == b.rohc_max_cid && a.rohc_rtp == b.rohc_rtp && a.rohc_udp == b.rohc_udp;
}

// PER as a number that can be compared
double error_rate(const FlowQos& qos) {
  double rate = qos.per_scalar;
  for (uint8_t i = 0; i < qos.per_exponent; ++i) rate /= 10;
  return rate;
}

FlowQos strictest(const std::vector<QosFlowSetup>& flows) {
  FlowQos all = flows.front().qos;
  for (size_t i = 1; i < flows.size(); ++i) {
    const FlowQos& qos = flows[i].qos;
    if (qos.priority_level < all.priority_level) {
      all.five_qi = qos.five_qi;
      all.priority_level = qos.priority_level;
    }
    all.an_pdb_ms = std::min(all.an_pdb_ms, qos.an_pdb_ms);
    if (error_rate(qos) < error_rate(all)) {
      all.per_scalar = qos.per_scalar;
      all.per_exponent = qos.per_exponent;
    }
  }
  return all;
}

uint64_t mask_of(const std::vector<QosFlowSetup>& flows) {
  uint64_t mask = 0;
  for (const QosFlowSetup& flow : flows) mask |= uint64_t{1} << flow.qfi;
  return mask;
}

template <class Item, class Id>
bool is_repeated(const std::vector<Item>& items, Id Item::*id, Id value) {
  return std::count_if(items.begin(), items.end(),
                       [&](const Item& item) { return item.*id == value; }) > 1;
}

// Whether two non-GBR flows of a session go on one DRB (ran-protocols.md 5).
bool share_drb(const FlowQos& a, const FlowQos& b) {
  return !a.gbr && !b.gbr && a.priority_level == b.priority_level &&
         (a.five_qi == kImsSignalling) == (b.five_qi == kImsSignalling);
}

constexpr NgapCause kNoResources = radio_cause(RadioNetworkCause::RadioResourcesNotAvailable);

}  // namespace

// --- Bearers ----------------------------------------------------------------------------------

Session* Bearers::find_session(PduSessionId id) {
  const auto it = std::find_if(sessions.begin(), sessions.end(),
                               [&](const Session& session) { return session.id == id; });
  return it == sessions.end() ? nullptr : &*it;
}
const Session* Bearers::find_session(PduSessionId id) const {
  const auto it = std::find_if(sessions.begin(), sessions.end(),
                               [&](const Session& session) { return session.id == id; });
  return it == sessions.end() ? nullptr : &*it;
}
Drb* Bearers::find_drb(DrbId id) {
  const auto it =
      std::find_if(drbs.begin(), drbs.end(), [&](const Drb& drb) { return drb.config.id == id; });
  return it == drbs.end() ? nullptr : &*it;
}
const Drb* Bearers::find_drb(DrbId id) const {
  const auto it =
      std::find_if(drbs.begin(), drbs.end(), [&](const Drb& drb) { return drb.config.id == id; });
  return it == drbs.end() ? nullptr : &*it;
}
const Drb* Bearers::find_flow(PduSessionId session, Qfi qfi) const {
  const auto it = std::find_if(drbs.begin(), drbs.end(), [&](const Drb& drb) {
    return drb.config.session == session &&
           std::any_of(drb.flows.begin(), drb.flows.end(),
                       [&](const QosFlowSetup& flow) { return flow.qfi == qfi; });
  });
  return it == drbs.end() ? nullptr : &*it;
}
std::vector<PduSessionId> Bearers::session_ids() const {
  std::vector<PduSessionId> ids;
  ids.reserve(sessions.size());
  for (const Session& session : sessions) ids.push_back(session.id);
  return ids;
}
bool Bearers::has_gbr() const {
  return std::any_of(drbs.begin(), drbs.end(), [](const Drb& drb) { return drb.qos.gbr; });
}

LogicalChannelConfig channel_of(const Drb& drb) {
  const FlowQos& qos = drb.qos;
  LogicalChannelConfig channel{};
  channel.lcid = drb_lcid(drb.config.id);
  channel.drb = drb.config.id;
  channel.epoch = drb.epoch;
  channel.rlc = drb.rlc;
  // ran-protocols.md 2.8, 6.8.2. LCP of the UE: SRB1 1, SRB2 3, IMS signalling 4, GBR 5 and 6, the
  // others from 8 on, spread over the priority levels 1-127 of TS 23.501.
  if (qos.five_qi == kImsSignalling) {
    channel.priority = 4;
    channel.lcg = 1;
  } else if (qos.gbr) {
    channel.priority = qos.five_qi == kVoice ? 5 : 6;
    channel.lcg = qos.five_qi == kVoice ? 2 : 3;
  } else {
    channel.priority = static_cast<uint8_t>(std::min(8 + (qos.priority_level - 1) / 15, 16));
    channel.lcg = 4;
  }
  // The smallest prioritisedBitRate that has room for the GFBR (6.8.2)
  channel.pbr_kbyte_s = 8;
  while (qos.gbr && channel.pbr_kbyte_s < 65536 &&
         uint64_t{8000} * channel.pbr_kbyte_s < qos.gfbr_ul) {
    channel.pbr_kbyte_s *= 2;
  }
  channel.bsd_ms = 100;
  channel.integrity = drb.config.integrity;
  channel.qos = qos;
  return channel;
}

// --- BearerPlan -------------------------------------------------------------------------------

BearerPlan::BearerPlan(Bearers held, uint32_t used_ids, const BearerRules& rules)
    : bearers_(std::move(held)), used_ids_(used_ids), rules_(rules) {}

std::vector<SessionResult> BearerPlan::set_up(const std::vector<SessionSetup>& sessions) {
  std::vector<SessionResult> results;
  results.reserve(sessions.size());
  for (const SessionSetup& session : sessions) {
    results.push_back(set_up(session, is_repeated(sessions, &SessionSetup::id, session.id)));
  }
  return results;
}

std::vector<SessionResult> BearerPlan::modify(const std::vector<SessionModify>& sessions) {
  std::vector<SessionResult> results;
  results.reserve(sessions.size());
  for (const SessionModify& session : sessions) {
    results.push_back(modify(session, is_repeated(sessions, &SessionModify::id, session.id)));
  }
  return results;
}

SessionResult BearerPlan::set_up(const SessionSetup& request, bool repeated) {
  SessionResult result{};
  result.id = request.id;
  const auto fail = [&](RadioNetworkCause cause) {
    result.cause = radio_cause(cause);
    return result;
  };
  if (repeated || bearers_.find_session(request.id) != nullptr) {  // TS 38.413 8.2.1.4
    return fail(RadioNetworkCause::MultiplePduSessionIdInstances);
  }
  const auto& slices = rules_.cell.slices;
  if (std::none_of(slices.begin(), slices.end(), [&](const Snssai& slice) {
        return slice.sst == request.snssai.sst && slice.has_sd == request.snssai.has_sd &&
               (!slice.has_sd || slice.sd == request.snssai.sd);
      })) {
    return fail(RadioNetworkCause::SliceNotSupported);
  }
  Session session{};
  session.id = request.id;
  session.ul = request.ul;
  session.ambr = request.ambr;
  if (const Failure failure = protect(session, request.security)) {
    result.cause = *failure;
    return result;
  }

  add_flows(session, request.flows, result);
  if (result.flows.empty()) {
    result.cause = result.failed.empty() ? kNoResources : result.failed.front().cause;
    result.failed.clear();
    return result;
  }
  session.dl_teid = rules_.new_teid(request.id);
  bearers_.sessions.push_back(session);
  result.ok = true;
  result.dl = {.peer = rules_.n3_address, .teid = session.dl_teid};
  result.security_reported =
      request.security && (request.security->integrity == UpPolicy::Preferred ||
                           request.security->confidentiality == UpPolicy::Preferred);
  result.integrity_on = session.integrity;
  result.confidentiality_on = session.cipher;
  return result;
}

// ran-protocols.md 6.7. A null algorithm protects nothing, and NIA0 is not for the user plane
// (TS 33.501 5.3.3).
BearerPlan::Failure BearerPlan::protect(Session& session,
                                        const std::optional<SecurityPolicy>& policy) const {
  const bool can_cipher = rules_.security.nea != NeaId::Nea0;
  const bool can_protect = rules_.security.nia != NiaId::Nia0;
  if (!policy) {
    session.cipher = can_cipher;
    session.integrity = false;
    return std::nullopt;
  }
  if (policy->integrity == UpPolicy::Required && !can_protect) {
    return radio_cause(RadioNetworkCause::UpIntegrityNotPossible);
  }
  if (policy->confidentiality == UpPolicy::Required && !can_cipher) {
    return radio_cause(RadioNetworkCause::UpConfidentialityNotPossible);
  }
  session.cipher = policy->confidentiality != UpPolicy::NotNeeded && can_cipher;
  // Preferred: not at the price of the rate, which is 64 kbit/s in a UE with a limit.
  const bool limited = policy->max_integrity_kbps_ul != 0 || policy->max_integrity_kbps_dl != 0;
  session.integrity = policy->integrity == UpPolicy::Required ||
                      (policy->integrity == UpPolicy::Preferred && can_protect && !limited);
  session.max_integrity_kbps_ul = policy->max_integrity_kbps_ul;
  session.max_integrity_kbps_dl = policy->max_integrity_kbps_dl;
  return std::nullopt;
}

// The flows of a new session. Non-GBR flows of one kind get one DRB; the one with the first of
// them, which is the flow of the default QoS rule, is the default DRB.
void BearerPlan::add_flows(const Session& session, std::vector<QosFlowSetup> flows,
                           SessionResult& result) {
  const auto finish = [&](const std::vector<QosFlowSetup>& done, const Failure& failure) {
    for (const QosFlowSetup& flow : done) {
      if (failure) {
        result.failed.push_back({flow.qfi, *failure});
      } else {
        result.flows.push_back(flow.qfi);
      }
    }
  };
  std::vector<QosFlowSetup> repeated;
  for (const QosFlowSetup& flow : flows) {
    if (is_repeated(flows, &QosFlowSetup::qfi, flow.qfi)) repeated.push_back(flow);
  }
  finish(repeated, radio_cause(RadioNetworkCause::MultipleQosFlowIdInstances));
  std::erase_if(flows, [&](const QosFlowSetup& flow) {
    return std::any_of(repeated.begin(), repeated.end(),
                       [&](const QosFlowSetup& other) { return other.qfi == flow.qfi; });
  });

  bool has_default = false;
  while (!flows.empty()) {
    std::vector<QosFlowSetup> together{flows.front()};
    flows.erase(flows.begin());
    const QosFlowSetup first = together.front();
    if (first.qos.gbr) {
      finish(together, add_flow(session, first));
      continue;
    }
    for (const QosFlowSetup& flow : flows) {
      if (share_drb(first.qos, flow.qos)) together.push_back(flow);
    }
    std::erase_if(flows, [&](const QosFlowSetup& flow) { return share_drb(first.qos, flow.qos); });
    const Failure failure = add_drb(session, together, !has_default);
    has_default = has_default || !failure;
    finish(together, failure);
  }
}

BearerPlan::Failure BearerPlan::check_rates(const Session& session,
                                            const QosFlowSetup& flow) const {
  const FlowQos& qos = flow.qos;
  if (qos.an_pdb_ms < kHarqMs) return radio_cause(RadioNetworkCause::NotSupported5qi);
  const auto exceeds = [&](uint64_t gfbr, uint32_t limit_kbps) {
    return session.integrity && limit_kbps != 0 && gfbr > uint64_t{1000} * limit_kbps;
  };
  if (exceeds(qos.gfbr_ul, session.max_integrity_kbps_ul) ||
      exceeds(qos.gfbr_dl, session.max_integrity_kbps_dl) ||
      !rules_.admit(bearers_, session.id, flow)) {
    return kNoResources;
  }
  return std::nullopt;
}

// A flow that its session has not had yet
BearerPlan::Failure BearerPlan::add_flow(const Session& session, const QosFlowSetup& flow) {
  if (flow.qos.gbr) {
    if (const Failure failure = check_rates(session, flow)) return failure;
    return add_drb(session, {flow}, false);
  }
  bool has_default = false;
  for (Drb& drb : bearers_.drbs) {
    if (drb.config.session != session.id) continue;
    has_default = has_default || drb.config.sdap.default_drb;
    // Without the SDAP header the UE could not tell which of the flows a packet is of.
    if (!drb.config.sdap.ul_header || !share_drb(drb.qos, flow.qos)) continue;
    drb.flows.push_back(flow);
    drb.config.sdap.qfi_mask = mask_of(drb.flows);
    drb.qos = strictest(drb.flows);
    return std::nullopt;
  }
  return add_drb(session, {flow}, !has_default);
}

// TS 38.413 8.2.3.2: the new parameters take the place of all old ones. The flow stays on its DRB,
// so what is fixed there cannot change (ran-protocols.md 6.8.3).
BearerPlan::Failure BearerPlan::change_flow(const Session& session, Drb& drb,
                                            const QosFlowSetup& flow) {
  const RlcConfig rlc = rlc_of(flow.qos, rules_.capabilities);
  const PdcpConfig pdcp = pdcp_of(flow.qos, rules_);
  if (flow.qos.gbr != drb.qos.gbr || rlc.mode != drb.rlc.mode || rlc.sn_bits != drb.rlc.sn_bits ||
      pdcp.sn_bits != drb.config.pdcp.sn_bits || !same_rohc(pdcp, drb.config.pdcp) ||
      (drb.flows.size() > 1 && !share_drb(drb.qos, flow.qos))) {
    return radio_cause(RadioNetworkCause::NotSupported5qi);
  }
  if (flow.qos.gbr) {
    if (const Failure failure = check_rates(session, flow)) return failure;
  }
  *std::find_if(drb.flows.begin(), drb.flows.end(),
                [&](const QosFlowSetup& other) { return other.qfi == flow.qfi; }) = flow;
  drb.qos = strictest(drb.flows);
  drb.rlc.discard_ms = rlc_of(drb.qos, rules_.capabilities).discard_ms;
  drb.config.pdcp.discard_ms = discard_ms(drb.qos);
  return std::nullopt;
}

std::optional<DrbId> BearerPlan::take_id() {
  if (bearers_.drbs.size() >= kMaxDrb) return std::nullopt;
  for (DrbId id = 1; id <= kLastDrbId; ++id) {
    if ((used_ids_ & bit_of(id)) != 0) continue;
    used_ids_ |= bit_of(id);
    return id;
  }
  out_of_ids_ = true;
  return std::nullopt;
}

Drb BearerPlan::make_drb(DrbId id, const Session& session, const std::vector<QosFlowSetup>& flows,
                         bool default_drb) const {
  const FlowQos qos = strictest(flows);
  Drb drb{.config = {.id = id,
                     .session = session.id,
                     .pdcp = pdcp_of(qos, rules_),
                     .sdap = {.default_drb = default_drb,
                              .ul_header = default_drb || flows.size() > 1,
                              .dl_header = false,
                              .qfi_mask = mask_of(flows)},
                     .cipher = session.cipher,
                     .integrity = session.integrity},
          .rlc = rlc_of(qos, rules_.capabilities),
          .qos = qos,
          .epoch = 0,
          .flows = flows};
  drb.config.pdcp.sdap_ul_header = drb.config.sdap.ul_header;
  drb.config.pdcp.sdap_dl_header = drb.config.sdap.dl_header;
  return drb;
}

BearerPlan::Failure BearerPlan::add_drb(const Session& session,
                                        const std::vector<QosFlowSetup>& flows, bool default_drb) {
  const std::optional<DrbId> id = take_id();
  if (!id) return kNoResources;
  bearers_.drbs.push_back(make_drb(*id, session, flows, default_drb));
  return std::nullopt;
}

void BearerPlan::remove_flow(Drb& drb, Qfi qfi) {
  std::erase_if(drb.flows, [&](const QosFlowSetup& flow) { return flow.qfi == qfi; });
  if (!drb.flows.empty()) {
    drb.config.sdap.qfi_mask = mask_of(drb.flows);
    drb.qos = strictest(drb.flows);
    return;
  }
  // Neither the default DRB nor the last one of the UE goes without its session (6.8.3).
  if (drb.config.sdap.default_drb || bearers_.drbs.size() == 1) return;
  const DrbId id = drb.config.id;
  std::erase_if(bearers_.drbs, [&](const Drb& other) { return other.config.id == id; });
}

std::vector<QosFlowCause> BearerPlan::release_flows(PduSessionId id,
                                                    const std::vector<QosFlowCause>& flows) {
  std::vector<QosFlowCause> released;
  for (const QosFlowCause& flow : flows) {
    const Drb* const drb = bearers_.find_flow(id, flow.qfi);
    if (drb == nullptr) continue;
    remove_flow(*bearers_.find_drb(drb->config.id), flow.qfi);
    released.push_back(flow);
  }
  return released;
}

SessionResult BearerPlan::modify(const SessionModify& request, bool repeated) {
  SessionResult result{};
  result.id = request.id;
  if (repeated) {  // TS 38.413 8.2.3.4
    result.cause = radio_cause(RadioNetworkCause::MultiplePduSessionIdInstances);
    return result;
  }
  Session* const session = bearers_.find_session(request.id);
  if (session == nullptr) {
    result.cause = radio_cause(RadioNetworkCause::UnknownPduSessionId);
    return result;
  }
  bool done = request.ambr || request.ul || request.security || !request.release.empty();
  if (request.ambr) session->ambr = request.ambr;
  if (request.ul) session->ul = *request.ul;
  if (request.security) {  // only the rates may change (8.2.3.2)
    session->max_integrity_kbps_ul = request.security->max_integrity_kbps_ul;
    session->max_integrity_kbps_dl = request.security->max_integrity_kbps_dl;
  }

  // A flow that shall be changed and released stays as it is, and so does one that is there twice
  // (8.2.3.4).
  std::vector<QosFlowCause> release = request.release;
  std::vector<const QosFlowSetup*> wanted;
  for (const QosFlowSetup& flow : request.add_or_modify) {
    const auto same = [&](const QosFlowCause& other) { return other.qfi == flow.qfi; };
    if (std::any_of(release.begin(), release.end(), same) ||
        is_repeated(request.add_or_modify, &QosFlowSetup::qfi, flow.qfi)) {
      result.failed.push_back(
          {flow.qfi, radio_cause(RadioNetworkCause::MultipleQosFlowIdInstances)});
    } else {
      wanted.push_back(&flow);
    }
  }
  std::erase_if(release, [&](const QosFlowCause& flow) {
    return std::any_of(result.failed.begin(), result.failed.end(),
                       [&](const QosFlowCause& other) { return other.qfi == flow.qfi; });
  });
  // First, so that what the released flows had is free for the new ones
  release_flows(request.id, release);
  for (const QosFlowSetup* const flow : wanted) {
    const Drb* const drb = bearers_.find_flow(request.id, flow->qfi);
    const Failure failure = drb != nullptr
                                ? change_flow(*session, *bearers_.find_drb(drb->config.id), *flow)
                                : add_flow(*session, *flow);
    if (failure) {
      result.failed.push_back({flow->qfi, *failure});
    } else {
      result.flows.push_back(flow->qfi);
      done = true;
    }
  }
  result.ok = done || result.failed.empty();
  if (!result.ok) result.cause = result.failed.front().cause;
  return result;
}

bool BearerPlan::release(PduSessionId id) {
  std::erase_if(bearers_.drbs, [&](const Drb& drb) { return drb.config.session == id; });
  return std::erase_if(bearers_.sessions, [&](const Session& other) { return other.id == id; }) > 0;
}

bool BearerPlan::replace(DrbId id) {
  Drb* const old = bearers_.find_drb(id);
  if (old == nullptr) return false;
  const std::optional<DrbId> next = take_id();
  if (!next) return false;
  Drb replacement = *old;
  replacement.config.id = *next;
  replacement.epoch = 0;
  *bearers_.find_drb(id) = std::move(replacement);
  return true;
}

}  // namespace gstack::ran::rrc
