#include "core/amf/gmm/gmm.h"

#include <algorithm>
#include <string_view>
#include <utility>
#include <variant>

#include "core/amf/gmm/internal.h"

namespace gstack::core::amf {
namespace {

constexpr size_t kMessageType = 2;     // octet of a plain message, 9.1.1
constexpr size_t kSequenceNumber = 6;  // octet of a security protected message, 9.1.1

nas::Plmn plmn_of(const GmmConfig& config) {
  const std::optional<nas::Plmn> plmn = nas::Plmn::from(config.plmn);
  GSTACK_ASSERT(plmn && "validate() was not called");
  return *plmn;
}

template <class... T>
struct Overloaded : T... {
  using T::operator()...;
};
template <class... T>
Overloaded(T...) -> Overloaded<T...>;

// 4.4.4.3: processed before the secure exchange is established, also if the MAC is missing, wrong
// or cannot be checked
bool accepted_before_security(const nas::UplinkMm& message) {
  return std::visit(
      Overloaded{[](const nas::RegistrationRequest&) { return true; },
                 [](const nas::IdentityResponse&) { return true; },  // only the SUCI is requested
                 [](const nas::AuthenticationResponse&) { return true; },
                 [](const nas::AuthenticationFailure&) { return true; },
                 [](const nas::SecurityModeReject&) { return true; },
                 [](const nas::UeDeregistrationRequest&) { return true; },
                 [](const nas::NetworkDeregistrationAccept&) { return true; },
                 [](const nas::ServiceRequest&) { return true; },
                 [](const auto&) { return false; }},
      message);
}

// 4.4.4.2: what a UE processes without a MAC and gStack sends that way
bool sent_unprotected(nas::MmType type) {
  switch (type) {
    case nas::MmType::identity_request:
    case nas::MmType::authentication_request:
    case nas::MmType::authentication_reject:
    case nas::MmType::registration_reject:
    case nas::MmType::ue_deregistration_accept:
    case nas::MmType::service_reject:
      return true;
    default:
      return false;
  }
}

Event event_of(const nas::UplinkMm& message) {
  return std::visit(
      Overloaded{
          [](const nas::RegistrationRequest& m) {
            return is_initial(m.registration_type.kind) ? Event::initial_registration
                                                        : Event::registration_update;
          },
          [](const nas::RegistrationComplete&) { return Event::registration_complete; },
          [](const nas::UeDeregistrationRequest&) { return Event::deregistration_request; },
          [](const nas::NetworkDeregistrationAccept&) { return Event::deregistration_accept; },
          [](const nas::ServiceRequest&) { return Event::service_request; },
          [](const nas::ConfigurationUpdateComplete&) {
            return Event::configuration_update_complete;
          },
          [](const nas::AuthenticationResponse&) { return Event::authentication_response; },
          [](const nas::AuthenticationFailure&) { return Event::authentication_failure; },
          [](const nas::IdentityResponse&) { return Event::identity_response; },
          [](const nas::SecurityModeComplete&) { return Event::security_mode_complete; },
          [](const nas::SecurityModeReject&) { return Event::security_mode_reject; },
          [](const nas::MmStatus&) { return Event::mm_status; },
          [](const nas::UlNasTransport&) { return Event::ul_nas_transport; }},
      message);
}

}  // namespace

Gmm::Gmm(GmmConfig config, Udm& udm, Ausf& ausf, Smf& smf, N2Port& n2, TimerWheel& wheel,
         RandomSource random)
    : config_(std::move(config)),
      snn_(serving_network_name(config_.plmn)),
      plmn_(plmn_of(config_)),
      udm_(udm),
      ausf_(ausf),
      smf_(smf),
      n2_(n2),
      wheel_(wheel),
      random_(random),
      gutis_(config_, random) {}
Gmm::~Gmm() = default;

Connection* Gmm::find(ConnectionId id) const {
  const auto it = connections_.find(id.value);
  return it != connections_.end() ? it->second.get() : nullptr;
}

UeContext* Gmm::find(const Supi& supi) const {
  const auto it = contexts_.find(supi.imsi);
  return it != contexts_.end() ? it->second.get() : nullptr;
}

// ---- Events of the gNB

void Gmm::on_initial_ue_message(ConnectionId id, const InitialUeMessage& message) {
  GSTACK_ASSERT(procedures_ != nullptr);
  const Scope scope(*this);
  if (connections_.contains(id.value)) {
    GSTACK_LOG(core, error, "5gmm conn={} initial message for a known connection", id.value);
    return;
  }
  if (!accepting_ || connections_.size() >= config_.max_ues) {
    // No reject: there is no MAC for it, see reject().
    GSTACK_LOG(core, warn, "5gmm conn={} refused, connections={}", id.value, connections_.size());
    return n2_.release(id, n2_cause::kOverload);
  }
  Connection& c = *connections_.emplace(id.value, std::make_unique<Connection>(*this, id, wheel_))
                       .first->second;
  c.tai = message.tai;
  c.establishment_cause = message.establishment_cause;
  receive(c, message.nas);
  if (!c.closed && c.state == State::deregistered) {
    GSTACK_LOG(core, warn, "5gmm conn={} the initial message starts no procedure", id.value);
    close(c, n2_cause::kNasUnspecified, AnReleaseCause::other);
  }
}

void Gmm::on_uplink_nas(ConnectionId id, std::span<uint8_t> nas, const nas::Tai& tai) {
  const Scope scope(*this);
  if (Connection* c = find(id)) {
    c->tai = tai;
    receive(*c, nas);
  }
}

void Gmm::on_nas_not_delivered(ConnectionId id, BytesView nas) {
  const Scope scope(*this);
  Connection* c = find(id);
  if (c == nullptr || nas.size() <= kSequenceNumber ||
      (nas[1] & 0xF) != static_cast<uint8_t>(SecurityHeader::integrity_ciphered)) {
    return;
  }
  // The other messages are commands, which their timer repeats, or need no answer.
  if (const uint8_t session = std::exchange(c->session_of_sqn[nas[kSequenceNumber]], uint8_t{0})) {
    Input in{.event = Event::nas_not_delivered};
    in.pdu_session_id = session;
    handle(*c, in);
  }
}

void Gmm::on_context_setup(ConnectionId id, bool success) {
  const Scope scope(*this);
  if (Connection* c = find(id)) {
    Input in{.event = success ? Event::context_ready : Event::context_failed};
    in.cause = n2_cause::kNasUnspecified;
    handle(*c, in);
  }
}

void Gmm::on_key_update(ConnectionId id, bool success) {
  const Scope scope(*this);
  if (Connection* c = find(id)) {
    Input in{.event = success ? Event::key_updated : Event::key_update_failed};
    in.cause = n2_cause::kNasUnspecified;
    handle(*c, in);
  }
}

void Gmm::on_session_report(ConnectionId id, uint8_t pdu_session_id, const N2SmReport& report) {
  const Scope scope(*this);
  Connection* c = find(id);
  if (c == nullptr || c->ue == nullptr) {
    return;
  }
  const auto release = c->releasing.find(pdu_session_id);
  if (release != c->releasing.end()) {
    // The gNB does not know of a new session yet, so this is about the one before.
    const std::optional<PduSession>& session = c->ue->sessions[pdu_session_id];
    const bool present = session && release->second == session->ref;
    if (std::holds_alternative<N2ReleaseResponse>(report)) {
      c->releasing.erase(release);
      for (SessionRequest& request : std::exchange(c->held_back, {})) {
        if (request.pdu_session_id != pdu_session_id) {
          c->held_back.push_back(std::move(request));
        } else {
          send_session_request(*c, pdu_session_id, request.n1, request.n2);
        }
      }
    }
    if (!present || c->closed) {
      return;
    }
  }
  procedures_->on_session_report(*c, pdu_session_id, report);
}

// core-network.md 1.3
void Gmm::on_radio_capability(ConnectionId id, BytesView capability, BytesView for_paging) {
  const Connection* c = find(id);
  if (c == nullptr || c->ue == nullptr) {
    return;
  }
  UeContext& ue = *c->ue;
  Bytes received(capability.begin(), capability.end());
  if (!ue.radio_capability.empty() && ue.radio_capability != received) {
    ue.ims_voice_supported.reset();
  }
  ue.radio_capability = std::move(received);
  ue.radio_capability_for_paging.assign(for_paging.begin(), for_paging.end());
}

void Gmm::on_radio_capability_check(ConnectionId id, bool ims_voice_supported) {
  const Scope scope(*this);
  Connection* c = find(id);
  if (c != nullptr && c->ue != nullptr && voice_ != nullptr) {
    voice_->on_check_response(*c, ims_voice_supported);
  }
}

void Gmm::on_release_request(ConnectionId id, NgapCause cause, AnReleaseCause sm_cause) {
  const Scope scope(*this);
  if (Connection* c = find(id)) {
    Input in{.event = Event::release_requested};
    in.cause = cause;
    in.sm_cause = sm_cause;
    handle(*c, in);
  }
}

void Gmm::on_connection_lost(ConnectionId id) {
  const Scope scope(*this);
  if (Connection* c = find(id)) {
    handle(*c, {.event = Event::connection_lost});
  }
}

void Gmm::voice_known(Connection& c) {
  const Scope scope(*this);
  handle(c, {.event = Event::voice_known});
}

// ---- Uplink messages: 4.4.4.3, 4.4.5, 4.4.6

void Gmm::receive(Connection& c, std::span<uint8_t> pdu) {
  const auto discard = [&](std::string_view why) {
    GSTACK_LOG(core, warn, "5gmm conn={} message discarded: {}", c.id.value, why);
  };
  Result<UnprotectedNas> opened = open_unverified(pdu);
  if (!opened) {
    return discard(opened.error().message);
  }
  switch (opened.value().header) {
    case SecurityHeader::plain:
      if (c.secure) {
        return discard("not protected");
      }
      break;
    case SecurityHeader::integrity_new_context:  // table 9.3.1: SECURITY MODE COMMAND only
      return discard("security header of a downlink message");
    case SecurityHeader::integrity_ciphered_new_context: {
      // Table 9.3.1: SECURITY MODE COMPLETE only
      if (!c.pending_security) {
        return discard("no new security context");
      }
      opened = c.pending_security->context.unprotect(pdu);
      if (!opened || !opened.value().integrity_verified) {
        return discard("wrong MAC with the new security context");
      }
      const BytesView plain = opened.value().plain;
      if (plain[kMessageType] != static_cast<uint8_t>(nas::MmType::security_mode_complete)) {
        return discard("not a SECURITY MODE COMPLETE");
      }
      break;
    }
    case SecurityHeader::integrity:
    case SecurityHeader::integrity_ciphered:
      if (c.ue != nullptr) {
        opened = c.ue->security->unprotect(pdu);
        if (!opened) {
          return discard(opened.error().message);
        }
      }
      if (!opened.value().integrity_verified) {
        if (c.secure) {
          return discard("wrong MAC");
        }
        if (opened.value().header == SecurityHeader::integrity_ciphered) {
          return discard("ciphered, but not verified");
        }
      } else if (c.secure && opened.value().header == SecurityHeader::integrity) {
        return discard("not ciphered");
      }
      break;
  }
  dispatch(c, pdu, opened.value());
}

void Gmm::dispatch(Connection& c, std::span<uint8_t> pdu, const UnprotectedNas& nas) {
  const nas::Decoded<nas::UplinkMm> decoded = nas::decode_uplink_mm(nas.plain);
  Input in;
  in.ul_count = nas.ul_count;
  if (!decoded) {
    in.error = &decoded.error;
    // The UE of the connection is known: only what it has sent itself may end its registration.
    const bool foreign = c.ue != nullptr && !nas.integrity_verified;
    if (foreign || (!c.secure && !is_registration_request(decoded.error))) {
      GSTACK_LOG(core, warn, "5gmm conn={} message discarded: type={} error={}", c.id.value,
                 decoded.error.message_type, decoded.error.code);
      return;
    }
    return handle(c, in);
  }
  const nas::UplinkMm& message = *decoded.message;
  // SECURITY MODE COMPLETE proves the new security context, so no other one will do.
  const bool accepted = std::holds_alternative<nas::SecurityModeComplete>(message)
                            ? nas.header == SecurityHeader::integrity_ciphered_new_context
                            : c.secure || accepted_before_security(message);
  if (!accepted) {
    GSTACK_LOG(core, warn, "5gmm conn={} message {} discarded: too early", c.id.value,
               message.index());
    return;
  }
  in.event = event_of(message);
  in.message = &message;
  std::visit(
      [&](const auto& m) {
        using Message = std::decay_t<decltype(m)>;
        if constexpr (std::is_same_v<Message, nas::RegistrationRequest> ||
                      std::is_same_v<Message, nas::ServiceRequest> ||
                      std::is_same_v<Message, nas::UeDeregistrationRequest>) {
          InitialNas initial = resolve(c, pdu, nas, m);
          // 4.4.4.3: the UE of the connection is known, but this may be from somebody else. A
          // REGISTRATION REQUEST leads to a new 5G AKA; what would end in a reject does not count,
          // because the UE would delete its 5G-GUTI and keys (5.5.1.3.5).
          bool processed = c.ue == nullptr || initial.verified;
          if constexpr (std::is_same_v<Message, nas::RegistrationRequest>) {
            processed = processed || choose_security(c.id, m, c.ue);
          }
          if (!processed) {
            GSTACK_LOG(core, warn, "5gmm conn={} message {} discarded: not from supi={}",
                       c.id.value, message.index(), std::string_view(c.ue->supi.imsi));
            return;
          }
          // What counts is the message out of the container (4.4.6).
          const nas::Decoded<nas::UplinkMm> effective = nas::decode_uplink_mm(initial.message);
          GSTACK_ASSERT(effective && std::holds_alternative<Message>(*effective.message));
          in.event = event_of(*effective.message);
          in.message = &*effective.message;
          in.initial = &initial;
          handle(c, in);
        } else {
          handle(c, in);
        }
      },
      message);
}

// Finds the UE that the message names, and lets it take the connection if the MAC proves it.
template <class Message>
Gmm::InitialNas Gmm::resolve(Connection& c, std::span<uint8_t> pdu, const UnprotectedNas& nas,
                             const Message& message) {
  InitialNas in;
  in.message.assign(nas.plain.begin(), nas.plain.end());
  uint32_t tmsi = 0;
  const auto claim = [&](const nas::STmsi& s_tmsi, UeContext* owner) {
    in.claimed = owner;
    tmsi = s_tmsi.tmsi;
  };
  if constexpr (std::is_same_v<Message, nas::ServiceRequest>) {
    claim(message.s_tmsi, gutis_.find(message.s_tmsi));
  } else {
    if (const auto* guti = std::get_if<nas::Guti>(&message.mobile_identity)) {
      claim(guti->s_tmsi, gutis_.find(*guti));
    }
  }
  if constexpr (std::is_same_v<Message, nas::RegistrationRequest>) {
    // A UE that comes from EPS names a mapped 5G-GUTI first (5.5.1.3.2).
    if (in.claimed == nullptr && message.additional_guti) {
      claim(message.additional_guti->s_tmsi, gutis_.find(*message.additional_guti));
    }
  }
  if (in.claimed != nullptr) {
    in.used_guti = in.claimed->guti && in.claimed->guti->s_tmsi.tmsi == tmsi ? in.claimed->guti
                                                                             : in.claimed->old_guti;
  }
  in.verified = nas.integrity_verified;
  if (nas.header == SecurityHeader::integrity_ciphered) {  // as a whole
    in.complete = true;
  } else if (nas.header == SecurityHeader::integrity) {
    UnprotectedNas verified = nas;
    if (c.ue == nullptr && in.claimed != nullptr && in.claimed->security && !message.ngksi.mapped &&
        message.ngksi.value == in.claimed->security->ngksi()) {
      const Result<UnprotectedNas> result = in.claimed->security->unprotect(pdu);
      if (result && result.value().integrity_verified) {
        verified = result.value();
        attach(c, *in.claimed);
        c.kgnb_count = verified.ul_count;
      }
    }
    in.verified = in.complete = verified.integrity_verified;
    if constexpr (requires { message.nas_message_container; }) {
      if (in.complete && message.nas_message_container) {
        Bytes inner =
            c.ue->security->decipher_container(*message.nas_message_container, verified.ul_count);
        const nas::Decoded<nas::UplinkMm> decoded = nas::decode_uplink_mm(inner);
        in.complete = decoded && std::holds_alternative<Message>(*decoded.message);
        if (in.complete) {
          in.message = std::move(inner);
        }
      }
    }
  }
  if (in.verified && in.claimed == c.ue && c.ue->old_guti && in.used_guti == c.ue->guti) {
    confirm_guti(*c.ue);  // 5.5.1.3.8 a 1
  }
  return in;
}

// `ue` has proved that it is at the other end of `c`.
void Gmm::attach(Connection& c, UeContext& ue) {
  if (ue.connection != nullptr && ue.connection != &c) {
    // TS 23.502 V17.15.0 4.2.6
    close(*ue.connection, n2_cause::kReleaseBy5gc, AnReleaseCause::new_nas_connection);
  }
  ue.connection = &c;
  ue.reachability.stop();
  ue.reachable = true;
  c.ue = &ue;
  if (c.state == State::deregistered && ue.registered) {
    c.state = State::registered;
  }
}

// ---- State machine

void Gmm::handle(Connection& c, const Input& in) {
  if (c.closed) {
    return;
  }
  const State before = c.state;
  const Transition& cell = transition(before, in.event);
  GSTACK_LOG(core, debug, "5gmm conn={} state={} event={} action={}", c.id.value, before, in.event,
             cell.action);
  perform(c, cell.action, in);
  if (!c.closed && c.state == State::registered) {
    rekey_if_needed(c);
  }
  if (c.closed ? !cell.next.may_be_gone() : !cell.next.contains(c.state)) {
    GSTACK_LOG(core, error, "5gmm conn={} state={} event={} led to state={} closed={}", c.id.value,
               before, in.event, c.state, c.closed);
  }
}

void Gmm::perform(Connection& c, Action action, const Input& in) {
  switch (action) {
    case Action::undefined:
    case Action::ignore:
      return;
    case Action::start_registration:
      return start_registration(c, *in.initial);
    case Action::repeat_registration:
      if (c.registration && c.registration->request == in.initial->message) {
        return;
      }
      cancel(c, AbandonReason::connection_lost);
      return start_registration(c, *in.initial);
    case Action::registration_after_accept:
      if (c.registration->request == in.initial->message) {
        // The retransmission counter stays (5.5.1.2.8 d 2).
        if (send_plain(c, c.sent)) {
          start_timer(c, c.period);
        }
        return;
      }
      cancel(c, AbandonReason::connection_lost);
      return start_registration(c, *in.initial);
    case Action::registration_instead: {
      const State aborted = c.state;
      finish_procedure(c, State::registered);
      if (aborted == State::deregistration) {
        release_at_gnb(*c.ue, c.ue->session_set());
        deregister(*c.ue, SmReleaseCause::ue_deregistered);
      }
      procedures_->on_procedure_aborted(c, aborted);
      return start_registration(c, *in.initial);
    }
    case Action::complete_registration:
      return complete_registration(c);
    case Action::use_identity:
      return use_identity(c, std::get<nas::IdentityResponse>(*in.message));
    case Action::check_response:
      return check_response(c, std::get<nas::AuthenticationResponse>(*in.message));
    case Action::handle_authentication_failure:
      return handle_authentication_failure(c, std::get<nas::AuthenticationFailure>(*in.message));
    case Action::complete_security_mode:
      return complete_security_mode(c, std::get<nas::SecurityModeComplete>(*in.message),
                                    in.ul_count);
    case Action::abort_registration:
      return refuse_security_mode(c, std::get<nas::SecurityModeReject>(*in.message));
    case Action::drop_registration_and_serve:
      cancel(c, AbandonReason::connection_lost);
      return serve(c, in);
    case Action::deregister_after_accept: {
      const auto& request = std::get<nas::UeDeregistrationRequest>(*in.message);
      const auto type =
          decoded<nas::RegistrationRequest>(c.registration->request).registration_type;
      if (!is_initial(type.kind) && !request.deregistration_type.switch_off) {  // 5.5.1.3.8 g
        c.deferred_deregistration = in.initial->message;
        return;
      }
      cancel(c, AbandonReason::connection_lost);
      return serve(c, in);
    }
    case Action::serve:
      return serve(c, in);
    case Action::report_error:
      return report_error(c, in);
    case Action::retransmit:
      return retransmit(c);
    case Action::give_up:
      return give_up(c);
    case Action::procedure_failed: {
      const State failed = c.state;
      finish_procedure(c, State::registered);
      return procedures_->on_procedure_failed(c, failed);
    }
    case Action::mark_context_ready:
      mark_context_ready(c);
      return;
    case Action::start_voice_check:
      if (mark_context_ready(c)) {
        voice_->start_check(c);
      }
      return;
    case Action::release:
      return close(c, in.cause, in.sm_cause);
    case Action::lose_connection:
      cancel(c, AbandonReason::connection_lost);
      return drop(c, in.sm_cause);
    case Action::accept_registration:
      return send_accept(c);
  }
}

// false: the gNB was not asked for anything.
bool Gmm::mark_context_ready(Connection& c) {
  if (c.access_stratum != AccessStratum::requested &&
      c.access_stratum != AccessStratum::new_key_requested) {
    return false;
  }
  c.access_stratum = AccessStratum::active;
  return true;
}

void Gmm::serve(Connection& c, const Input& in) {
  const bool registered = c.ue != nullptr && c.ue->registered;
  switch (in.event) {
    case Event::service_request:
      return procedures_->on_service_request(c, std::get<nas::ServiceRequest>(*in.message));
    case Event::deregistration_request:
      return procedures_->on_deregistration_request(
          c, std::get<nas::UeDeregistrationRequest>(*in.message));
    case Event::deregistration_accept:
      return procedures_->on_deregistration_accept(c);
    case Event::configuration_update_complete:
      return procedures_->on_configuration_update_complete(c);
    case Event::ul_nas_transport:
      if (registered) {
        transport(c, std::get<nas::UlNasTransport>(*in.message));
      }
      return;
    case Event::nas_not_delivered:
      if (registered) {
        procedures_->on_nas_not_delivered(c, in.pdu_session_id);
      }
      return;
    default:
      GSTACK_ASSERT(false && "not an event of ConnectionProcedures");
  }
}

void Gmm::transport(Connection& c, const nas::UlNasTransport& message) {
  const uint8_t id = message.pdu_session_id.value_or(1);
  if (id >= 1 && id <= kMaxPduSessionId) {
    return procedures_->on_ul_nas_transport(c, message);
  }
  nas::DlNasTransport answer;  // 7.3.2 c, 5.4.5.3.2 e
  answer.payload_type = message.payload_type;
  answer.payload = message.payload;
  answer.pdu_session_id = id;
  answer.cause = nas::MmCause::payload_not_forwarded;
  send(c, answer);
}

// Clause 7; 5.5.1.2.8 b and 5.5.1.3.8 b for the REGISTRATION REQUEST
void Gmm::report_error(Connection& c, const Input& in) {
  const nas::DecodeError& error = *in.error;
  GSTACK_LOG(core, warn, "5gmm conn={} undecodable message: type={} error={} iei={}", c.id.value,
             error.message_type, error.code, error.iei);
  if (is_registration_request(error)) {
    return reject(c, error.code == nas::DecodeErrc::conditional_ie_error
                         ? nas::MmCause::conditional_ie_error
                         : nas::MmCause::invalid_mandatory_information);
  }
  const nas::NetworkReaction reaction = nas::network_reaction(error);
  if (c.secure && reaction.reaction == nas::Reaction::status) {
    nas::MmStatus status;
    status.cause = static_cast<nas::MmCause>(reaction.cause);
    send(c, status);
  }
}

// Out of memory ends the process here as everywhere.
// NOLINTNEXTLINE(bugprone-exception-escape)
void Gmm::on_timer(void* connection, uint32_t) noexcept {
  Connection& c = *static_cast<Connection*>(connection);
  const Scope scope(c.gmm);
  ++c.expiries;
  c.gmm.handle(
      c, {.event = c.expiries < kMaxExpiries ? Event::timer_expired : Event::timer_exhausted});
}

void Gmm::start_timer(Connection& c, std::chrono::seconds period) {
  c.period = period;
  c.timer.start(period, &Gmm::on_timer, &c);
}

void Gmm::retransmit(Connection& c) {
  if (send_plain(c, c.sent)) {
    start_timer(c, c.period);
  }
}

void Gmm::give_up(Connection& c) {
  GSTACK_LOG(core, warn, "5gmm conn={} state={} no answer from the UE", c.id.value, c.state);
  abandon(c, AbandonReason::timeout);
  close(c, n2_cause::kNasUnspecified, AnReleaseCause::other);
}

void Gmm::finish_procedure(Connection& c, State next) {
  c.timer.stop();
  c.sent.clear();
  c.expiries = 0;
  c.state = next;
}

void Gmm::cancel(Connection& c, AbandonReason reason) {
  if (c.state == State::voice_check) {
    voice_->cancel_check(c);
  } else if (c.state == State::deregistration) {  // 5.5.2.3.5 b
    deregister(*c.ue, SmReleaseCause::ue_deregistered);
  }
  if (c.authentication && c.authentication->context) {
    if (c.replaced_challenges.size() == kReplacedChallenges) {
      c.replaced_challenges.erase(c.replaced_challenges.begin());
    }
    c.replaced_challenges.push_back({c.authentication->rand, c.authentication->hxres_star,
                                     static_cast<uint8_t>(1 + c.expiries)});
  }
  abandon(c, reason);
  c.registration.reset();
  c.authentication.reset();
  c.pending_security.reset();
  c.deferred_deregistration.clear();
  finish_procedure(c,
                   c.ue != nullptr && c.ue->registered ? State::registered : State::deregistered);
}

void Gmm::close(Connection& c, NgapCause cause, AnReleaseCause sm_cause) {
  if (c.closed) {
    return;
  }
  const Scope scope(*this);
  cancel(c, AbandonReason::connection_lost);
  if (!c.closed) {  // by on_deregistered()
    n2_.release(c.id, cause);
    drop(c, sm_cause);
  }
}

void Gmm::drop(Connection& c, AnReleaseCause sm_cause) {
  if (std::exchange(c.closed, true)) {
    return;
  }
  auto node = connections_.extract(c.id.value);
  closed_.push_back(std::move(node.mapped()));
  UeContext* ue = std::exchange(c.ue, nullptr);
  if (ue == nullptr) {
    return;
  }
  ue->connection = nullptr;
  for (uint8_t id = 1; id <= kMaxPduSessionId; ++id) {
    if (const std::optional<PduSession>& session = ue->sessions[id]) {
      UpdateSmContext update;
      update.up = UpAction::deactivate;
      update.release_cause = sm_cause;
      // Also while the gNB owes an answer, or the tunnel would stay half open. The gNB has released
      // its resources, so n2 has nothing to say.
      SmResponse response = smf_.update_sm_context(session->ref, update);
      if (response.released) {
        ue->sessions[id].reset();
        procedures_->on_session_ended(*ue, id);
      }
      if (response.n1) {
        procedures_->keep_message(*ue, id, *std::move(response.n1));
      }
    }
  }
  if (ue->registered) {
    ue->reachability.start(config_.timers.reachable(), &Gmm::on_unreachable, ue);
  }
  procedures_->on_idle(*ue);
}

// ---- Downlink messages

// The rules of 4.4.4.2, 4.4.5 and 4.4.2.6. Empty: the connection is closed.
std::optional<Bytes> Gmm::protect(Connection& c, const Bytes& plain, uint8_t pdu_session_id) {
  const auto type = static_cast<nas::MmType>(plain[kMessageType]);
  const bool command = type == nas::MmType::security_mode_command;
  if (!command && c.ue == nullptr) {
    GSTACK_ASSERT(sent_unprotected(type) && "the UE would discard this message without a MAC");
    return plain;
  }
  NasPduBuffer buffer{.data = Bytes(NasPduBuffer::kHeadroom + plain.size())};
  std::copy(plain.begin(), plain.end(), buffer.data.begin() + NasPduBuffer::kHeadroom);
  NasSecurityContext& security = command ? c.pending_security->context : *c.ue->security;
  const Result<BytesView> pdu = security.protect(
      buffer, command ? SecurityHeader::integrity_new_context : SecurityHeader::integrity_ciphered);
  if (!pdu) {  // 4.4.3.5
    GSTACK_LOG(core, error, "5gmm conn={} not sent: {}", c.id.value,
               std::string_view(pdu.error().message));
    UeContext* const ue = command ? nullptr : c.ue;
    close(c, n2_cause::kNasUnspecified, AnReleaseCause::other);
    if (ue != nullptr) {
      ue->security.reset();  // no message can use it any more; the UE deletes its ngKSI
    }
    return std::nullopt;
  }
  c.session_of_sqn[buffer.data[kSequenceNumber]] = pdu_session_id;
  c.secure = c.secure || !command;
  return std::move(buffer.data);
}

bool Gmm::send_plain(Connection& c, const Bytes& plain, uint8_t pdu_session_id) {
  if (c.closed) {
    return false;
  }
  const Scope scope(*this);
  const std::optional<Bytes> pdu = protect(c, plain, pdu_session_id);
  if (!pdu) {
    return false;
  }
  n2_.send_nas(c.id, *pdu);
  return true;
}

bool Gmm::start_plain_procedure(Connection& c, State state, Bytes plain,
                                std::chrono::seconds period) {
  finish_procedure(c, state);
  c.sent = std::move(plain);
  if (!send_plain(c, c.sent)) {
    return false;
  }
  start_timer(c, period);
  return true;
}

// `plain` is the answer to a request of the UE; empty: none, then there are sessions.
bool Gmm::deliver(Connection& c, const Bytes& plain, std::vector<SessionSetup> requested) {
  if (c.closed) {
    return false;
  }
  const Scope scope(*this);
  std::optional<Bytes> pdu = plain.empty() ? Bytes{} : protect(c, plain);
  if (!pdu) {
    return false;
  }
  std::vector<SessionSetup> sessions;
  for (SessionSetup& session : requested) {
    if (c.releasing.contains(session.pdu_session_id)) {
      c.held_back.push_back(
          {session.pdu_session_id, std::move(session.nas), std::move(session.request)});
      continue;
    }
    if (!session.nas.empty()) {
      std::optional<Bytes> message = protect(c, session.nas, session.pdu_session_id);
      if (!message) {
        return false;
      }
      session.nas = *std::move(message);
    }
    sessions.push_back(std::move(session));
  }
  const UeContext& ue = *c.ue;
  if (c.access_stratum == AccessStratum::none) {
    c.access_stratum = AccessStratum::requested;
    n2_.setup_context(c.id, {.kgnb = ue.security->derive_kgnb(c.kgnb_count),
                             .security_capability = ue.security_capability,
                             .allowed_nssai = ue.allowed_nssai,
                             .nas = *std::move(pdu),
                             .radio_capability = ue.radio_capability,
                             .sessions = std::move(sessions),
                             .ue_ambr = ue.subscription.ue_ambr});
  } else if (!sessions.empty()) {
    n2_.setup_sessions(c.id, *pdu, sessions, ue.subscription.ue_ambr);
  } else {
    n2_.send_nas(c.id, *pdu);
  }
  return true;
}

bool Gmm::send_session_request(Connection& c, uint8_t pdu_session_id, const Bytes& n1,
                               const N2SmRequest& n2) {
  if (c.closed) {
    return false;
  }
  GSTACK_ASSERT(c.access_stratum != AccessStratum::none);
  const Scope scope(*this);
  if (c.releasing.contains(pdu_session_id)) {
    c.held_back.push_back({pdu_session_id, n1, n2});
    return true;
  }
  if (const auto* setup = std::get_if<N2SetupRequest>(&n2)) {
    return deliver(c, {}, {{pdu_session_id, n1, *setup}});
  }
  std::optional<Bytes> nas = n1.empty() ? Bytes{} : protect(c, n1, pdu_session_id);
  if (!nas) {
    return false;
  }
  if (const auto* modify = std::get_if<N2ModifyRequest>(&n2)) {
    n2_.modify_sessions(c.id, {{pdu_session_id, *std::move(nas), *modify}});
  } else {
    release_sessions(c, *nas, {{pdu_session_id, std::get<N2ReleaseCommand>(n2)}});
  }
  return true;
}

void Gmm::release_sessions(Connection& c, const Bytes& nas,
                           const std::vector<SessionRelease>& releases) {
  for (const SessionRelease& release : releases) {
    const std::optional<PduSession>& session = c.ue->sessions[release.pdu_session_id];
    c.releasing[release.pdu_session_id] =
        session ? std::optional<SmContextRef>(session->ref) : std::nullopt;
  }
  n2_.release_sessions(c.id, nas, releases);
}

// The sessions end while the connection stays.
void Gmm::release_at_gnb(UeContext& ue, nas::PduSessionSet ended) {
  if (ue.connection == nullptr || ue.connection->access_stratum == AccessStratum::none) {
    return;
  }
  Connection& c = *ue.connection;
  std::erase_if(c.held_back, [&](const SessionRequest& request) {
    return ended.contains(request.pdu_session_id);
  });
  std::vector<SessionRelease> releases;
  for (uint8_t id = 1; id <= kMaxPduSessionId; ++id) {
    if (ended.contains(id)) {
      std::replace(c.session_of_sqn.begin(), c.session_of_sqn.end(), id, uint8_t{0});
      if (!c.releasing.contains(id)) {
        releases.push_back({id, {n2_cause::kNasNormalRelease}});
      }
    }
  }
  if (!releases.empty()) {
    release_sessions(c, {}, releases);
  }
}

std::vector<SessionSetup> Gmm::activate(UeContext& ue, nas::PduSessionSet sessions,
                                        nas::PduSessionSet& failed) {
  const Scope scope(*this);
  std::vector<SessionSetup> setups;
  for (uint8_t id = 1; id <= kMaxPduSessionId; ++id) {
    if (!sessions.contains(id)) {
      continue;
    }
    if (!ue.sessions[id]) {
      failed.add(id);
      continue;
    }
    UpdateSmContext update;
    update.up = UpAction::activate;
    SmResponse response = smf_.update_sm_context(ue.sessions[id]->ref, update);
    if (response.released) {
      ue.sessions[id].reset();
      procedures_->on_session_ended(ue, id);
    }
    const auto* request = response.n2 ? std::get_if<N2SetupRequest>(&*response.n2) : nullptr;
    if (response.released || request == nullptr) {
      failed.add(id);
      const auto* command = response.n2 ? std::get_if<N2ReleaseCommand>(&*response.n2) : nullptr;
      if (command != nullptr && ue.connection != nullptr &&
          ue.connection->access_stratum != AccessStratum::none) {
        send_session_request(*ue.connection, id, {}, *command);
      }
      if (response.n1) {
        procedures_->keep_message(ue, id, *std::move(response.n1));
      }
      continue;
    }
    setups.push_back({id, procedures_->first_message(ue, id, std::move(response.n1)), *request});
  }
  return setups;
}

// ---- UE contexts

UeContext& Gmm::context_of(const Supi& supi) {
  std::unique_ptr<UeContext>& context = contexts_[supi.imsi];
  if (context == nullptr) {
    context = std::make_unique<UeContext>(*this, supi, wheel_);
  }
  return *context;
}

void Gmm::for_each_registered(const std::function<void(UeContext&)>& visit) {
  const Scope scope(*this);  // keeps contexts that `visit` ends
  std::vector<UeContext*> all;
  all.reserve(contexts_.size());
  for (const auto& [imsi, context] : contexts_) {
    all.push_back(context.get());
  }
  for (UeContext* ue : all) {
    if (ue->registered) {
      visit(*ue);
    }
  }
}

void Gmm::end_session(UeContext& ue, uint8_t pdu_session_id, SmReleaseCause cause) {
  if (!ue.sessions[pdu_session_id]) {
    return;
  }
  const Scope scope(*this);
  smf_.release_sm_context(ue.sessions[pdu_session_id]->ref, cause);
  ue.sessions[pdu_session_id].reset();
  nas::PduSessionSet ended;
  ended.add(pdu_session_id);
  release_at_gnb(ue, ended);
  procedures_->on_session_ended(ue, pdu_session_id);
}

void Gmm::deregister(UeContext& ue, SmReleaseCause cause) {
  if (!ue.registered) {
    return;
  }
  const Scope scope(*this);
  for (uint8_t id = 1; id <= kMaxPduSessionId; ++id) {
    if (ue.sessions[id]) {
      smf_.release_sm_context(ue.sessions[id]->ref, cause);
      ue.sessions[id].reset();
    }
  }
  ue.registered = false;
  --registered_;
  ue.reachability.stop();
  ue.radio_capability.clear();  // core-network.md 1.3
  ue.radio_capability_for_paging.clear();
  ue.ims_voice_supported.reset();
  if (ue.connection != nullptr) {
    finish_procedure(*ue.connection, State::deregistered);
  }
  procedures_->on_deregistered(ue);
}

void Gmm::forget(UeContext& ue) {
  deregister(ue, SmReleaseCause::implicit_deregistration);
  for (const std::optional<nas::Guti>& guti : {ue.guti, ue.old_guti}) {
    if (guti) {
      gutis_.release(*guti);
    }
  }
  GSTACK_ASSERT(ue.connection == nullptr);
  forgotten_.push_back(std::move(contexts_.extract(ue.supi.imsi).mapped()));
}

nas::Guti Gmm::assign_guti(UeContext& ue, const std::optional<nas::Guti>& used) {
  for (std::optional<nas::Guti>* guti : {&ue.guti, &ue.old_guti}) {
    if (*guti && *guti != used) {
      gutis_.release(**guti);
    }
  }
  ue.old_guti = used && gutis_.find(*used) == &ue ? used : std::nullopt;
  ue.guti = gutis_.allocate(ue);
  return *ue.guti;
}

void Gmm::confirm_guti(UeContext& ue) {
  if (ue.old_guti) {
    gutis_.release(*ue.old_guti);
    ue.old_guti.reset();
  }
}

// 5.3.7
void Gmm::on_unreachable(void* context, uint32_t) noexcept {
  UeContext& ue = *static_cast<UeContext*>(context);
  ue.reachable = false;
  ue.reachability.start(ue.gmm.config_.timers.reachable(), &Gmm::on_implicit_deregistration, &ue);
}

void Gmm::on_implicit_deregistration(void* context, uint32_t) noexcept {
  UeContext& ue = *static_cast<UeContext*>(context);
  GSTACK_LOG(core, info, "5gmm supi={} implicitly de-registered", std::string_view(ue.supi.imsi));
  ue.gmm.deregister(ue, SmReleaseCause::implicit_deregistration);
}

}  // namespace gstack::core::amf
