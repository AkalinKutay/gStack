#pragma once

#include "core/types.h"

namespace gstack::core {

enum class ImsState : uint8_t {
  link_lost,  // one of the three peers is gone and with it the state it held
  down,       // ims.down_hold_s after link_lost, and at startup
  up          // CER/CEA done with all three peers
};
// Implemented by AMF, SMF, PCF and the HSS function (core-network.md 7.4)
class ImsStateSink {
 public:
  virtual ~ImsStateSink() = default;
  virtual void on_ims_state(ImsState) = 0;  // from the EventQueue
};
enum class DeregReason : uint8_t { ims_session_released, ue_deregistered };  // Reason-Code 0; text
// Cx RTR; called only by the SMF, when it deletes an ims session
class ImsDeregistration {
 public:
  virtual ~ImsDeregistration() = default;
  // All IMPUs in one RTR; no message without an IMS registration. From the EventQueue.
  virtual void deregister(const Supi&, DeregReason) = 0;
};

}  // namespace gstack::core
