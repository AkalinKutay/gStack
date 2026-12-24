#include "core/smf/session/messages.h"

#include <array>
#include <utility>

#include "core/nas/codec.h"
#include "core/smf/session/flow_lists.h"

namespace gstack::core::smf {
namespace {

// TS 24.501 V17.18.1 9.11.4.13: a rule has up to 15 filters of up to 81 octets. 9.11.4.12: a flow
// description has up to 7 parameters of up to 5 octets.
constexpr size_t kMaxRuleSize = 1280;
constexpr size_t kMaxFlowSize = 48;

// For messages whose contents do not depend on another module.
template <class Message>
Bytes encoded(const Message& message) {
  Bytes out;
  const Result<void> result = nas::append(message, out);
  GSTACK_ASSERT(result && "5GSM message without a coding");
  return out;
}

Result<Bytes> encode_rules(std::span<const nas::QosRule> rules) {
  Bytes out(rules.size() * kMaxRuleSize);
  const Result<size_t> size = nas::encode_qos_rules(rules, Direction::dl, out);
  if (!size) {
    return size.error();
  }
  out.resize(size.value());
  return out;
}

Result<Bytes> encode_flows(std::span<const nas::QosFlowDescription> flows) {
  Bytes out(flows.size() * kMaxFlowSize);
  const Result<size_t> size = nas::encode_qos_flow_descriptions(flows, Direction::dl, out);
  if (!size) {
    return size.error();
  }
  out.resize(size.value());
  return out;
}

std::array<uint8_t, 4> octets_of(Ipv4 address) {
  return {static_cast<uint8_t>(address.addr >> 24), static_cast<uint8_t>(address.addr >> 16),
          static_cast<uint8_t>(address.addr >> 8), static_cast<uint8_t>(address.addr)};
}

}  // namespace

PcoRequest read_pco(const nas::Pco& pco) {
  PcoRequest request;
  nas::PcoReader reader(pco, Direction::ul);
  nas::PcoUnit unit;
  while (reader.next(unit)) {
    switch (unit.id) {
      case nas::PcoId::dns_ipv4:
        request.dns = true;
        break;
      case nas::PcoId::ipv4_link_mtu:
        request.mtu = true;
        break;
      // Either request obliges the SMF to give an address (TS 24.501 V17.18.1 6.4.1.3).
      case nas::PcoId::pcscf_ipv4:
      case nas::PcoId::pcscf_ipv6:
        request.pcscf = true;
        break;
      case nas::PcoId::pcscf_reselection_support:
        request.pcscf_reselection = true;
        break;
      case nas::PcoId::ims_signalling_flag:
        request.ims_signalling = true;
        break;
      default:
        break;
    }
  }
  return request;
}

Bytes make_pco(std::span<const Ipv4> dns, std::optional<uint16_t> mtu, std::optional<Ipv4> pcscf) {
  if (dns.empty() && !mtu && !pcscf) {
    return {};
  }
  // The units are views of these.
  std::vector<std::array<uint8_t, 4>> addresses;
  addresses.reserve(dns.size() + 1);
  std::array<uint8_t, 2> mtu_octets{};
  std::vector<nas::PcoUnit> units;
  for (const Ipv4 address : dns) {
    units.push_back({nas::PcoId::dns_ipv4, BytesView(addresses.emplace_back(octets_of(address)))});
  }
  if (pcscf) {
    units.push_back({nas::PcoId::pcscf_ipv4, BytesView(addresses.emplace_back(octets_of(*pcscf)))});
  }
  if (mtu) {
    mtu_octets = {static_cast<uint8_t>(*mtu >> 8), static_cast<uint8_t>(*mtu)};
    units.push_back({nas::PcoId::ipv4_link_mtu, BytesView(mtu_octets)});
  }
  Bytes out(1 + units.size() * 7);
  const Result<size_t> size = nas::encode_pco(units, Direction::dl, out);
  GSTACK_ASSERT(size && "PCO without a coding");
  out.resize(size.value());
  return out;
}

Bytes make_establishment_accept(const Session& session, const AcceptOptions& options) {
  const QosFlow& flow = session.flows.front();
  nas::QosRule rule;
  rule.id = 1;
  rule.is_default = true;
  nas::PacketFilter everything;
  everything.id = 1;
  everything.match_all = true;
  rule.filters.push_back(everything);
  rule.precedence = uint8_t{255};
  rule.qfi = flow.qfi;
  const Result<Bytes> rules = encode_rules({&rule, 1});
  nas::QosFlowDescription description;
  description.qfi = flow.qfi;
  description.five_qi = flow.five_qi;
  const Result<Bytes> flows = encode_flows({&description, 1});
  GSTACK_ASSERT(rules && flows && "default flow without a coding");

  nas::EstablishmentAccept accept;
  accept.header = {session.key.pdu_session_id, session.establishment_pti};
  accept.authorized_qos_rules = BytesView(rules.value());
  accept.session_ambr = session.session_ambr;
  if (options.only_ipv4) {
    accept.cause = nas::SmCause::ipv4_only_allowed;
  }
  accept.pdu_address = nas::PduAddress{PduSessionType::ipv4, session.ue_ip, {}, {}};
  accept.snssai = nas::SliceId{session.snssai, {}};
  if (options.always_on_requested) {
    accept.always_on = nas::AlwaysOnIndication::not_allowed;
  }
  accept.authorized_qos_flow_descriptions = BytesView(flows.value());
  if (!options.pco.empty()) {
    accept.pco = nas::Pco{options.pco};
  }
  accept.dnn = nas::Dnn::from(session.dnn);
  return encoded(accept);
}

Bytes make_establishment_reject(nas::SmHeader header, nas::SmCause cause,
                                std::optional<std::chrono::seconds> back_off) {
  nas::EstablishmentReject reject;
  reject.header = header;
  reject.cause = cause;
  if (back_off) {
    reject.back_off_timer = nas::GprsTimer3::at_most(*back_off);
  }
  if (cause == nas::SmCause::ssc_mode_not_supported) {
    reject.allowed_ssc_modes = nas::AllowedSscModes{true, false, false};
  }
  return encoded(reject);
}

Bytes make_modification_reject(nas::SmHeader header, nas::SmCause cause) {
  nas::ModificationReject reject;
  reject.header = header;
  reject.cause = cause;
  return encoded(reject);
}

Bytes make_release_reject(nas::SmHeader header, nas::SmCause cause) {
  nas::ReleaseReject reject;
  reject.header = header;
  reject.cause = cause;
  return encoded(reject);
}

Bytes make_release_command(nas::SmHeader header, nas::SmCause cause) {
  nas::ReleaseCommand command;
  command.header = header;
  command.cause = cause;
  return encoded(command);
}

Bytes make_status(nas::SmHeader header, nas::SmCause cause) {
  nas::SmStatus status;
  status.header = header;
  status.cause = cause;
  return encoded(status);
}

Result<Bytes> make_modification_command(uint8_t pdu_session_id, const Modification& modification) {
  const Result<Bytes> rules = encode_rules(modification.rules);
  if (!rules) {
    return rules.error();
  }
  const Result<Bytes> flows = encode_flows(modification.flow_descriptions);
  if (!flows) {
    return flows.error();
  }
  nas::ModificationCommand command;
  command.header = {pdu_session_id, 0};
  if (!rules.value().empty()) {
    command.authorized_qos_rules = BytesView(rules.value());
  }
  if (!flows.value().empty()) {
    command.authorized_qos_flow_descriptions = BytesView(flows.value());
  }
  if (!modification.pco.empty()) {
    command.pco = nas::Pco{BytesView(modification.pco)};
  }
  Bytes out;
  const Result<void> result = nas::append(command, out);
  if (!result) {
    return result.error();
  }
  return out;
}

N2SetupRequest make_setup_request(const Session& session) {
  N2SetupRequest request{.ul = session.cn,
                         .snssai = session.snssai,
                         .session_ambr = session.session_ambr,
                         .security = session.security,
                         .max_integrity = session.max_integrity,
                         .flows = session.flows};
  if (session.procedure) {
    put_flows(request.flows, session.procedure->modification.add_or_modify);
  }
  return request;
}

}  // namespace gstack::core::smf
