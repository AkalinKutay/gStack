#include "core/ausf/ausf_service.h"

#include <utility>

#include "common/log/log.h"
#include "core/security/api.h"

namespace gstack::core::ausf {

AusfService::AusfService(AusfConfig config, Udm& udm, Clock clock)
    : config_(config), udm_(udm), clock_(std::move(clock)) {}

Result<SeAuthVector> AusfService::authenticate(const SuciOrSupi& id, std::string_view snn,
                                               const std::optional<ResyncInfo>& resync) {
  const auto now = clock_();
  if (const size_t expired =
          std::erase_if(contexts_, [&](const auto& entry) { return entry.second.expiry <= now; });
      expired != 0) {
    GSTACK_LOG(core, warn, "authentications expired: count={}", expired);
  }
  // Before the UDM: a request that is refused must not cost a SUCI decryption and an SQN.
  if (contexts_.size() >= config_.max_ues) {
    GSTACK_LOG(core, warn, "authentication refused: running={}", contexts_.size());
    return Error{Errc::no_resource, "too many authentications are running"};
  }
  Result<HomeAuthVector> made = udm_.get_auth_vector(id, snn, resync);
  if (!made) {
    return made.error();
  }
  HomeAuthVector& home = made.value();
  // The 5G SE AV, steps 3 to 5. K_AUSF ends here: no service that needs it later is offered.
  const AuthCtxId ctx{++last_id_};
  SeAuthVector vector{ctx, home.rand, home.autn, derive_hres_star(home.rand, home.xres_star)};
  contexts_.insert_or_assign(
      ctx.value, Context{std::move(home.supi), std::holds_alternative<Suci>(id), home.xres_star,
                         derive_kseaf(home.kausf, snn), now + config_.context_lifetime()});
  return vector;
}

// Steps 11 and 12.
Result<AuthConfirmed> AusfService::confirm(AuthCtxId ctx, const Key128& res_star) {
  auto node = contexts_.extract(ctx.value);
  if (node.empty() || node.mapped().expiry <= clock_()) {
    return Error{Errc::invalid_state, "no such authentication"};
  }
  Context& context = node.mapped();
  if (context.xres_star != res_star) {
    GSTACK_LOG(core, warn, "wrong RES*: supi={}", std::string_view(context.supi.imsi));
    return Error{Errc::permission_denied, "wrong RES*"};
  }
  return AuthConfirmed{std::move(context.supi), context.kseaf};
}

// The AMF, which may not know the SUPI yet, leaves the message to the AUSF (core-network.md 2.5).
void AusfService::abandon(AuthCtxId ctx, AbandonReason reason) {
  const auto node = contexts_.extract(ctx.value);
  if (node.empty()) {
    return;
  }
  const Context& context = node.mapped();
  const std::string_view supi = context.supi.imsi;
  switch (reason) {
    case AbandonReason::mac_failure:
      if (context.by_suci) {
        GSTACK_LOG(core, error,
                   "MAC failure, K, OPc or the AMF field do not match the SIM: supi={}", supi);
      } else {
        // The 5G-GUTI may have led to the wrong subscriber; the AMF now asks for the SUCI.
        GSTACK_LOG(core, warn, "MAC failure after a 5G-GUTI: supi={}", supi);
      }
      break;
    case AbandonReason::non_5g_authentication:
      GSTACK_LOG(core, warn, "the UE saw the separation bit 0: supi={}", supi);
      break;
    case AbandonReason::synch_failure:
      GSTACK_LOG(core, info, "the SIM refused the SQN: supi={}", supi);
      break;
    case AbandonReason::wrong_response:
      GSTACK_LOG(core, warn, "wrong RES*: supi={}", supi);
      break;
    case AbandonReason::timeout:
      GSTACK_LOG(core, info, "no answer to the authentication: supi={}", supi);
      break;
    case AbandonReason::connection_lost:
      GSTACK_LOG(core, info, "connection lost during the authentication: supi={}", supi);
      break;
  }
}

}  // namespace gstack::core::ausf
