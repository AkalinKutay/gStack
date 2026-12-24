#include <algorithm>
#include <string_view>
#include <utility>

#include "core/amf/gmm/gmm.h"
#include "core/amf/gmm/internal.h"

// Registration 5.5.1 (core-network.md 1.3, 2.4, 2.5)
namespace gstack::core::amf {
namespace {

// Table 10.2.1: the UE gives a registration up after T3510.
constexpr std::chrono::seconds kT3510{15};

// Emergency and onboarding services, disaster roaming: not offered (core-network.md 1.1).
constexpr bool is_offered(nas::RegistrationKind kind) noexcept {
  return kind == nas::RegistrationKind::initial ||
         kind == nas::RegistrationKind::mobility_updating ||
         kind == nas::RegistrationKind::periodic_updating;
}

// ER-NSSAI, 9.11.3.1: octet 5, bit 5
bool supports_extended_rejected_nssai(BytesView mm_capability) {
  return mm_capability.size() >= 3 && (mm_capability[2] & 0x10) != 0;
}

// core-network.md 2.5: what the UE does with other causes without a MAC would keep it away from
// the cell. #96 and #100: 5.5.1.2.8 b, 5.5.1.3.8 b.
constexpr bool may_go_unprotected(nas::MmCause cause) noexcept {
  return cause == nas::MmCause::ue_identity_not_derived ||
         cause == nas::MmCause::invalid_mandatory_information ||
         cause == nas::MmCause::conditional_ie_error;
}

// The UE deletes its 5G-GUTI and security context, 5.5.1.2.5 and 5.5.1.3.5.
constexpr bool ends_context(nas::MmCause cause) noexcept {
  return cause == nas::MmCause::illegal_ue || cause == nas::MmCause::ue_identity_not_derived ||
         cause == nas::MmCause::no_network_slices_available;
}

template <class Message>
void set_rejected_nssai(Message& message, const nas::RejectedNssai& rejected,
                        BytesView mm_capability, Bytes& storage) {
  if (rejected.empty()) {
    return;
  }
  if (supports_extended_rejected_nssai(mm_capability)) {
    storage = extended_rejected_nssai(rejected);
    message.extended_rejected_nssai = nas::Octets(storage);
  } else {
    message.rejected_nssai = rejected;
  }
}

}  // namespace

std::optional<Gmm::SecurityChoice> Gmm::choose_security(ConnectionId id,
                                                        const nas::RegistrationRequest& request,
                                                        const UeContext* known) const {
  const nas::RegistrationKind kind = request.registration_type.kind;
  if (!is_offered(kind) || (kind == nas::RegistrationKind::periodic_updating && known == nullptr)) {
    // core-network.md 7.4: a periodic update says too little to build a new context from.
    GSTACK_LOG(core, warn, "5gmm conn={} registration type {} not accepted", id.value, kind);
    return std::nullopt;
  }
  std::optional<nas::UeSecurityCapability> capability = request.ue_security_capability;
  if (!capability && known != nullptr) {
    capability = known->security_capability;
  }
  const std::optional<SelectedAlgorithms> algorithms =
      capability ? select_algorithms(config_, *capability) : std::nullopt;
  if (!algorithms) {  // 5.5.1.2.8 i
    GSTACK_LOG(core, error, "5gmm conn={} no common NAS security algorithm", id.value);
    return std::nullopt;
  }
  return SecurityChoice{*capability, *algorithms};
}

void Gmm::start_registration(Connection& c, InitialNas& in) {
  c.registration.emplace();
  c.registration->request = std::move(in.message);
  c.registration->verified = in.verified;
  c.registration->complete = in.complete;
  c.registration->used_guti = in.used_guti;
  const auto request = decoded<nas::RegistrationRequest>(c.registration->request);
  const UeContext* known = c.ue != nullptr ? c.ue : in.claimed;
  const std::optional<SecurityChoice> choice = choose_security(c.id, request, known);
  if (!choice) {
    return reject(c, nas::MmCause::ue_identity_not_derived);
  }
  if (c.ue != nullptr) {
    const NasSecurityContext& security = *c.ue->security;
    const bool same_algorithms =
        choice->algorithms == SelectedAlgorithms{security.integrity(), security.ciphering()};
    if (in.complete && same_algorithms && !security.needs_rekey()) {
      return evaluate_registration(c);
    }
  }

  c.authentication.emplace();
  Authentication& a = *c.authentication;
  a.capability = choice->capability;
  a.algorithms = choice->algorithms;
  // 5.4.1.3.2, 5.4.1.3.4: different from the values that are in use
  const auto refuse_ngksi = [&](uint8_t value) {
    if (value < nas::KeySetId::kNone) {
      a.refused_ngksi = static_cast<uint8_t>(a.refused_ngksi | 1U << value);
    }
  };
  refuse_ngksi(request.ngksi.value);
  if (request.non_current_ngksi) {
    refuse_ngksi(request.non_current_ngksi->value);
  }
  if (known != nullptr && known->security) {
    refuse_ngksi(known->security->ngksi());
  }
  if (const auto* suci = std::get_if<nas::SuciIdentity>(&request.mobile_identity);
      suci != nullptr && c.ue == nullptr) {
    return authenticate(c, suci->copy());
  }
  if (known != nullptr) {  // TS 33.501 V17.16.0 6.1.2
    return authenticate(c, known->supi);
  }
  if (std::holds_alternative<nas::NaiIdentity>(request.mobile_identity)) {
    GSTACK_LOG(core, warn, "5gmm conn={} SUPI format without an IMSI", c.id.value);
    return reject(c, nas::MmCause::ue_identity_not_derived);
  }
  identify(c);
}

// The UE is verified and its whole request is known.
void Gmm::evaluate_registration(Connection& c) {
  UeContext& ue = *c.ue;
  Registration& registration = *c.registration;
  const auto request = decoded<nas::RegistrationRequest>(registration.request);
  const nas::RegistrationKind kind = request.registration_type.kind;
  if (!is_offered(kind)) {
    return reject(c, nas::MmCause::ue_identity_not_derived);
  }
  if (kind == nas::RegistrationKind::initial) {  // 5.5.1.2.8 f
    release_at_gnb(ue, ue.session_set());
    deregister(ue, SmReleaseCause::implicit_deregistration);
    ue.drx = nas::DrxCycle::not_specified;
    ue.usage_setting.reset();
  }
  // core-network.md 1.3
  if (kind == nas::RegistrationKind::initial ||
      (request.update_type && request.update_type->radio_capability_update)) {
    ue.radio_capability.clear();
    ue.radio_capability_for_paging.clear();
    ue.ims_voice_supported.reset();
  }

  Result<AmSubscription> subscription = udm_.am_data(ue.supi);
  if (!subscription) {
    const bool unknown = subscription.error().code == Errc::not_found;
    GSTACK_LOG(core, error, "5gmm supi={} no subscription: {}", std::string_view(ue.supi.imsi),
               std::string_view(subscription.error().message));
    return reject(c, unknown ? nas::MmCause::ue_identity_not_derived : nas::MmCause::congestion);
  }
  if (subscription.value().blocked) {
    GSTACK_LOG(core, warn, "5gmm supi={} is blocked", std::string_view(ue.supi.imsi));
    return reject(c, nas::MmCause::illegal_ue);
  }
  std::optional<nas::Nssai<8>> requested = request.requested_nssai;
  if (kind == nas::RegistrationKind::periodic_updating && ue.registered) {
    requested = ue.allowed_nssai;
  }
  registration.slices = select_slices(config_.slices, subscription.value().nssai, requested);
  if (registration.slices.allowed.empty()) {
    GSTACK_LOG(core, warn, "5gmm supi={} no slice allowed", std::string_view(ue.supi.imsi));
    return reject(c, nas::MmCause::no_network_slices_available);
  }
  if (!ue.registered) {
    if (registered_ + reserved_ >= config_.max_ues) {
      GSTACK_LOG(core, warn, "5gmm supi={} too many UEs", std::string_view(ue.supi.imsi));
      return reject(c, nas::MmCause::congestion);
    }
    registration.place.emplace(reserved_);
  }
  ue.subscription = std::move(subscription).value();
  ue.allowed_nssai = registration.slices.allowed;
  if (request.ue_security_capability) {
    ue.security_capability = *request.ue_security_capability;
  }
  const auto store = [](const std::optional<nas::Octets>& received, Bytes& kept) {
    if (received) {
      kept.assign(received->begin(), received->end());
    }
  };
  store(request.mm_capability, ue.mm_capability);
  store(request.s1_ue_network_capability, ue.s1_network_capability);
  if (request.requested_drx) {
    ue.drx = *request.requested_drx;
  }
  if (request.usage_setting) {
    ue.usage_setting = request.usage_setting;
  }

  if (voice_ == nullptr || !voice_->needs_check(ue)) {
    return send_accept(c);
  }
  // core-network.md 1.3, steps 7a to 7e: the gNB can ask the UE for its capability only after AS
  // security is set up.
  finish_procedure(c, State::voice_check);
  c.expiries = kMaxExpiries - 1;  // the timer has nothing to repeat
  start_timer(c, kT3510);
  if (c.access_stratum == AccessStratum::none) {
    c.access_stratum = AccessStratum::requested;
    n2_.setup_context(c.id, {.kgnb = ue.security->derive_kgnb(c.kgnb_count),
                             .security_capability = ue.security_capability,
                             .allowed_nssai = ue.allowed_nssai,
                             .nas = {},
                             .radio_capability = ue.radio_capability,
                             .sessions = {},
                             .ue_ambr = {}});
  } else if (c.access_stratum == AccessStratum::active) {
    voice_->start_check(c);
  }
}

// 5.5.1.2.4, 5.5.1.3.4
void Gmm::send_accept(Connection& c) {
  UeContext& ue = *c.ue;
  Registration& registration = *c.registration;
  const auto request = decoded<nas::RegistrationRequest>(registration.request);
  const bool context_lost =
      !ue.registered && request.registration_type.kind != nas::RegistrationKind::initial;
  if (!ue.registered) {
    ue.registered = true;
    ++registered_;
    registration.place.reset();
  }

  nas::RegistrationAccept accept;
  if (request.pdu_session_status) {
    for (uint8_t id = 1; id <= kMaxPduSessionId; ++id) {
      if (ue.sessions[id] && !request.pdu_session_status->contains(id)) {
        end_session(ue, id, SmReleaseCause::not_in_ue_status);
      }
    }
  }
  const nas::PduSessionSet uplink = request.uplink_data_status.value_or(nas::PduSessionSet{});
  nas::PduSessionSet wanted = procedures_->wanted_sessions(ue);
  wanted.bits = static_cast<uint16_t>(wanted.bits | uplink.bits);
  nas::PduSessionSet failed;
  const std::vector<SessionSetup> setups = activate(ue, wanted, failed);
  if (request.uplink_data_status) {
    accept.reactivation_result =
        nas::PduSessionSet{static_cast<uint16_t>(failed.bits & uplink.bits)};
  }
  if (request.pdu_session_status || context_lost) {
    accept.pdu_session_status = ue.session_set();
  }

  accept.guti = assign_guti(ue, registration.used_guti);
  // The TAI of the UE is always in the list, or it would come back with a mobility update at once.
  ue.tai_list.clear();
  if (c.tai.plmn == plmn_) {
    ue.tai_list.push_back(c.tai);
  }
  for (const uint32_t tac : config_.tracking_areas) {
    const nas::Tai tai{plmn_, tac};
    if (std::find(ue.tai_list.begin(), ue.tai_list.end(), tai) == ue.tai_list.end() &&
        !ue.tai_list.try_push_back(tai)) {
      break;
    }
  }
  accept.tai_list = ue.tai_list;
  accept.allowed_nssai = ue.allowed_nssai;
  Bytes extended_rejected;
  set_rejected_nssai(accept, registration.slices.rejected, ue.mm_capability, extended_rejected);
  ue.ims_voice_granted = voice_ != nullptr && voice_->grant(ue);
  accept.network_feature_support.emplace();
  accept.network_feature_support->ims_voice_3gpp = ue.ims_voice_granted;
  accept.t3512 = config_.timers.coded_t3512();
  if (request.requested_drx) {
    accept.negotiated_drx = ue.drx;
  }

  finish_procedure(c, State::accept_sent);
  c.sent = encoded(accept);
  if (deliver(c, c.sent, setups)) {
    start_timer(c, config_.timers.t3550);
  }
}

void Gmm::complete_registration(Connection& c) {
  UeContext& ue = *c.ue;
  confirm_guti(ue);
  c.registration.reset();
  finish_procedure(c, State::registered);
  GSTACK_LOG(core, info, "5gmm conn={} supi={} imeisv={} registered", c.id.value,
             std::string_view(ue.supi.imsi), std::string_view(ue.imeisv));
  if (!c.deferred_deregistration.empty()) {
    const Bytes message = std::exchange(c.deferred_deregistration, {});
    return procedures_->on_deregistration_request(c,
                                                  decoded<nas::UeDeregistrationRequest>(message));
  }
  procedures_->on_connected(c);
}

// 5.5.1.2.5, 5.5.1.3.5. Ends the connection.
void Gmm::reject(Connection& c, nas::MmCause cause) {
  UeContext* ue = c.ue;
  // It may be from somebody else, while a reject would go to the UE with a MAC.
  const bool foreign = ue != nullptr && c.registration && !c.registration->verified;
  if (foreign || (ue == nullptr && cause == nas::MmCause::congestion)) {
    // Without a MAC the UE would not take our T3346 but wait 15 to 30 minutes (5.5.1.2.5; TS 24.008
    // V17.9.0 table 11.3a). After a release it tries again when T3511 expires, 10 s (5.5.1.2.7 e).
    GSTACK_LOG(core, warn, "5gmm conn={} registration ended without a reject", c.id.value);
    return close(c, n2_cause::kNasUnspecified, AnReleaseCause::other);
  }
  GSTACK_ASSERT((ue != nullptr || may_go_unprotected(cause)) && "core-network.md 2.5");
  nas::RegistrationReject message;
  message.cause = cause;
  if (cause == nas::MmCause::congestion) {
    message.t3346 = back_off();
  }
  bool initial = false;
  Bytes extended_rejected;
  if (c.registration) {
    const auto request = decoded<nas::RegistrationRequest>(c.registration->request);
    initial = is_initial(request.registration_type.kind);
    if (cause == nas::MmCause::no_network_slices_available) {
      set_rejected_nssai(message, c.registration->slices.rejected,
                         request.mm_capability.value_or(nas::Octets{}), extended_rejected);
    }
  }
  GSTACK_LOG(core, warn, "5gmm conn={} registration rejected, cause={}", c.id.value, cause);
  send(c, message);
  if (ue != nullptr && (initial || ends_context(cause))) {
    deregister(*ue, SmReleaseCause::implicit_deregistration);
  }
  close(c, n2_cause::kNasNormalRelease, AnReleaseCause::other);
  if (ue != nullptr && ends_context(cause)) {
    forget(*ue);
  }
}

// 5.3.9: the UEs should not come back at the same time. Up to 62 s the coding has steps of 2 s,
// which is what validate() leaves room for.
nas::GprsTimer Gmm::back_off() const {
  const auto base = static_cast<uint32_t>(config_.timers.t3346.count());
  return nas::GprsTimer::at_most(std::chrono::seconds(base + 2 * (random_() % (base / 4 + 1))));
}

}  // namespace gstack::core::amf
