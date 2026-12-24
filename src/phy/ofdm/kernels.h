#pragma once

// Kernels behind OfdmModulator and OfdmDemodulator. Internal to ofdm/ and its tests.

#include <cstddef>
#include <cstdint>
#include <span>

#include "common/types.h"

namespace gstack::phy::detail {

// No pointer needs an alignment beyond that of its type.
struct OfdmKernels {
  const char* name;
  // out[i] = in[i] * factor
  void (*scale)(const cf32* in, cf32 factor, cf32* out, size_t n) noexcept;
  void (*to_float)(const cs16* in, cf32* out, size_t n) noexcept;
  // Rounds to the nearest integer, to the even one of two, and limits to the range of int16_t.
  // Returns the number of samples of which a part was outside that range before the rounding. The
  // same result on every path.
  uint32_t (*to_int16)(const cf32* in, cs16* out, size_t n) noexcept;
};

namespace scalar {
extern const OfdmKernels kOfdm;
}  // namespace scalar
namespace avx2 {
extern const OfdmKernels kOfdm;
}  // namespace avx2
namespace neon {
extern const OfdmKernels kOfdm;
}  // namespace neon

// Every path that this build contains and this process may use, scalar first. For tests and
// benchmarks.
std::span<const OfdmKernels* const> runnable_ofdm_kernels() noexcept;

// The last one of them.
const OfdmKernels& ofdm_kernels() noexcept;

}  // namespace gstack::phy::detail
