#pragma once

// Where a PUCCH lies, and what the formats measure. Internal to uplink/ and its tests.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "common/rt/rt_path.h"
#include "phy/api/messages.h"

namespace gstack::phy::detail {

struct PucchLayout {
  uint8_t slot = 0;    // within the frame
  uint8_t n_hops = 1;  // 2: frequency hopping, TS 38.211 V17.11.0 6.3.2.1
  uint8_t n_symbols = 0;
  std::array<uint16_t, 2> first_rb{};   // by hop, in the grid
  std::array<uint16_t, 2> first_crb{};  // by hop

  // The symbols l of a hop, from 0 on: begin(hop) <= l < begin(hop + 1).
  GSTACK_RT size_t begin(size_t hop) const noexcept {
    return hop == 0 ? 0 : hop < n_hops ? n_symbols / 2U : n_symbols;
  }
  GSTACK_RT size_t hop_of(size_t l) const noexcept { return l < begin(1) ? 0 : 1; }
};

// What becomes of a UciEntry.
struct PucchResult {
  DetState state = DetState::NotProcessed;
  CrcStatus crc = CrcStatus::NotPresent;
  float margin_db = 0;
  float sinr_db = 0, rssi_dbfs = 0, timing_offset_ns = 0;
};

// In dB, and finite for whatever was received.
GSTACK_RT inline float to_finite_db(float ratio) noexcept {
  return 10 * std::log10(std::clamp(ratio, 1e-30F, 1e30F));
}
// Signal and noise power of a resource element. Below -30 dB nothing can be measured.
GSTACK_RT inline float to_sinr_db(float signal, float noise) noexcept {
  return 10 * std::log10(std::clamp(signal / std::max(noise, 1e-30F), 1e-3F, 1e6F));
}

}  // namespace gstack::phy::detail
