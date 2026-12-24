#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "common/rt/rt_path.h"
#include "common/time/slot_point.h"
#include "common/types.h"
#include "phy/api/messages.h"
#include "phy/common/frequency.h"
#include "phy/common/resource_grid.h"
#include "phy/polar/encoder.h"
#include "phy/sequences/sync.h"

namespace gstack::phy {

inline constexpr size_t kMaxSsb = 8;  // L_max above 3 GHz, TS 38.213 V17.14.0 4.1

// SS/PBCH blocks of one cell, case C: TS 38.212 V17.13.0 7.1, TS 38.211 V17.11.0 7.4.3 (phy.md
// 2.1). All that depends on neither the SFN nor the MIB is made once per configuration; after that
// the object does not change.
class SsbEncoder {
 public:
  // For the set-up. Empty if the SSB does not fit into the carrier, if ConfigRequest.ssb does not
  // agree with ssb_arfcn or has a value that the standard does not define, or if accepts() is false
  // for its MIB.
  [[nodiscard]] static std::optional<SsbEncoder> create(const ConfigRequest& cell) noexcept;

  // Bit i: SS/PBCH block i is sent in this slot.
  [[nodiscard]] GSTACK_RT uint8_t blocks(SlotPoint slot) const noexcept;

  // The check of SsbPdu.mib in phy.md 1.3: the message is a MIB and describes this cell, with a
  // CORESET 0 inside the carrier. The SFN field does not count.
  [[nodiscard]] GSTACK_RT bool accepts(uint32_t mib) const noexcept;

  // Writes blocks(slot) to antenna 0, relative to the EPRE of the SSS. mib: as in SsbPdu; the SFN
  // and the half frame come from slot. The unused subcarriers of the block are not touched.
  GSTACK_RT void encode(SlotPoint slot, uint32_t mib, ResourceGrid& grid) const noexcept;

 private:
  static constexpr size_t kPbchSymbols = 432, kPbchDmrs = 144;
  static constexpr size_t kPbchBits = 2 * kPbchSymbols;  // E

  SsbEncoder() noexcept = default;

  void write_block(size_t index, std::span<const uint8_t, kPbchBits / 8> coded,
                   ResourceGrid& grid) const noexcept;

  CarrierLayout carrier_{};
  SsbPlacement placement_{};
  uint32_t first_subcarrier_ = 0;  // of the grid
  uint16_t n_id_ = 0;
  uint8_t dmrs_type_a_position_ = 0;
  uint8_t sent_ = 0;                     // bit i: block i
  uint8_t half_frames_ = 0;              // period
  uint8_t half_frame_ = 0;               // within the period
  std::array<cf32, kSyncLength> pss_{};  // with the power offset
  std::array<cf32, kSyncLength> sss_{};
  std::array<std::array<cf32, kPbchDmrs>, kMaxSsb> dmrs_{};
  PolarCode code_{};
};

}  // namespace gstack::phy
