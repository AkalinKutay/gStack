#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

#include "common/rt/rt_path.h"
#include "common/types.h"
#include "phy/common/llr.h"

namespace gstack::phy {

// Max-log LLRs of the bits of equalized symbols, for Q_m = qam_order = 2, 4, 6 or 8:
//   llr[Q_m i + k] = round(llr_scale * (min_1 - min_0) / noise_var[i]), clipped to [-127, 127],
// min_b: smallest |symbols[i] - s|^2 over the points s of the unit-power constellation of TS 38.211
// V17.11.0 5.1.3 to 5.1.6 whose bit k is b. Positive means 0. -128 never occurs, so that every
// value has a negative. symbols: unbiased and finite. noise_var: E|error|^2 of the symbol, real and
// imaginary part together; not NaN. 0 gives certain bits, infinity erases the symbol (all LLRs 0).
// llr_scale: kLlrScale in the receiver.
GSTACK_RT void demap(uint8_t qam_order, std::span<const cf32> symbols,
                     std::span<const float> noise_var, float llr_scale,
                     std::span<int8_t> llr) noexcept;

// Negates llr[i] where bit i of the packed sequence (first bit most significant) is 1: descrambling
// of TS 38.211 V17.11.0 6.3.1.1 and 6.3.2.5.1. It knows no placeholders of UCI on PUSCH: the caller
// sets the sign of y, with the sequence bit before it, and clears x.
GSTACK_RT void descramble(const uint8_t* sequence, std::span<int8_t> llr) noexcept;

}  // namespace gstack::phy
