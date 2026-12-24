#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

#include "common/rt/rt_path.h"
#include "common/types.h"

namespace gstack::phy {

// Modulation mapper of TS 38.211 V17.11.0 5.1.3 to 5.1.6 for Q_m = qam_order = 2, 4, 6 or 8:
// symbols[i] = amplitude * d(first + i), d(n) from the bits Q_m n, ..., Q_m n + Q_m - 1 of the
// packed sequence (first bit most significant). first lets a channel write every run of free
// resource elements straight to the grid. Reads no byte that holds none of these bits.
GSTACK_RT void map(uint8_t qam_order, const uint8_t* bits, size_t first, float amplitude,
                   std::span<cf32> symbols) noexcept;

}  // namespace gstack::phy
