#include "core/smf/session/session_manager.h"

#include <span>
#include <string_view>
#include <variant>

#include "common/log/log.h"
#include "core/nas/codec.h"
#include "core/smf/session/flow_lists.h"
#include "core/smf/session/messages.h"
#include "core/smf/session/uplink.h"

namespace gstack::core::smf {
namespace {

using nas::SmCause;

// Default flow (core-network.md 2.6)
constexpr Qfi kDefaultQfi = 1;
constexpr Qfi kImsDefaultQfi = 5;
constexpr uint8_t kDefaultPrecedence = 255;
constexpr uint16_t kDefaultUlPdr = 1;
constexpr uint16_t kDefaultDlPdr = 2;
constexpr uint16_t kDefaultQer = 1;

// Every rule matches everything, or only the P-CSCF in the IMS DNN (core-network.md 6.4).
SessionRules default_rules(const Session& session, std::optional<Ipv4> pcscf) {
  const Qfi qfi = session.flows.front().qfi;
  SdfFilter filter;
  filter.remote_ip = pcscf.value_or(Ipv4{});
  SessionRules rules;
  rules.dnn_index = session.dnn_index;
  rules.ue_ip = session.ue_ip;
  rules.session_ambr = session.session_ambr;
  rules.pdrs = {{kDefaultUlPdr, kDefaultPrecedence, Direction::ul, qfi, filter, kDefaultQer},
                {kDefaultDlPdr, kDefaultPrecedence, Direction::dl, qfi, filter, kDefaultQer}};
  Qer qer;
  qer.id = kDefaultQer;
  qer.session_ambr = true;
  rules.qers = {qer};
  return rules;
}

}  // namespace

SessionManager::SessionManager(SmfConfig config, const Peers& peers)
    : config_(std::move(config)),
      events_(peers.events),
      timers_(peers.timers),
      udm_(peers.udm),
      pcf_(peers.pcf),
      upf_(peers.upf) {
  pools_.reserve(config_.dnns.size());
  for (const DnnConfig& dnn : config_.dnns) {
    GSTACK_ASSERT(nas::Dnn::from(dnn.name) && "DNN in the configuration");
    pools_.emplace_back(dnn.pool, dnn.tun_address, dnn.static_addresses);
  }
  upf_.set_report_sink(this);
}

SessionManager::~SessionManager() {
  upf_.set_report_sink(nullptr);
  for (auto& [ref, session] : sessions_) {
    stop_timer(session);
    timers_.cancel(session.setup_timer);
  }
}

// ---- Smf ----

CreateSmResponse SessionManager::create_sm_context(const CreateSmContext& request) {
  CreateSmResponse out;
  const nas::Decoded<nas::UplinkSm> decoded = nas::decode_uplink_sm(request.n1);
  const auto* message =
      decoded ? std::get_if<nas::EstablishmentRequest>(&*decoded.message) : nullptr;
  if (message == nullptr || message->header.pdu_session_id != request.key.pdu_session_id) {
    handle_n1(nullptr, request.n1, out.response);
    return out;
  }
  // The AMF has released an older session already (core-network.md 8.2). If not, the request of the
  // UE does it (TS 24.501 V17.18.1 6.4.1.7 c).
  if (const Session* old = find(request.key)) {
    release_sm_context(old->ref, SmReleaseCause::replaced);
  }

  const std::variant<Admission, SmCause> admitted = admit(config_, udm_, request, *message);
  std::optional<SmCause> refused;
  Session created;
  if (const auto* admission = std::get_if<Admission>(&admitted)) {
    created.key = request.key;
    created.snssai = request.snssai;
    created.establishment_pti = message->header.pti;
    const Result<void> opened = open_session(created, *admission);
    if (!opened) {
      GSTACK_LOG(core, error, "smf: no session for {}: {}", std::string_view(request.key.supi.imsi),
                 std::string_view(opened.error().message));
      // Without an address or a tunnel: 6.4.1.4.1
      refused = opened.error().code == Errc::no_resource ? SmCause::insufficient_resources
                                                         : SmCause::network_failure;
    }
  } else {
    refused = std::get<SmCause>(admitted);
  }
  if (refused) {
    GSTACK_LOG(core, info, "smf: PDU session {} of {} refused, 5GSM cause {}",
               request.key.pdu_session_id, std::string_view(request.key.supi.imsi), *refused);
    out.response.n1 = make_establishment_reject(message->header, *refused, back_off(*refused));
    return out;
  }

  const Admission& admission = std::get<Admission>(admitted);
  const DnnConfig& dnn = config_.dnns[created.dnn_index];
  const Bytes pco =
      make_pco(admission.pco.dns ? std::span<const Ipv4>(config_.dns) : std::span<const Ipv4>(),
               admission.pco.mtu ? std::optional(config_.ue_mtu) : std::nullopt,
               admission.pco.pcscf ? dnn.pcscf : std::nullopt);
  do {
    ++last_ref_;
  } while (last_ref_ == 0 || sessions_.contains(last_ref_));
  created.ref = {last_ref_};
  created.state = SmState::establishing;
  created.tunnel = TunnelState::opening;
  by_key_.emplace(std::pair(created.key.supi.imsi, created.key.pdu_session_id), last_ref_);
  by_up_id_.emplace(created.up_id.value, last_ref_);
  const Session& session = sessions_.emplace(last_ref_, std::move(created)).first->second;
  out.ref = session.ref;
  out.response.n1 =
      make_establishment_accept(session, {admission.only_ipv4, admission.always_on_requested, pco});
  out.response.n2 = make_setup_request(session);
  return out;
}

std::optional<std::chrono::seconds> SessionManager::back_off(SmCause cause) const {
  const auto it = config_.back_off.find(cause);
  return it != config_.back_off.end() ? std::optional(it->second) : std::nullopt;
}

Result<void> SessionManager::open_session(Session& session, const Admission& admission) {
  const DnnConfig& dnn = config_.dnns[admission.dnn_index];
  const SmSubscription& subscription = admission.subscription;
  session.dnn = dnn.name;
  session.dnn_index = static_cast<uint8_t>(admission.dnn_index);
  session.ims = dnn.pcscf.has_value();
  session.session_ambr = subscription.session_ambr;
  session.security = admission.security;
  session.max_integrity = admission.max_integrity;
  session.flows = {{session.ims ? kImsDefaultQfi : kDefaultQfi, subscription.five_qi,
                    subscription.arp, std::nullopt}};
  session.max_packet_filters = admission.max_packet_filters;
  session.pcscf_requested = admission.pco.pcscf;
  session.pcscf_reselection = admission.pco.pcscf_reselection;
  session.ims_signalling = admission.pco.ims_signalling;

  Ipv4Pool& pool = pools_[session.dnn_index];
  if (subscription.static_ipv4) {
    const Result<void> allocated = pool.allocate_static(*subscription.static_ipv4);
    if (!allocated) {
      return allocated.error();
    }
    session.ue_ip = *subscription.static_ipv4;
  } else {
    const std::optional<Ipv4> address = pool.allocate();
    if (!address) {
      return Error{Errc::no_resource, "no UE address left"};
    }
    session.ue_ip = *address;
  }
  const Result<UpSessionInfo> up = upf_.establish(default_rules(session, dnn.pcscf));
  if (!up) {
    pool.release(session.ue_ip);
    return up.error();
  }
  session.up_id = up.value().id;
  session.cn = up.value().cn;
  session.has_resources = true;
  pcf_.session_established(session.key, {session.dnn, session.snssai, session.ue_ip});
  return {};
}

SmResponse SessionManager::update_sm_context(SmContextRef ref, const UpdateSmContext& request) {
  SmResponse out;
  Session* const s = session(ref);
  if (s == nullptr) {
    // The AMF does not know yet that the SMF has released it.
    handle_n1(nullptr, request.n1, out);
    out.released = true;
    return out;
  }
  if (request.n2) {
    handle_n2(*s, *request.n2, out);
  }
  if (!out.released && !request.n1.empty()) {
    handle_n1(s, request.n1, out);
  }
  if (!out.released && request.up == UpAction::activate) {
    handle_activation(*s, out);
  } else if (!out.released && request.up == UpAction::deactivate) {
    Input input{&out};
    input.tunnel = TunnelEvent::deactivate;
    input.an_cause = request.release_cause;
    for (DeferredCommand& command : s->deferred) {
      command.sent = true;  // the AMF sends what it keeps as soon as the UE is connected
    }
    run(*s, SmEvent::command_lost, input);
    run(*s, SmEvent::deactivate, input);
  }
  erase_if_ended(ref);
  return out;
}

void SessionManager::release_sm_context(SmContextRef ref, SmReleaseCause cause) {
  if (Session* const s = session(ref)) {
    Input input;
    input.amf_cause = cause;
    run(*s, SmEvent::context_released, input);
    erase_if_ended(ref);
  }
}

void SessionManager::n1n2_failed(SmContextRef ref, N1N2Failure failure) {
  if (Session* const s = session(ref)) {
    if (failure == N1N2Failure::paging_no_response) {
      handle_unreachable(*s);
    } else {
      run(*s, SmEvent::command_undelivered, {});
    }
    erase_if_ended(ref);
  }
}

// ---- UpReportSink ----

void SessionManager::on_downlink_data(UpSessionId id, Qfi) {
  const auto it = by_up_id_.find(id.value);
  if (it == by_up_id_.end()) {
    return;
  }
  Session& s = sessions_.at(it->second);
  s.data_waiting = s.tunnel != TunnelState::open;
  Input input;
  input.tunnel = TunnelEvent::downlink_data;
  run(s, SmEvent::downlink_data, input);
}

void SessionManager::on_error_indication(UpSessionId id) {
  const auto it = by_up_id_.find(id.value);
  if (it == by_up_id_.end()) {
    return;
  }
  Session& s = sessions_.at(it->second);
  Input input;
  input.tunnel = TunnelEvent::error_indication;
  lose_gnb_command(s, input);
  run(s, SmEvent::error_indication, input);
}

// ---- For the owner of the dynamic flows ----

const Session* SessionManager::find(SmContextRef ref) const {
  const auto it = sessions_.find(ref.value);
  return it != sessions_.end() ? &it->second : nullptr;
}

const Session* SessionManager::find(const PduSessionKey& key) const {
  const auto it = by_key_.find({key.supi.imsi, key.pdu_session_id});
  return it != by_key_.end() ? &sessions_.at(it->second) : nullptr;
}

std::vector<SmContextRef> SessionManager::sessions() const {
  std::vector<SmContextRef> refs;
  refs.reserve(sessions_.size());
  for (const auto& [ref, session] : sessions_) {
    refs.push_back({ref});
  }
  return refs;
}

Result<ModificationId> SessionManager::modify(SmContextRef ref, Modification modification) {
  Session* const s = session(ref);
  if (s == nullptr) {
    return Error{Errc::not_found, "no such session"};
  }
  const bool asks_gnb = concerns_gnb(modification);
  const bool asks_ue = !modification.rules.empty() || !modification.flow_descriptions.empty() ||
                       !modification.pco.empty();
  if ((!asks_gnb && !asks_ue) || contains(modification.release, s->flows.front().qfi)) {
    return Error{Errc::invalid_argument, "empty, or it releases the default flow"};
  }
  if (s->state != SmState::active ||
      (asks_gnb && (s->tunnel == TunnelState::opening || s->tunnel == TunnelState::reopening))) {
    return Error{Errc::invalid_state, "the session is busy"};
  }
  GSTACK_ASSERT((modification.on_idle == OnIdle::page || modification.add_or_modify.empty()) &&
                "a new flow cannot wait for the UE");
  Procedure procedure;
  if (asks_ue && !s->deferred.empty()) {
    prepend(s->deferred.back().modification, modification);
  }
  if (asks_ue) {
    Result<Bytes> command = make_modification_command(s->key.pdu_session_id, modification);
    if (!command) {
      return command.error();
    }
    procedure.command = std::move(command).value();
    procedure.ue_answer_missing = true;
  }
  if (s->tunnel == TunnelState::open) {
    procedure.gnb_answer_missing = asks_gnb ? GnbAnswer::modify : GnbAnswer::none;
  } else if (!modification.add_or_modify.empty()) {
    procedure.gnb_answer_missing = GnbAnswer::setup;
  }
  const ModificationId id{++last_procedure_};
  procedure.id = id;
  procedure.modification = std::move(modification);
  Input input;
  input.procedure = &procedure;
  run(*s, SmEvent::modify, input);
  return id;
}

Result<void> SessionManager::release(SmContextRef ref, SmCause cause) {
  Session* const s = session(ref);
  if (s == nullptr) {
    return Error{Errc::not_found, "no such session"};
  }
  Input input;
  input.cause = cause;
  run(*s, SmEvent::release, input);
  erase_if_ended(ref);
  return {};
}

Result<void> SessionManager::update_rules(SmContextRef ref, const RuleUpdate& update) {
  Session* const s = session(ref);
  if (s == nullptr || !s->has_resources) {
    return Error{Errc::not_found, "no such session"};
  }
  return apply(*s, update);
}

// ---- From the outside to events ----

Session* SessionManager::session(SmContextRef ref) {
  const auto it = sessions_.find(ref.value);
  return it != sessions_.end() ? &it->second : nullptr;
}

void SessionManager::erase_if_ended(SmContextRef ref) {
  const auto it = sessions_.find(ref.value);
  if (it != sessions_.end() && it->second.state == SmState::inactive) {
    sessions_.erase(it);
  }
}

void SessionManager::handle_n1(Session* s, BytesView n1, SmResponse& reply) {
  const nas::Decoded<nas::UplinkSm> decoded = nas::decode_uplink_sm(n1);
  if (!decoded) {
    reply.n1 = answer_error(decoded.error);
    return;
  }
  const nas::SmHeader header =
      std::visit([](const auto& message) { return message.header; }, *decoded.message);
  if (s == nullptr || header.pdu_session_id != s->key.pdu_session_id) {
    reply.n1 = answer_without_session(*decoded.message);
    return;
  }
  const std::optional<SmEvent> event = classify(*s, *decoded.message);
  if (!event) {
    return;
  }
  if (header.pti == s->establishment_pti && *event == SmEvent::modification_request) {
    s->establishment_pti_reused = true;
  }
  Input input{&reply, header};
  input.ue_accepted = std::holds_alternative<nas::ModificationComplete>(*decoded.message);
  if (const auto* request = std::get_if<nas::ModificationRequest>(&*decoded.message)) {
    input.cause = refusal_cause(*request);
  }
  run(*s, *event, input);
}

void SessionManager::handle_n2(Session& s, const N2SmReport& report, SmResponse& reply) {
  const GnbAnswer missing = s.procedure ? s.procedure->gnb_answer_missing : GnbAnswer::none;
  Input input{&reply};
  if (const auto* setup = std::get_if<N2SetupResponse>(&report)) {
    const bool usable = setup->dl.address.addr != 0 && setup->dl.teid != 0 &&
                        contains(setup->accepted, s.flows.front().qfi);
    input.gnb = setup->dl;
    input.accepted = &setup->accepted;
    input.failed = &setup->failed;
    input.tunnel = usable ? TunnelEvent::setup_accepted : TunnelEvent::setup_unusable;
    if (missing == GnbAnswer::setup) {
      run(s, usable ? SmEvent::command_accepted_by_gnb : SmEvent::command_lost, input);
    }
    run(s, SmEvent::setup_response, input);
  } else if (std::holds_alternative<N2SetupFailure>(report)) {
    input.tunnel = TunnelEvent::setup_failed;
    if (missing == GnbAnswer::setup) {
      run(s, SmEvent::command_refused_by_gnb, input);
    }
    run(s, SmEvent::setup_failure, input);
  } else if (const auto* modified = std::get_if<N2ModifyResponse>(&report)) {
    if (s.tunnel == TunnelState::open && modified->dl && modified->dl->address.addr != 0 &&
        modified->dl->teid != 0) {
      RuleUpdate update;
      update.dl = DlForwarding{DlAction::forward, *modified->dl};
      (void)apply(s, update);
    }
    if (take_late_answer(s, true) || missing != GnbAnswer::modify) {
      return;  // of a modification that has ended
    }
    // TS 38.413 V17.15.0 8.2.3.2: the UE gets the command if any part of the request succeeded.
    if (modified->accepted.empty() && s.procedure->modification.release.empty()) {
      run(s, SmEvent::command_refused_by_gnb, input);
      return;
    }
    input.accepted = &modified->accepted;
    input.failed = &modified->failed;
    run(s, SmEvent::command_accepted_by_gnb, input);
  } else if (std::holds_alternative<N2ModifyFailure>(report)) {
    if (!take_late_answer(s, false) && missing == GnbAnswer::modify) {
      run(s, SmEvent::command_refused_by_gnb, input);
    }
  } else if (std::holds_alternative<N2ReleaseResponse>(report)) {
    input.tunnel = TunnelEvent::release_done;
    run(s, SmEvent::release_response, input);
  } else if (const auto* lost = std::get_if<N2Notify>(&report)) {
    input.tunnel = TunnelEvent::flows_released;
    if (contains(lost->released, s.flows.front().qfi)) {
      input.tunnel = TunnelEvent::default_flow_released;
      lose_gnb_command(s, input);
    }
    input.failed = &lost->released;
    run(s, SmEvent::flows_released, input);
  } else {
    input.tunnel = TunnelEvent::resources_released;
    lose_gnb_command(s, input);
    run(s, SmEvent::resources_released, input);
  }
}

// The gNB answers in order: without this, the answer to a modification that has ended meanwhile
// would count for the next one.
bool SessionManager::take_late_answer(Session& s, bool modified) {
  if (s.late_gnb_answers.empty()) {
    return false;
  }
  if (modified) {
    remove_flows(s.flows, s.late_gnb_answers.front());
  }
  s.late_gnb_answers.pop_front();
  return true;
}

void SessionManager::handle_activation(Session& s, SmResponse& reply) {
  Input input{&reply};
  input.tunnel = TunnelEvent::activate;
  if (s.state == SmState::modification_pending) {
    if (s.procedure->paged) {
      // The UE has answered the paging; the AMF sends the command with this setup or after it.
      s.procedure->paged = false;
      if (s.procedure->gnb_answer_missing == GnbAnswer::modify) {
        // The gNB did not get the request, and it has none of the flows any more.
        s.procedure->gnb_answer_missing = GnbAnswer::setup;
        remove_flows(s.flows, s.procedure->modification.release);
      }
    } else {
      run(s, SmEvent::command_lost, input);
    }
  }
  run(s, SmEvent::activate, input);
}

// The gNB has lost the tunnel but not the UE: a command that only the UE has to answer goes on.
void SessionManager::lose_gnb_command(Session& s, const Input& input) {
  // The gNB may have released the flows of the modification before its answer.
  if (s.state != SmState::modification_pending || concerns_gnb(s.procedure->modification) ||
      s.procedure->gnb_answer_missing != GnbAnswer::none) {
    run(s, SmEvent::command_lost, input);
  }
}

void SessionManager::handle_unreachable(Session& s) {
  if (s.procedure) {
    s.procedure->gnb_answer_missing = GnbAnswer::none;  // no connection, no gNB
  }
  Input input;
  input.tunnel = TunnelEvent::paging_failed;
  run(s, SmEvent::command_undelivered, input);
  run(s, SmEvent::paging_failed, input);
}

void SessionManager::handle_timer(SmContextRef ref, ModificationId procedure) {
  Session* const s = session(ref);
  if (s == nullptr || !s->procedure || s->procedure->id != procedure) {
    return;  // ended while the event was in the queue
  }
  const bool last = ++s->procedure->expiries >= kLastExpiry;
  if (last) {
    GSTACK_LOG(core, warn, "smf: PDU session {} of {}: no answer to the 5GSM command",
               s->key.pdu_session_id, std::string_view(s->key.supi.imsi));
  }
  run(*s, last ? SmEvent::timer_expired_finally : SmEvent::timer_expired, {});
  erase_if_ended(ref);
}

void SessionManager::handle_setup_wait(SmContextRef ref, TimerWheel::Handle timer) {
  Session* const s = session(ref);
  // Another wait may have begun while the event was in the queue.
  if (s != nullptr && s->tunnel == TunnelState::refused && s->setup_timer.index == timer.index &&
      s->setup_timer.generation == timer.generation) {
    run(*s, TunnelEvent::wait_over, {});
  }
}

}  // namespace gstack::core::smf
