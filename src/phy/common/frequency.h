#pragma once

#include <cstdint>
#include <optional>

// Frequency layout of the cell (phy.md 1.3), for the check of ConfigRequest that every back end
// makes. L2 derives the same values on its own; the two implementations check each other, so this
// header is not part of phy/api.
//
// NR-ARFCN count in steps of 15 kHz above 3 GHz; RBs have 12 subcarriers of 30 kHz, which is 24
// steps.
namespace gstack::phy {

// TS 38.104 V17.23.0 Table 5.4.2.1-1, 3000 to 24250 MHz.
constexpr int64_t arfcn_to_hz(uint32_t arfcn) noexcept {
  return 3'000'000'000 + 15'000 * (int64_t{arfcn} - 600'000);
}

// Sync raster, TS 38.104 V17.23.0 Table 5.4.3.1-1, from 3000 MHz on: 1.44 MHz, 96 ARFCN steps.
constexpr uint32_t gscn_to_arfcn(uint32_t gscn) noexcept { return 600'000 + 96 * (gscn - 7'499); }

// Empty if the SSB is not on the raster of n78, TS 38.104 V17.23.0 Table 5.4.3.3-1 (case C).
constexpr std::optional<uint32_t> arfcn_to_gscn(uint32_t arfcn) noexcept {
  if (arfcn < gscn_to_arfcn(7'711) || arfcn > gscn_to_arfcn(8'051) || arfcn % 96 != 0) {
    return std::nullopt;
  }
  return 7'499 + (arfcn - 600'000) / 96;
}

struct CarrierLayout {
  uint32_t center_arfcn;       // subcarrier 6 * n_rb of the grid, TS 38.104 V17.23.0 5.4.2.2
  uint16_t offset_to_carrier;  // from Point A to the first RB
  uint16_t n_rb;
};

constexpr uint32_t point_a_arfcn(const CarrierLayout& carrier) noexcept {
  return carrier.center_arfcn - 2 * (12U * carrier.offset_to_carrier + 6U * carrier.n_rb);
}

struct SsbPlacement {
  uint32_t offset;             // from Point A to subcarrier 0 of the SSB, ARFCN steps
  uint16_t first_rb;           // CRB that holds subcarrier 0 of the SSB
  uint16_t offset_to_point_a;  // offsetToPointA: RBs of 15 kHz, always even
  uint8_t k_ssb;               // subcarriers of 15 kHz, 0-23
};

// Empty if the 240 subcarriers of the SSB are not all inside the carrier or not on its 30 kHz grid.
constexpr std::optional<SsbPlacement> place_ssb(const CarrierLayout& carrier,
                                                uint32_t ssb_arfcn) noexcept {
  const int64_t offset = int64_t{ssb_arfcn} - 240 - point_a_arfcn(carrier);
  const int64_t begin = 24 * int64_t{carrier.offset_to_carrier};
  if (offset < begin || offset + 480 > begin + 24 * int64_t{carrier.n_rb} || offset % 2 != 0) {
    return std::nullopt;
  }
  const int64_t rb = offset / 24;
  return SsbPlacement{.offset = static_cast<uint32_t>(offset),
                      .first_rb = static_cast<uint16_t>(rb),
                      .offset_to_point_a = static_cast<uint16_t>(2 * rb),
                      .k_ssb = static_cast<uint8_t>(offset - 24 * rb)};
}

inline constexpr uint16_t kCoreset0Rb = 48;

// First PRB of CORESET 0 in the carrier. index: controlResourceSetZero, TS 38.213 V17.14.0
// Table 13-4. Empty for a CORESET 0 that leaves the carrier, and for an index other than the ones
// with 48 RBs and one symbol, which are all the cell uses (phy.md 2.2).
constexpr std::optional<uint16_t> coreset0_first_prb(const CarrierLayout& carrier,
                                                     const SsbPlacement& ssb,
                                                     uint8_t index) noexcept {
  if (index < 10 || index > 12) {
    return std::nullopt;
  }
  const int32_t offset = 12 + 2 * (index - 10);
  const int32_t first = ssb.first_rb - carrier.offset_to_carrier - offset;
  if (first < 0 || first + kCoreset0Rb > carrier.n_rb) {
    return std::nullopt;
  }
  return static_cast<uint16_t>(first);
}

}  // namespace gstack::phy
