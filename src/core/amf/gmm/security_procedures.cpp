#include <algorithm>
#include <string>
#include <string_view>
#include <utility>

#include "core/amf/gmm/gmm.h"
#include "core/amf/gmm/internal.h"

// Identification 5.4.3, 5G AKA 5.4.1.3 and security mode control 5.4.2
namespace gstack::core::amf {
namespace {

constexpr std::array<uint8_t, 2> kAbba{};  // 9.11.3.10; TS 33.501 V17.16.0 A.7.1
constexpr uint8_t kNgksiValues = 7;        // 0 to 6
// After three failures in a row the UE takes the network for a false one and bars the cell
// (5.4.1.3.7), so there is no third retry.
constexpr uint8_t kMaxFailures = 3;

std::string describe(const SuciOrSupi& id) {
  if (const auto* supi = std::get_if<Supi>(&id)) {
    return "supi=" + supi->imsi;
  }
  const Suci& suci = std::get<Suci>(id);
  std::string text = "suci=" + suci.home.mcc + "-" + suci.home.mnc + "-" + suci.routing_indicator +
                     "-" + std::to_string(suci.scheme) + "-" + std::to_string(suci.key_id) + "-";
  for (const uint8_t octet : suci.output) {
    constexpr std::string_view kDigits = "0123456789abcdef";
    text += kDigits[octet >> 4];
    text += kDigits[octet & 0xF];
  }
  return text;
}

}  // namespace

// ---- Identification

void Gmm::identify(Connection& c) {
  start_procedure(c, State::identification, nas::IdentityRequest{nas::IdentityType::suci},
                  config_.timers.t3570);
}

void Gmm::use_identity(Connection& c, const nas::IdentityResponse& response) {
  finish_procedure(c, State::deregistered);
  const auto* suci = std::get_if<nas::SuciIdentity>(&response.mobile_identity);
  if (suci == nullptr) {
    GSTACK_LOG(core, warn, "5gmm conn={} the UE has no SUCI: identity={}", c.id.value,
               response.mobile_identity.index());
    return fail_authentication(c, nas::MmCause::ue_identity_not_derived);
  }
  authenticate(c, suci->copy());
}

// ---- 5G AKA

void Gmm::authenticate(Connection& c, SuciOrSupi id, const std::optional<ResyncInfo>& resync) {
  Authentication& a = *c.authentication;
  a.id = std::move(id);
  Result<SeAuthVector> vector = ausf_.authenticate(a.id, snn_, resync);
  if (!vector) {
    const Error& error = vector.error();
    // core-network.md 8.2, error codes
    const bool unknown = error.code == Errc::not_found || error.code == Errc::permission_denied ||
                         error.code == Errc::parse_error;
    if (unknown) {
      GSTACK_LOG(core, warn, "5gmm conn={} {} not authenticated: {}", c.id.value,
                 std::string_view(describe(a.id)), std::string_view(error.message));
    } else {
      GSTACK_LOG(core, error, "5gmm conn={} {} not authenticated: {}", c.id.value,
                 std::string_view(describe(a.id)), std::string_view(error.message));
    }
    return fail_authentication(
        c, unknown ? nas::MmCause::ue_identity_not_derived : nas::MmCause::congestion);
  }
  SeAuthVector& v = vector.value();
  a.context = v.ctx;
  a.rand = v.rand;
  a.autn = v.autn;
  a.hxres_star = v.hxres_star;
  challenge(c);
}

void Gmm::challenge(Connection& c) {
  Authentication& a = *c.authentication;
  a.ngksi = 0;
  while ((unsigned{a.refused_ngksi} >> a.ngksi & 1U) != 0) {
    ++a.ngksi;
  }
  GSTACK_ASSERT(a.ngksi < kNgksiValues);
  nas::AuthenticationRequest request;
  request.ngksi = {a.ngksi, false};
  request.abba = BytesView(kAbba);
  request.rand = a.rand;
  request.autn = a.autn;
  start_procedure(c, State::authentication, request, config_.timers.t3560);
}

// The answers come in the order of the challenges. The UE answers a repeated challenge with the
// same RES* again (5.4.1.3.3), so the entry stays.
bool Gmm::answers_replaced_challenge(Connection& c, const std::optional<Key128>& res_star) {
  const auto begin = c.replaced_challenges.begin();
  const auto end = c.replaced_challenges.end();
  const auto it = std::find_if(begin, end, [&](const ReplacedChallenge& challenge) {
    return res_star && derive_hres_star(challenge.rand, *res_star) == challenge.hxres_star;
  });
  if (it == end) {
    return false;
  }
  std::for_each(begin, it, [](ReplacedChallenge& before) { before.answers = 0; });
  if (it->answers > 0) {
    --it->answers;
  }
  return true;
}

void Gmm::check_response(Connection& c, const nas::AuthenticationResponse& response) {
  if (answers_replaced_challenge(c, response.res_star)) {
    return;  // the timer goes on for the challenge that counts
  }
  c.replaced_challenges.clear();
  Authentication& a = *c.authentication;
  c.timer.stop();
  // Without a RES* the answer is as wrong as with a false one.
  if (!response.res_star || derive_hres_star(a.rand, *response.res_star) != a.hxres_star) {
    abandon(c, AbandonReason::wrong_response);
    return refuse_response(c);
  }
  Result<AuthConfirmed> confirmed =
      ausf_.confirm(*std::exchange(a.context, std::nullopt), *response.res_star);
  if (!confirmed) {
    if (confirmed.error().code == Errc::permission_denied) {
      return refuse_response(c);
    }
    GSTACK_LOG(core, error, "5gmm conn={} RES* not confirmed: {}", c.id.value,
               std::string_view(confirmed.error().message));
    return fail_authentication(c, nas::MmCause::congestion);
  }
  command_security_mode(c, confirmed.value().supi, confirmed.value().kseaf);
}

// 5.4.1.3.5
void Gmm::refuse_response(Connection& c) {
  GSTACK_LOG(core, warn, "5gmm conn={} {} wrong RES*", c.id.value,
             std::string_view(describe(c.authentication->id)));
  if (std::holds_alternative<Suci>(c.authentication->id)) {
    return reject_authentication(c);
  }
  identify(c);
}

// 5.4.1.3.7 c to f, core-network.md 2.4
void Gmm::handle_authentication_failure(Connection& c, const nas::AuthenticationFailure& failure) {
  Authentication& a = *c.authentication;
  const auto replaced =
      std::find_if(c.replaced_challenges.begin(), c.replaced_challenges.end(),
                   [](const ReplacedChallenge& challenge) { return challenge.answers > 0; });
  if (replaced != c.replaced_challenges.end()) {
    // It does not say which challenge it answers. If it was the last one, the UE says so again when
    // T3560 repeats the challenge.
    --replaced->answers;
    return;
  }
  c.replaced_challenges.clear();
  const bool synch_failure = failure.cause == nas::MmCause::synch_failure && failure.auts;
  if (synch_failure && a.auts && a.auts->v == failure.auts->v) {
    return;  // the answer to a retransmission of the challenge before
  }
  c.timer.stop();
  ++a.failures;
  GSTACK_LOG(core, warn, "5gmm conn={} {} authentication failure, cause={}", c.id.value,
             std::string_view(describe(a.id)), failure.cause);
  if (synch_failure) {
    abandon(c, AbandonReason::synch_failure);
    if (++a.synch_failures > 1 || a.failures == kMaxFailures) {
      return fail_authentication(c, nas::MmCause::ue_identity_not_derived);
    }
    a.auts = failure.auts;
    return authenticate(c, a.id, ResyncInfo{a.rand, *failure.auts});
  }
  a.synch_failures = 0;
  if (failure.cause == nas::MmCause::ngksi_already_in_use) {
    if (a.failures == kMaxFailures) {
      abandon(c, AbandonReason::wrong_response);
      return fail_authentication(c, nas::MmCause::ue_identity_not_derived);
    }
    a.refused_ngksi = static_cast<uint8_t>(a.refused_ngksi | 1U << a.ngksi);
    return challenge(c);
  }
  switch (failure.cause) {
    case nas::MmCause::mac_failure:
      abandon(c, AbandonReason::mac_failure);
      break;
    case nas::MmCause::non_5g_authentication_unacceptable:
      abandon(c, AbandonReason::non_5g_authentication);
      break;
    default:
      abandon(c, AbandonReason::wrong_response);
  }
  if (std::exchange(a.challenge_refused, true) || a.failures == kMaxFailures) {
    return reject_authentication(c);
  }
  identify(c);
}

void Gmm::abandon(Connection& c, AbandonReason reason) {
  if (c.authentication && c.authentication->context) {
    ausf_.abandon(*std::exchange(c.authentication->context, std::nullopt), reason);
  }
}

void Gmm::reject_authentication(Connection& c) {
  send(c, nas::AuthenticationReject{});
  if (UeContext* ue = c.ue) {
    deregister(*ue, SmReleaseCause::implicit_deregistration);
    close(c, n2_cause::kNasAuthenticationFailure, AnReleaseCause::other);
    return forget(*ue);
  }
  close(c, n2_cause::kNasAuthenticationFailure, AnReleaseCause::other);
}

// 5G AKA cannot go on, but nothing says that the UE is a false one.
void Gmm::fail_authentication(Connection& c, nas::MmCause cause) {
  if (c.registration) {
    return reject(c, cause);
  }
  // A registered UE that was to get new keys goes on with the old ones. If it has refused a
  // challenge it waits for another one, T3520, unless its connection ends (5.4.1.3.7).
  if (c.authentication->failures > 0) {
    return close(c, n2_cause::kNasUnspecified, AnReleaseCause::other);
  }
  cancel(c, AbandonReason::connection_lost);
}

// 4.4.3.5
void Gmm::rekey_if_needed(Connection& c) {
  // TS 33.501 V17.16.0 6.9.5.1: no SECURITY MODE COMMAND while the gNB gets a new key
  if (!c.ue->security->needs_rekey() || c.refused_new_keys ||
      c.access_stratum == AccessStratum::requested ||
      c.access_stratum == AccessStratum::new_key_requested) {
    return;
  }
  const std::optional<SelectedAlgorithms> algorithms =
      select_algorithms(config_, c.ue->security_capability);
  GSTACK_ASSERT(algorithms && "the UE has a security context");
  c.authentication.emplace();
  c.authentication->capability = c.ue->security_capability;
  c.authentication->algorithms = *algorithms;
  c.authentication->refused_ngksi = static_cast<uint8_t>(1U << c.ue->security->ngksi());
  authenticate(c, c.ue->supi);
}

// ---- Security mode control

void Gmm::command_security_mode(Connection& c, const Supi& supi, const Key256& kseaf) {
  const Authentication& a = *c.authentication;
  // TS 33.501 V17.16.0 6.9.5.1. A UE cannot have two subscriptions on one connection either.
  if (c.access_stratum == AccessStratum::requested ||
      c.access_stratum == AccessStratum::new_key_requested ||
      (c.ue != nullptr && c.ue->supi != supi)) {
    return close(c, n2_cause::kNasUnspecified, AnReleaseCause::other);
  }
  c.pending_security.emplace(
      PendingSecurity{supi, a.capability,
                      NasSecurityContext(a.ngksi, derive_kamf(kseaf, supi, 0),
                                         a.algorithms.integrity, a.algorithms.ciphering)});
  nas::SecurityModeCommand command;
  command.algorithms = {static_cast<uint8_t>(a.algorithms.ciphering),
                        static_cast<uint8_t>(a.algorithms.integrity)};
  command.ngksi = {a.ngksi, false};
  command.replayed_ue_security_capability = a.capability;
  command.imeisv_request = nas::ImeisvRequest::requested;
  if (c.registration && !c.registration->complete) {  // 5.4.2.2
    command.additional_information = {.horizontal_derivation = false,
                                      .retransmit_initial_message = true};
  }
  start_procedure(c, State::security_mode, command, config_.timers.t3560);
}

void Gmm::complete_security_mode(Connection& c, const nas::SecurityModeComplete& message,
                                 uint32_t ul_count) {
  PendingSecurity pending = *std::exchange(c.pending_security, std::nullopt);
  c.authentication.reset();
  // See reject().
  const bool foreign = c.ue != nullptr && c.registration && !c.registration->verified;
  UeContext& ue = context_of(pending.supi);
  finish_procedure(c, State::deregistered);
  attach(c, ue);
  c.state = ue.registered ? State::registered : State::deregistered;
  ue.security = std::move(pending.context);
  ue.security_capability = pending.capability;
  if (message.imeisv) {
    ue.imeisv = message.imeisv->digits.view();
  }
  c.secure = true;
  c.kgnb_count = ul_count;  // TS 33.501 V17.16.0 6.8.1.2.2
  if (c.access_stratum == AccessStratum::active) {
    c.access_stratum = AccessStratum::new_key_requested;
    n2_.update_key(c.id, ue.security->derive_kgnb(ul_count), ue.security_capability);
  }
  if (!c.registration) {
    return;
  }
  c.registration->verified = true;
  // 5.4.2.4: the message in the container is the one that started the procedure.
  if (message.nas_message_container) {
    const nas::Octets inner = *message.nas_message_container;
    const nas::Decoded<nas::UplinkMm> decoded = nas::decode_uplink_mm(inner);
    if (!decoded && is_registration_request(decoded.error)) {
      return report_error(c, {.error = &decoded.error});
    }
    const auto* request =
        decoded ? std::get_if<nas::RegistrationRequest>(&*decoded.message) : nullptr;
    if (request != nullptr) {
      // The UE has compared the replayed capability with its own. If they differ here, one of the
      // two is not what the UE sent.
      if (request->ue_security_capability &&
          *request->ue_security_capability != pending.capability) {
        GSTACK_LOG(core, error, "5gmm supi={} the UE security capability was changed on the way",
                   std::string_view(ue.supi.imsi));
        return reject(c, nas::MmCause::ue_security_capabilities_mismatch);
      }
      c.registration->request.assign(inner.begin(), inner.end());
      c.registration->complete = true;
    }
  }
  if (!c.registration->complete) {
    GSTACK_LOG(core, warn, "5gmm supi={} no complete REGISTRATION REQUEST from the UE",
               std::string_view(ue.supi.imsi));
    if (foreign) {
      return close(c, n2_cause::kNasUnspecified, AnReleaseCause::other);
    }
  }
  evaluate_registration(c);
}

// 5.4.2.5: the security context before stays in use.
void Gmm::refuse_security_mode(Connection& c, const nas::SecurityModeReject& message) {
  GSTACK_LOG(core, error, "5gmm conn={} supi={} security mode rejected, cause={}{}", c.id.value,
             std::string_view(c.pending_security->supi.imsi), message.cause,
             std::string_view(message.cause == nas::MmCause::ue_security_capabilities_mismatch
                                  ? ": the UE security capability was changed on the way"
                                  : ""));
  const bool registration = c.registration.has_value();
  cancel(c, AbandonReason::connection_lost);
  if (registration) {
    return close(c, n2_cause::kNasUnspecified, AnReleaseCause::other);
  }
  c.refused_new_keys = true;
}

}  // namespace gstack::core::amf
