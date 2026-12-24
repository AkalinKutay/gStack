#pragma once

#include <cstdint>

#include "common/rt/rt_path.h"
#include "common/time/slot_point.h"
#include "common/types.h"
#include "phy/api/messages.h"
#include "phy/common/resource_grid.h"

namespace gstack::phy {

// offsetToCarrier, TS 38.331 V17.18.0 6.3.2. With it no CRB of a grid leaves uint16_t.
inline constexpr uint16_t kMaxOffsetToCarrier = 2199;

static_assert(kMaxDci <= 16, "the result of PdcchEncoder::encode has 16 bits");

// PDCCH with its DM-RS, from the DCI bits to the grid: TS 38.212 V17.13.0 7.3.2 to 7.3.4,
// TS 38.211 V17.11.0 7.3.2, 7.4.1.3 (phy.md 2.2).
class PdcchEncoder {
 public:
  // offset_to_carrier: of ConfigRequest, the CRB of the first RB of the grid; at most
  // kMaxOffsetToCarrier.
  explicit PdcchEncoder(uint16_t offset_to_carrier) noexcept
      : offset_to_carrier_(offset_to_carrier) {
    GSTACK_ASSERT(offset_to_carrier <= kMaxOffsetToCarrier);
  }

  // Writes the DCIs of one CORESET to antenna 0. Returns the invalid ones, bit i for dci[i], of
  // which nothing is written: a size or place that the standard does not define, or a place outside
  // the CORESET. If the CORESET itself is invalid or outside its BWP or the carrier, these are all.
  // DCIs that overlap each other or the SSB are not found here: the scheduler keeps them apart.
  //
  // DciPdu.scrambling_id is n_ID of the scrambling and N_ID of the DM-RS. With
  // kPrecoderAllContiguousRbs the DM-RS reaches beyond the PDCCH. It spares the DCIs of this pdu,
  // but not those of another PDU for the same CORESET, such as the one of the UL grants: all of
  // them then need the same scrambling_id and power_offset_db.
  [[nodiscard]] GSTACK_RT uint16_t encode(SlotPoint slot, const PdcchPdu& pdu,
                                          ResourceGrid& grid) const noexcept;

 private:
  uint16_t offset_to_carrier_;
};

}  // namespace gstack::phy
