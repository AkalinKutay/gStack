#pragma once

#include <cstdint>
#include <limits>

#include "common/rt/rt_path.h"
#include "phy/polar/encoder.h"

namespace gstack::phy {

// LLR of a shortened bit, which is known to be 0. No sum of received LLRs reaches it: at most
// 8192 / 32 of them, 127 each, add up.
inline constexpr int16_t kPolarKnownZero = std::numeric_limits<int16_t>::max();

// Sub-block interleaving, bit selection and coded bit interleaving of TS 38.212 V17.13.0 5.4.1.
// f: E bits, first bit most significant; the unused bits of the last byte become 0.
GSTACK_RT void polar_rate_match(const PolarCode& code, const PolarBits& d, uint8_t* f) noexcept;

// The inverse for LLRs (positive: bit 0): each of the N entries of d gets the sum of the LLRs of
// all f_k that carry this bit, 0 for a punctured bit, kPolarKnownZero for a shortened one.
GSTACK_RT void polar_rate_dematch(const PolarCode& code, const int8_t* f, int16_t* d) noexcept;

}  // namespace gstack::phy
