#include <algorithm>

#include "phy/uplink/prach_kernels.h"

namespace gstack::phy::detail::scalar {
namespace {

void add_samples(const cs16* in, cf32* sum, size_t n) noexcept {
  for (size_t i = 0; i < n; ++i) {
    sum[i] += cf32{static_cast<float>(in[i].i), static_cast<float>(in[i].q)};
  }
}

void multiply(const cf32* a, const cf32* b, cf32* out, size_t n) noexcept {
  for (size_t i = 0; i < n; ++i) {
    out[i] = cmul(a[i], b[i]);
  }
}

float add_power(const cf32* in, float* sum, size_t n) noexcept {
  float largest = 0;
  for (size_t i = 0; i < n; ++i) {
    sum[i] += in[i].real() * in[i].real() + in[i].imag() * in[i].imag();
    largest = std::max(largest, sum[i]);
  }
  return largest;
}

}  // namespace

const PrachKernels kPrach{"scalar", add_samples, multiply, add_power};

}  // namespace gstack::phy::detail::scalar
