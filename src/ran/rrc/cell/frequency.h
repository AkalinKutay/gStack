#pragma once

#include <cstdint>
#include <optional>

#include "common/result.h"

// Frequency layout of a TDD cell of 30 kHz above 3 GHz (phy.md 1.3). Frequencies are NR-ARFCNs, in
// steps of 15 kHz. L1 checks the same relations with code of its own.
namespace gstack::ran::rrc {

inline constexpr uint16_t kCoreset0Rbs = 48;
inline constexpr uint8_t kFirstCoreset0Index = 10, kLastCoreset0Index = 12;

struct FrequencyPlan {
  uint32_t carrier_center_arfcn, point_a_arfcn, ssb_arfcn;
  uint16_t offset_to_carrier, carrier_n_rb;  // RBs of 30 kHz
  uint16_t gscn;
  uint16_t offset_to_point_a;  // offsetToPointA: RBs of 15 kHz
  uint8_t k_ssb;               // subcarriers of 15 kHz
  uint8_t coreset0_index;      // controlResourceSetZero
  uint16_t coreset0_start_rb;  // PRB of the carrier
};

// In the operating band n78, with a channel of 20 or 40 MHz. nullopt for gscn: the raster point
// next to the carrier centre that some CORESET 0 allows, the lower one of two. nullopt for
// coreset0_index: the largest that fits. Errc::invalid_argument: no cell can be there; the text
// names the key of the file and the rule of phy.md 1.3 that is broken.
Result<FrequencyPlan> plan_frequencies(uint32_t carrier_center_arfcn, uint16_t bandwidth_mhz,
                                       std::optional<uint16_t> gscn,
                                       std::optional<uint8_t> coreset0_index);

}  // namespace gstack::ran::rrc
