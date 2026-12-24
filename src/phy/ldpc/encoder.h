#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "common/rt/rt_path.h"
#include "common/types.h"
#include "phy/ldpc/segmentation.h"

namespace gstack::phy {

inline constexpr size_t kMaxLdpcCodedBits = size_t{66} * 384;  // N of base graph 1

// The N coded bits d of one code block in the order of the circular buffer, the filler bits as 0.
// Bit i is bit 63 - i % 64 of word i / 64. Everything behind the last bit is 0; readers may read
// ahead there.
struct alignas(kCacheLine) LdpcCodedBits {
  std::array<uint64_t, kMaxLdpcCodedBits / 64 + 4> words;
};

// LDPC encoding, TS 38.212 V17.13.0 5.3.2. rows: bit r is row r of the base graph; only the parity
// bits of these rows and of rows 0 to 3 are computed, the others become 0. The rows that rate
// matching needs come from transmitted_rows().
GSTACK_RT void encode(uint8_t base_graph, uint16_t lifting_size, uint64_t rows,
                      const LdpcInfoBits& c, LdpcCodedBits& d) noexcept;

}  // namespace gstack::phy
