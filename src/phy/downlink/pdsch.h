#pragma once

#include <cstdint>
#include <optional>
#include <span>

#include "common/rt/rt_path.h"
#include "common/time/slot_point.h"
#include "phy/api/messages.h"
#include "phy/common/resource_grid.h"
#include "phy/downlink/pdsch_mapping.h"

namespace gstack::phy {

// PDSCH with its DM-RS, from the transport block to the grid: TS 38.212 V17.13.0 7.2,
// TS 38.211 V17.11.0 7.3.1, 7.4.1.1 (phy.md 2.3). One layer, mapping type A, single-symbol DM-RS of
// type 1 on port 1000. The object does not change: threads may encode PDSCHs of one slot at the
// same time.
class PdschEncoder {
 public:
  // For the set-up. Empty if the SSB does not fit into the carrier, if the carrier has more RBs
  // than 40 MHz, or if dmrs_type_a_position is not 2 or 3.
  [[nodiscard]] static std::optional<PdschEncoder> create(const ConfigRequest& cell) noexcept;

  // Writes one PDSCH to antenna 0. tb: the bytes of TxTb.tb. ssb_blocks: SsbEncoder::blocks(slot).
  //
  // False, and nothing is written, if the PDU is invalid (phy.md 2.3, 6.3): a value that the
  // standard or this encoder does not know, a TB size or base graph other than the calculated one
  // (only with new_data), no TBS_LBRM, a place outside the BWP, a prohibited overlap with an
  // SS/PBCH block, or DM-RS on REs that are not available. The last one includes every PDSCH that
  // touches the RBs of SS/PBCH block 0, whatever rate_match_ssb says. Overlaps with other PDUs are
  // not found here: the scheduler keeps them apart.
  //
  // mcs_index and mcs_table are not used; qam_order and code_rate_x10240 count.
  [[nodiscard]] GSTACK_RT bool encode(SlotPoint slot, const PdschPdu& pdu,
                                      std::span<const uint8_t> tb, uint8_t ssb_blocks,
                                      ResourceGrid& grid) const noexcept;

 private:
  explicit PdschEncoder(const detail::PdschCell& cell) noexcept : cell_(cell) {}

  detail::PdschCell cell_;
};

}  // namespace gstack::phy
