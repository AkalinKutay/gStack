#pragma once

// UCI on a PUSCH with UL-SCH: how many resource elements each part gets, TS 38.212 V17.13.0
// 6.3.2.4, and where they lie, 6.2.7. Internal to uplink/ and its tests; PuschGrant holds one.
//
// All counters of the standard are multiples of N_L Q_m, so resource elements are counted here:
// Q' = G / (N_L Q_m).

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "common/rt/rt_path.h"
#include "common/types.h"
#include "phy/api/messages.h"
#include "phy/common/resource_grid.h"

namespace gstack::phy::detail {

// In the order of 6.2.7. Up to 2 bits of HARQ-ACK do not take part in the rate matching of the
// others: they overwrite some of the elements that step 1 reserves.
enum class PuschUciPart : uint8_t { Reserved, Harq, Csi1, Csi2 };

// The resource elements of a part in one OFDM symbol: numbers 0, step, 2 step, ... of those that
// are open to the part there, by ascending subcarrier.
struct PuschUciRun {
  PuschUciPart part;
  uint8_t symbol;  // from the first one of the PUSCH
  uint16_t step, count;
};

struct PuschUciLayout {
  uint16_t n_reserved = 0;  // for up to 2 bits of HARQ-ACK
  uint16_t n_harq = 0, n_csi1 = 0, n_csi2 = 0;
  bool punctured = false;  // the HARQ-ACK overwrites other elements
  uint16_t n_taken = 0;    // elements that the UL-SCH loses to its rate matching
  // By part, and in the order in which the coded bits of a part fill the elements. A part goes
  // through the symbols of the PUSCH once for each hop.
  static constexpr size_t kMaxRuns = 4 * (kSymbolsPerSlot + kSymbolsPerSlot / 2);
  StaticVector<PuschUciRun, kMaxRuns> runs;
};

struct PuschUciShape {
  // Of every OFDM symbol of the PUSCH: elements open to UCI, which is none beside DM-RS.
  std::span<const uint16_t> n_open;
  uint8_t first_hop_symbols;  // all of them without frequency hopping
  uint32_t code_block_bits;   // sum of K_r of the UL-SCH, filler bits included
  uint8_t qam_order;
};

// False if the standard has no answer: an unknown index, CSI part 2 without part 1, more bits than
// a UciEntry holds, or a part that gets no elements, too few for its code, or none where 6.2.7
// looks for them.
[[nodiscard]] GSTACK_RT bool make_pusch_uci_layout(const PuschUci& uci, const PuschUciShape& shape,
                                                   PuschUciLayout& out) noexcept;

}  // namespace gstack::phy::detail
