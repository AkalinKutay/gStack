#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "common/rt/rt_path.h"
#include "common/types.h"
#include "phy/api/messages.h"
#include "phy/sequences/zadoff_chu.h"

namespace gstack::phy {

// Delay profile of the preamble detector: one period of the preamble, 1 / 30 kHz, in steps of
// 1 / (512 * 30 kHz) = 65.1 ns (phy.md 3.2).
inline constexpr size_t kPrachProfileSize = 512;

// TS 38.211 V17.11.0 Table 6.3.3.2-1, 30 kHz for PRACH and PUSCH.
inline constexpr size_t kPrachBandRbs = 12;

// A short preamble format, TS 38.211 V17.11.0 Table 6.3.3.1-2 and Table 6.3.3.2-3, for 30 kHz.
struct PrachFormat {
  uint8_t repetitions;     // N_u / (1024 kappa)
  uint8_t n_symbols;       // N_dur
  uint16_t cyclic_prefix;  // N_CP / kappa, without the 16 of an occasion that starts the slot
};

// Repetitions 0: not supported.
constexpr PrachFormat prach_format(uint8_t format) noexcept {
  switch (format) {
    case kPrachFormatA2:
      return {.repetitions = 4, .n_symbols = 4, .cyclic_prefix = 288};
    case kPrachFormatB4:
      return {.repetitions = 12, .n_symbols = 12, .cyclic_prefix = 468};
    default:
      return {.repetitions = 0, .n_symbols = 0, .cyclic_prefix = 0};
  }
}

// What the detector takes from a cell configuration. A plain value, built when the cell is
// configured, without allocation; it does not change afterwards.
struct PrachTables {
  static constexpr uint8_t kNoShift = 0xFF;
  static constexpr size_t kMinNoiseStride = 4;  // 128 of the 139 independent values of a profile

  uint8_t format = 0;
  PrachFormat shape{};
  uint8_t n_fdm = 0, n_rx = 0, n_roots = 0, shifts_per_root = 0;
  uint16_t fft_size = 0;
  uint16_t first_bin = 0;  // of the DFT: subcarrier 0 of the preamble in frequency occasion 0

  // The longest delay, in steps of the profile, at which a preamble is still told from the next
  // one: the round trip of the cell edge has to stay below it.
  uint16_t max_delay = 0;
  // Of a peak at this step: the cyclic shift that it belongs to, or kNoShift, and its T_A.
  std::array<uint8_t, kPrachProfileSize> shift{}, timing_advance{};

  uint8_t noise_stride = 0;  // the noise is estimated from every noise_stride-th step
  float threshold = 0;       // of a peak, all antennas added up, over the noise of one antenna
  float noise_median = 0;    // of the profile without a preamble, in the same unit
  // Highest amplitude that a peak leaves this many steps away, as a part of its own.
  std::array<float, kPrachProfileSize> leakage{};

  // By root: the conjugate spectrum. The scale makes a peak |a|^2 for elements of amplitude a in
  // full scale, as in the grid (make_rx_tables()).
  std::array<std::array<cf32, kPrachLength>, kPrachPreambles> reference{};
};

inline constexpr size_t kMaxPrachRx = 8;  // TS 38.104 V17.23.0 8.4.2.2 goes up to 8

// Whether the detector supports ConfigRequest.prach on this carrier; if not, InvalidConfig.
[[nodiscard]] bool is_valid_prach(const ConfigRequest& config) noexcept;

[[nodiscard]] PrachTables make_prach_tables(const ConfigRequest& config) noexcept;

// Whether the PDU fits the configuration and the slot; if not, InvalidPdu.
[[nodiscard]] GSTACK_RT bool is_valid(const PrachTables& tables, const PrachPdu& pdu) noexcept;

}  // namespace gstack::phy
