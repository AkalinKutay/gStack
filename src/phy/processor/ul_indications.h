#pragma once

#include <cstdint>

#include "common/buffer/buffer_ptr.h"
#include "common/rt/rt_path.h"
#include "common/time/slot_point.h"
#include "phy/api/messages.h"
#include "phy/api/rings.h"

namespace gstack::phy {

// The producer of ind_ul, for l1-ul only. The ring holds the results of every slot that can be open
// (phy.md 6.1), so a full one is an error of the design.
class UlIndications {
 public:
  explicit UlIndications(IndUlRing& ring) noexcept : ring_(ring) {}

  GSTACK_RT void uci(SlotPoint slot, const UciEntry& entry) noexcept;
  GSTACK_RT void crc(SlotPoint slot, const CrcEntry& entry) noexcept;
  // The RxData comes right behind its Crc. tb: the right goes to L2.
  GSTACK_RT void crc_and_data(SlotPoint slot, const CrcEntry& entry, BufferRef tb) noexcept;
  // Before the Crc or the Uci that closes the PDU.
  GSTACK_RT void error(SlotPoint slot, ErrorCode code, const PuschPdu& pdu) noexcept;
  GSTACK_RT void error(SlotPoint slot, ErrorCode code, const PucchPdu& pdu) noexcept;

 private:
  GSTACK_RT void error(SlotPoint slot, const ErrorIndication& entry) noexcept;
  GSTACK_RT void push(const PhyIndication& indication) noexcept;

  IndUlRing& ring_;
};

}  // namespace gstack::phy
