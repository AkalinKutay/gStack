#include "tests/core/fakes/fake_ausf.h"

#include <algorithm>
#include <utility>

#include "core/security/api.h"

namespace gstack::core::fakes {

Key128 FakeAusf::res_star(AuthCtxId ctx) const {
  const auto it = contexts_.find(ctx.value);
  GSTACK_ASSERT(it != contexts_.end() && "no such authentication");
  return it->second.vector.xres_star;
}

Result<SeAuthVector> FakeAusf::authenticate(const SuciOrSupi& id, std::string_view snn,
                                            const std::optional<ResyncInfo>& resync) {
  core_.record("Ausf.authenticate");
  authenticate_calls.push_back({id, std::string(snn), resync});
  const bool open = resync && std::any_of(contexts_.begin(), contexts_.end(), [&](const auto& c) {
                      return c.second.vector.rand.v == resync->rand.v;
                    });
  GSTACK_ASSERT(!open && "abandon() the context of the AUTS first");
  if (std::optional<Error> fault = authenticate_faults.next()) {
    return *std::move(fault);
  }
  Result<HomeAuthVector> home = udm_.get_auth_vector(id, snn, resync);
  if (!home) {
    return home.error();
  }
  const AuthCtxId ctx{next_id_++};
  const HomeAuthVector& vector = home.value();
  SeAuthVector out{ctx, vector.rand, vector.autn, derive_hres_star(vector.rand, vector.xres_star)};
  contexts_.emplace(ctx.value, Context{std::move(home).value(), std::string(snn)});
  return out;
}

Result<AuthConfirmed> FakeAusf::confirm(AuthCtxId ctx, const Key128& res_star) {
  core_.record("Ausf.confirm");
  confirm_calls.push_back({ctx, res_star});
  if (std::optional<Error> fault = confirm_faults.next()) {
    return *std::move(fault);
  }
  // One attempt per vector, whatever its result.
  const auto node = contexts_.extract(ctx.value);
  if (node.empty()) {
    return Error{Errc::invalid_state, "no such authentication"};
  }
  const Context& context = node.mapped();
  if (context.vector.xres_star != res_star) {
    return Error{Errc::permission_denied, "wrong RES*"};
  }
  return AuthConfirmed{context.vector.supi, derive_kseaf(context.vector.kausf, context.snn)};
}

void FakeAusf::abandon(AuthCtxId ctx, AbandonReason reason) {
  core_.record("Ausf.abandon");
  abandon_calls.push_back({ctx, reason});
  contexts_.erase(ctx.value);
}

}  // namespace gstack::core::fakes
