#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

#include "common/rt/rt_path.h"
#include "common/types.h"

// Gold sequence c(n) of TS 38.211 V17.11.0 5.2.1. c_init is below 2^31. start is any position: the
// way there takes one step for each of its bytes that is not 0.
namespace gstack::phy {

// c(start + i) in bit i, i = 0, ..., 63.
[[nodiscard]] GSTACK_RT uint64_t gold_word(uint32_t c_init, uint32_t start) noexcept;

// c(start), ..., c(start + n_bits - 1), first bit in the most significant position of the first
// byte. The unused bits of the last byte become 0.
GSTACK_RT void gold_bits(uint32_t c_init, uint32_t start, size_t n_bits, uint8_t* out) noexcept;

// Adds c(start), ... to a packed sequence, first bit most significant: scrambling and, for hard
// bits, descrambling. The unused bits of the last byte keep their values.
GSTACK_RT void gold_scramble(uint32_t c_init, uint32_t start, size_t n_bits,
                             uint8_t* bits) noexcept;

// amplitude * r(first + m), m = 0, ..., out.size() - 1, with
// r(m) = ((1 - 2c(2m)) + j(1 - 2c(2m + 1))) / sqrt(2): the DM-RS and the CSI-RS.
GSTACK_RT void gold_qpsk(uint32_t c_init, uint32_t first, float amplitude,
                         std::span<cf32> out) noexcept;

}  // namespace gstack::phy
