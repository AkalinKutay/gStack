#pragma once

// Kernels behind short_block_decode(). Internal to polar/ and its tests.

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "common/types.h"
#include "phy/polar/short_block.h"

namespace gstack::phy::detail {

// 32 LLRs in the order in which the columns M_1 ... M_5 of Table 5.3.3.3-1 count from 0 to 31, M_1
// lowest: the codewords for c_1 ... c_5 are then the Walsh functions.
struct alignas(kCacheLine) ShortBlockInput {
  std::array<int16_t, 32> llr{};  // |llr| <= 1023, so that a sum of all of them fits
};

struct ShortBlockPeak {
  int32_t value;   // sum of the LLRs with the signs of the codeword for c_0 = 0
  uint32_t mask;   // c_6 ... c_10, c_6 lowest
  uint32_t walsh;  // c_1 ... c_5, c_1 lowest
};

// Signs that c_6 ... c_10 put on the 32 LLRs: row m holds -1 where the codeword bit is 1.
using ShortBlockSigns = std::array<std::array<int16_t, 32>, 32>;
extern const ShortBlockSigns kShortBlockSigns;

struct ShortBlockKernels {
  const char* name;
  // The largest |value| over the first n_masks rows of kShortBlockSigns and the first n_walsh Walsh
  // functions; of equal ones the first by mask, then by Walsh function.
  ShortBlockPeak (*find_peak)(const ShortBlockInput& input, uint32_t n_masks,
                              uint32_t n_walsh) noexcept;
};

namespace scalar {
extern const ShortBlockKernels kShortBlock;
}  // namespace scalar
namespace avx2 {
extern const ShortBlockKernels kShortBlock;
}  // namespace avx2

// Every path that this build contains and this process may use, scalar first. For tests and
// benchmarks; short_block_decode() uses the last one.
std::span<const ShortBlockKernels* const> runnable_short_block_kernels() noexcept;

// short_block_decode() on a given path.
ShortBlockResult short_block_decode(const ShortBlockKernels& kernels, std::span<const int8_t> llr,
                                    size_t k) noexcept;

}  // namespace gstack::phy::detail
