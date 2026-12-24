#pragma once

#include <cstdint>
#include <optional>

#include "ran/api/ue_config.h"

namespace gstack::ran::ngap {

// The 5G QoS characteristics of a standardized 5QI; bit rates and notification control are not set.
std::optional<FlowQos> standardized_qos(uint8_t five_qi) noexcept;

// CN packet delay budget of the 5QIs whose value the network configures (TS 23.501 V17.15.0
// 5.7.3.4 NOTE 2). As in ran-protocols.md 2.4.1; 1 ms as for most delay-critical flows in the
// table.
inline constexpr uint16_t kCnPdbMs = 20, kDelayCriticalCnPdbMs = 1;

inline constexpr uint16_t kDefaultAveragingWindowMs = 2000;  // TS 38.413 V17.15.0 9.3.1.82

}  // namespace gstack::ran::ngap
