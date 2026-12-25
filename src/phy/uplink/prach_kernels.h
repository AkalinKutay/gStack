#pragma once

// Kernels behind PrachDetector. Internal to uplink/ and its tests.

#include <cstddef>
#include <span>

#include "common/types.h"

namespace gstack::phy::detail {

// No pointer needs an alignment beyond that of its type.
struct PrachKernels {
  const char* name;
  // sum[i] += in[i]. Exact, so the same on every path, while the sums are integers below 2^24: up
  // to 512 calls from 0 on.
  void (*add_samples)(const cs16* in, cf32* sum, size_t n) noexcept;
  // out[i] = a[i] * b[i]
  void (*multiply)(const cf32* a, const cf32* b, cf32* out, size_t n) noexcept;
  // sum[i] += |in[i]|^2; returns the largest of the new values, 0 for n = 0.
  float (*add_power)(const cf32* in, float* sum, size_t n) noexcept;
};

namespace scalar {
extern const PrachKernels kPrach;
}  // namespace scalar
namespace avx2 {
extern const PrachKernels kPrach;
}  // namespace avx2

// Every path that this build contains and this process may use, scalar first. For tests and
// benchmarks.
std::span<const PrachKernels* const> runnable_prach_kernels() noexcept;

// The last one of them.
const PrachKernels& prach_kernels() noexcept;

}  // namespace gstack::phy::detail
