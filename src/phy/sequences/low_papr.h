#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

#include "common/rt/rt_path.h"
#include "common/types.h"

// Low-PAPR sequences of type 1, TS 38.211 V17.11.0 5.2.2.
namespace gstack::phy {

inline constexpr size_t kLowPaprGroups = 30;

// Base sequence of group u < 30 and length M_ZC = out.size(): 6, 12, 18, 24, 30 or 36 and more.
// v = 1 exists from length 72 on. For the set-up: lengths from 30 on compute sines and cosines.
void low_papr_base(uint32_t u, uint32_t v, std::span<cf32> out) noexcept;

// The base sequence of one resource block, v = 0, with the cyclic shift alpha = 2 pi shift / 12,
// shift < 12: PUCCH formats 0 and 1.
GSTACK_RT void low_papr_rb(uint32_t u, uint32_t shift, std::span<cf32, 12> out) noexcept;

}  // namespace gstack::phy
