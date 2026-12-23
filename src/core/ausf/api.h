#pragma once

#include "core/types.h"

namespace gstack::core {

using AuthCtxId = Id<struct AuthCtxTag, uint32_t>;
struct SeAuthVector {
  AuthCtxId ctx;
  Rand rand;
  Autn autn;
  Key128 hxres_star;
};
struct AuthConfirmed {
  Supi supi;
  Key256 kseaf;
};
enum class AbandonReason : uint8_t {
  mac_failure,            // #20; the AUSF logs the SUPI, which the AMF does not know yet
  non_5g_authentication,  // #26
  synch_failure,          // #21
  wrong_response,         // HRES* is not HXRES*
  timeout,                // T3560
  connection_lost
};
// Nausf_UEAuthentication. A NAS connection has one context at most: before a new authenticate(),
// also one with ResyncInfo, the AMF abandons the old one. #71 repeats the same challenge and keeps
// the context.
class Ausf {
 public:
  virtual ~Ausf() = default;
  // Errors as Udm::get_auth_vector()
  virtual Result<SeAuthVector> authenticate(const SuciOrSupi&, std::string_view snn,
                                            const std::optional<ResyncInfo>&) = 0;
  // Ends the context in any case. permission_denied: wrong RES*; invalid_state: no such context.
  virtual Result<AuthConfirmed> confirm(AuthCtxId, const Key128& res_star) = 0;
  virtual void abandon(AuthCtxId, AbandonReason) = 0;  // an unknown context is ignored
};

}  // namespace gstack::core
