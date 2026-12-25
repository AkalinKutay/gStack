#pragma once

#include "common/metrics/metrics.h"
#include "common/rt/rt_path.h"
#include "common/time/slot_point.h"
#include "phy/api/l1.h"
#include "phy/api/messages.h"

namespace gstack::phy {

// The producer of ind_dl, for l1-dl only. The last free place belongs to a ControlResponse: an
// Error that would take it is dropped and counted (phy.md 6.1).
class DlIndications {
 public:
  explicit DlIndications(const L1Ports& ports)
      : ring_(ports.ind_dl),
        ran_slot_(ports.ran_slot),
        dropped_(metrics::counter("ind_dl_dropped")) {}

  GSTACK_RT void error(SlotPoint slot, const ErrorIndication& error) noexcept;
  // The whole message or a part of it.
  GSTACK_RT void error(SlotPoint slot, MessageId message, ErrorCode code) noexcept {
    error(slot, {.message = message, .code = code, .pdu_type = PduType::None, .rnti = 0, .pdu = 0});
  }
  // Wakes ran-slot, which has no ticks before Start and after Stop.
  GSTACK_RT void respond(MessageId message, ErrorCode code) noexcept;

 private:
  IndDlRing& ring_;
  Notifier& ran_slot_;
  metrics::Counter& dropped_;
};

}  // namespace gstack::phy
