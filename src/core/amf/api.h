#pragma once

#include "core/smf/api.h"

namespace gstack::core {

// defer: the AMF keeps n1 until the UE is CM-CONNECTED for another reason, e.g. when a voice flow
// is deleted (core-network.md 7.4, TS 23.502 4.3.3.2 step 3b)
enum class OnIdle : uint8_t { page, defer };
enum class N1N2Status : uint8_t { sent, paging, deferred, not_reachable };
// For an idle UE the AMF keeps every n1, in order, and no n2 (TS 23.502 4.2.3.3 step 3b). When the
// UE is connected it requests the n2 from the SMF again (update, activate), but only for a session
// that had one; a session with n1 alone gets its messages without the user plane.
struct N1N2Message {
  PduSessionKey key;
  std::optional<Bytes> n1;  // 5GSM message
  std::optional<N2SmRequest> n2;
  OnIdle on_idle = OnIdle::page;
};
// Namf_Communication; called by the SMF
class AmfN1N2 {
 public:
  virtual ~AmfN1N2() = default;
  virtual N1N2Status n1n2_transfer(N1N2Message) = 0;
  // A session the SMF released itself (SMContextStatusNotify). From the EventQueue: the UE may have
  // established the PDU session ID again, so the AMF ignores a reference it does not know.
  virtual void sm_context_released(SmContextRef) = 0;
};

}  // namespace gstack::core
