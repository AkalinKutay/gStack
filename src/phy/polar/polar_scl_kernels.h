#pragma once

// Kernels behind PolarSclDecoder. Internal to polar/ and its tests.

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "common/types.h"
#include "phy/crc/polynomial.h"
#include "phy/polar/encoder.h"

namespace gstack::phy::detail {

inline constexpr size_t kPolarListSize = 8;

// A level m holds the LLRs of the subcode of 2^m bits that is being decoded. As long as all paths
// are equal, one value per bit is kept (narrow_*), then a row of eight, one per path.
struct alignas(kCacheLine) PolarSclState {
  std::array<int8_t, kMaxPolarN + 32> channel;  // input: LLRs of d in [-127, 127]
  std::array<int8_t, 1184> narrow_llr;
  std::array<int8_t, kMaxPolarN * kPolarListSize> llr;
  std::array<int8_t, kMaxPolarN * kPolarListSize> bits;  // a row of 0 or -1 per bit of d
  // Where the current paths find their values in what an earlier set of paths wrote: the LLRs of
  // level m, and the bits of the left half while level m decodes the right one.
  struct Lanes {
    alignas(16) std::array<uint8_t, kPolarListSize> llr;
    std::array<uint8_t, kPolarListSize> left;
  };
  std::array<Lanes, 10> lanes;

  // Output: penalty of every path, and its bits, row r of path p in bit r % 4 * 8 + p of word r
  // / 4.
  std::array<int16_t, kPolarListSize> metric;
  std::array<uint32_t, kMaxPolarN / 4> packed;
};

struct PolarSclKernels {
  const char* name;
  // Decodes state.channel.
  void (*run)(PolarSclState& state, const PolarCode& code) noexcept;
  // The K bits c' of 5.3.1.2 that path decided on, first bit most significant.
  void (*path_bits)(const PolarSclState& state, const PolarCode& code, size_t path,
                    uint8_t* c) noexcept;
};

namespace scalar {
extern const PolarSclKernels kPolarScl;
}  // namespace scalar
namespace avx2 {
extern const PolarSclKernels kPolarScl;
}  // namespace avx2

// Every path that this build contains and this process may use, scalar first. For tests and
// benchmarks; PolarSclDecoder uses the last one.
std::span<const PolarSclKernels* const> runnable_polar_scl_kernels() noexcept;

// PolarSclDecoder::decode() on a given path.
bool polar_scl_decode(const PolarSclKernels& kernels, PolarSclState& state, const PolarCode& code,
                      const int8_t* llr, CrcType type, uint32_t remainder, uint8_t* c) noexcept;

}  // namespace gstack::phy::detail
