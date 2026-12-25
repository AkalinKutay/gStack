#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "common/rt/rt_path.h"
#include "common/time/slot_point.h"
#include "common/types.h"
#include "phy/api/l1.h"
#include "phy/api/messages.h"
#include "phy/common/resource_grid.h"
#include "phy/processor/control_cell.h"
#include "phy/processor/ul_indications.h"
#include "phy/processor/ul_schedule.h"
#include "phy/uplink/harq_buffer.h"
#include "phy/uplink/pucch_receiver.h"
#include "phy/uplink/pusch_grant.h"
#include "phy/uplink/pusch_receiver.h"

namespace gstack::phy {

// A PUSCH whose DM-RS were there: what is left is rate dematching and decoding. No two of a slot
// have the same HARQ process.
struct FoundPusch {
  GrantedPusch granted;
  std::span<const int8_t> ul_sch;
  CrcEntry crc;  // complete but for the outcome of decoding
};
using FoundPuschs = StaticVector<FoundPusch, kMaxPusch>;

// PUCCH, and PUSCH up to its UCI, in l1-ul (phy.md 3.3, steps 1 to 10). Writes every result that
// does not need the LDPC decoder: the Uci of all PDUs, and the Crc where nothing is to be decoded.
class UlFrontEnd {
 public:
  // At start-up. The objects outlive this one.
  UlFrontEnd(const L1Options& limits, HarqBuffer& harq, UlIndications& indications);

  // cell stays in place until the next call.
  GSTACK_RT void configure(const CellContext& cell) noexcept { cell_ = &cell; }

  // grid is not needed afterwards. The result refers to request and is valid until the next call.
  GSTACK_RT const FoundPuschs& receive(const UlTtiRequest& request,
                                       const ResourceGrid& grid) noexcept;
  // Nothing of the slot was received: all PDUs end as NotProcessed.
  GSTACK_RT void close(const UlTtiRequest& request) noexcept;

  // The PUSCHs that receive() would accept. For the iteration plan, so it writes nothing. Refers to
  // request, and is valid until the next call.
  GSTACK_RT std::span<const GrantedPusch> examine(const UlTtiRequest& request) noexcept;

 private:
  GSTACK_RT bool is_uplink(SlotPoint slot, uint8_t first_symbol, uint8_t n_symbols) const noexcept;
  GSTACK_RT bool make_grant(SlotPoint slot, const PuschPdu& pdu, PuschGrant& grant) const noexcept;
  GSTACK_RT void receive_pucch(const UlTtiRequest& request, const ResourceGrid& grid) noexcept;
  GSTACK_RT void close(SlotPoint slot, const PuschPdu& pdu) noexcept;

  HarqBuffer& harq_;
  UlIndications& indications_;
  const CellContext* cell_ = nullptr;

  PucchReceiver pucch_;
  PuschReceiver pusch_;
  std::vector<PuschReception> receptions_;  // by PUSCH of the slot
  std::array<PuschGrant, kMaxPusch> grants_, coming_grants_;
  FoundPuschs found_;
  StaticVector<GrantedPusch, kMaxPusch> coming_;
};

}  // namespace gstack::phy
