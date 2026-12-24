#pragma once

#include <chrono>
#include <functional>
#include <map>

#include "core/ausf/api.h"
#include "core/udm/api.h"

namespace gstack::core::ausf {

// timers.t3560_s and max_ues of core.yaml: the values of the AMF, whose limits these follow.
struct AusfConfig {
  std::chrono::seconds t3560{6};
  uint32_t max_ues = 1024;  // connections, each with one context at most

  // How long a challenge can be answered. The AMF gives a UE that refuses the ngKSI (#71) the same
  // challenge again, three times in all, and waits 5 x T3560 each time (TS 24.501 V17.18.1
  // 5.4.1.3.7 b and e). An AMF that ends every context never sees this limit.
  std::chrono::seconds context_lifetime() const noexcept { return (3 * 5 + 1) * t3560; }
};

// 5G AKA, TS 33.501 V17.16.0 6.1.3.2. Runs on core-ctrl; no locks.
//
// Contexts of the same SUPI do not know of each other. SUCIs and 5G-GUTIs go over the air in the
// clear: if a new request ended the old one, or if a SUPI had a limit of its own, whoever repeats
// them could end the registration of the phone.
class AusfService final : public Ausf {
 public:
  using Clock = std::function<std::chrono::steady_clock::time_point()>;
  AusfService(AusfConfig config, Udm& udm, Clock clock = std::chrono::steady_clock::now);

  // no_resource: max_ues are running; the UDM is not asked then
  Result<SeAuthVector> authenticate(const SuciOrSupi& id, std::string_view snn,
                                    const std::optional<ResyncInfo>& resync) override;
  Result<AuthConfirmed> confirm(AuthCtxId ctx, const Key128& res_star) override;
  void abandon(AuthCtxId ctx, AbandonReason reason) override;

  // Expired ones count until the next authenticate().
  size_t running() const noexcept { return contexts_.size(); }

 private:
  struct Context {
    Supi supi;
    bool by_suci = false;
    Key128 xres_star;
    Key256 kseaf;
    std::chrono::steady_clock::time_point expiry;
  };

  const AusfConfig config_;
  Udm& udm_;
  const Clock clock_;
  std::map<uint32_t, Context> contexts_;  // by AuthCtxId
  uint32_t last_id_ = 0;
};

}  // namespace gstack::core::ausf
