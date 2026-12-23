#pragma once

#include <cstddef>
#include <cstdint>

#include "common/rt/rt_path.h"
#include "phy/crc/polynomial.h"

namespace gstack::phy {

// Parity bits of TS 38.212 V17.13.0 5.1 for the first n_bits bits of a packed sequence (first bit
// most significant, any alignment). p_0 is the most significant of the crc_length(type) low bits of
// the result. For a sequence that ends in its own parity bits the result is 0.
[[nodiscard]] GSTACK_RT uint32_t crc(CrcType type, const uint8_t* bits, size_t n_bits) noexcept;

}  // namespace gstack::phy
