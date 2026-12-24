#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "common/types.h"

// Zadoff-Chu sequences and the random access preambles made of them. The functions that return
// samples compute sines and cosines: they are for the set-up, not for the slot path.
namespace gstack::phy {

// exp(-j pi root i (i + 1) / length): x_u of TS 38.211 V17.11.0 6.3.3.1, x_q of 5.2.2.1.
[[nodiscard]] cf32 zadoff_chu(uint32_t root, uint32_t i, uint32_t length) noexcept;

inline constexpr uint32_t kPrachLength = 139;  // L_RA of the short preamble formats
inline constexpr uint32_t kPrachPreambles = 64;

// N_CS for zeroCorrelationZoneConfig, L_RA = 139: TS 38.211 V17.11.0 Table 6.3.3.1-7.
inline constexpr uint8_t kPrachShiftStep[16] = {0,  2,  4,  6,  8,  10, 12, 13,
                                                15, 17, 19, 23, 27, 34, 46, 69};

// Sequence number u of logical index i = 0, ..., 137: TS 38.211 V17.11.0 Table 6.3.3.1-4, which
// lists 1, 138, 2, 137, ..., 69, 70.
constexpr uint32_t prach_root(uint32_t logical_index) noexcept {
  const uint32_t pair = logical_index / 2 + 1;
  return logical_index % 2 == 0 ? pair : kPrachLength - pair;
}

struct PrachPreamble {
  uint8_t root;          // u
  uint8_t cyclic_shift;  // C_v
  friend constexpr bool operator==(const PrachPreamble&, const PrachPreamble&) = default;
};

// Preamble 0, ..., 63 of an occasion, unrestricted set, TS 38.211 V17.11.0 6.3.3.1: all shifts of a
// root, then the root with the next logical index. root_sequence_index: prach-RootSequenceIndex,
// below 138. zero_correlation_zone: zeroCorrelationZoneConfig, below 16.
constexpr PrachPreamble prach_preamble(uint32_t root_sequence_index, uint32_t zero_correlation_zone,
                                       uint32_t preamble_index) noexcept {
  GSTACK_ASSERT(root_sequence_index < kPrachLength - 1 && zero_correlation_zone < 16 &&
                preamble_index < kPrachPreambles);
  const uint32_t step = kPrachShiftStep[zero_correlation_zone];
  const uint32_t shifts = step == 0 ? 1 : kPrachLength / step;
  const uint32_t logical_index =
      (root_sequence_index + preamble_index / shifts) % (kPrachLength - 1);
  return {.root = static_cast<uint8_t>(prach_root(logical_index)),
          .cyclic_shift = static_cast<uint8_t>(preamble_index % shifts * step)};
}

// x_(u,v)(n) and its DFT y_(u,v)(n) as defined there, without a scale factor: |y| = sqrt(139).
[[nodiscard]] std::array<cf32, kPrachLength> prach_sequence(PrachPreamble preamble) noexcept;
[[nodiscard]] std::array<cf32, kPrachLength> prach_spectrum(PrachPreamble preamble) noexcept;

}  // namespace gstack::phy
