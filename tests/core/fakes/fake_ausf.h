#pragma once

#include <map>
#include <optional>
#include <string>
#include <vector>

#include "core/ausf/api.h"
#include "core/udm/api.h"
#include "tests/core/fakes/fake_core.h"

namespace gstack::core::fakes {

// 5G AKA with the vectors of `udm`, a FakeUdm or the real one.
class FakeAusf final : public Ausf {
 public:
  struct AuthenticateCall {
    SuciOrSupi id;
    std::string snn;
    std::optional<ResyncInfo> resync;
  };
  struct ConfirmCall {
    AuthCtxId ctx;
    Key128 res_star;
  };
  struct AbandonCall {
    AuthCtxId ctx;
    AbandonReason reason = AbandonReason::timeout;
  };

  FakeAusf(FakeCore& core, Udm& udm) : core_(core), udm_(udm) {}
  // The RES* that a UE with the right keys sends for a running authentication.
  Key128 res_star(AuthCtxId ctx) const;
  size_t running() const noexcept { return contexts_.size(); }

  Result<SeAuthVector> authenticate(const SuciOrSupi& id, std::string_view snn,
                                    const std::optional<ResyncInfo>& resync) override;
  Result<AuthConfirmed> confirm(AuthCtxId ctx, const Key128& res_star) override;
  void abandon(AuthCtxId ctx, AbandonReason reason) override;

  std::vector<AuthenticateCall> authenticate_calls;
  std::vector<ConfirmCall> confirm_calls;
  std::vector<AbandonCall> abandon_calls;
  Faults authenticate_faults, confirm_faults;

 private:
  struct Context {
    HomeAuthVector vector;
    std::string snn;
  };
  FakeCore& core_;
  Udm& udm_;
  std::map<uint32_t, Context> contexts_;
  uint32_t next_id_ = 1;
};

}  // namespace gstack::core::fakes
