#include <cmath>

#include "phy/modulation/demapper_kernels.h"

namespace gstack::phy::detail::scalar {
namespace {

// magnitude: not negative up to rounding errors; the result has the sign of t. No branches: the
// signs are random.
int8_t quantize(float magnitude, float t) noexcept {
  const bool in_range = magnitude >= -0.5F && magnitude < 127.0F;
  const auto rounded = static_cast<int>(std::lrint(in_range ? magnitude : 127.0F));
  const int sign = static_cast<int>(t > 0) - static_cast<int>(t < 0);
  return static_cast<int8_t>(rounded * sign);
}

void demap(uint8_t qam_order, const cf32* symbols, const float* noise_var, size_t n,
           float llr_scale, int8_t* llr) noexcept {
  const size_t axis_bits = qam_order / 2U;
  const auto unit = static_cast<float>(level_unit(qam_order));
  const float unit2 = 2 * unit;
  const float unit4 = 4 * unit;
  const float outer_edge = static_cast<float>(1U << (axis_bits - 1)) * unit;
  for (size_t i = 0; i < n; ++i, llr += qam_order) {
    const float weight = llr_scale / (noise_var[i] > kMinNoiseVar ? noise_var[i] : kMinNoiseVar);
    const float axes[2] = {symbols[i].real(), symbols[i].imag()};
    for (size_t axis = 0; axis < 2; ++axis) {
      float t[4];
      float distance[4];
      t[0] = axes[axis];
      distance[0] = std::fabs(t[0]);
      float edge = outer_edge;
      for (size_t k = 1; k < axis_bits; ++k) {
        t[k] = edge - distance[k - 1];
        distance[k] = std::fabs(t[k]);
        edge /= 2;
      }
      const size_t last = axis_bits - 1;
      const float nearest = distance[last] * (unit2 - distance[last]);
      for (size_t k = 0; k < last; ++k) {
        const float difference = std::fma(distance[k], distance[k] + unit2, nearest);
        llr[2 * k + axis] = quantize(difference * weight, t[k]);
      }
      llr[2 * last + axis] = quantize(distance[last] * unit4 * weight, t[last]);
    }
  }
}

void descramble(const uint8_t* sequence, int8_t* llr, size_t n) noexcept {
  for (size_t i = 0; i < n; ++i) {
    const int bit = sequence[i / 8] >> (7 - i % 8) & 1;
    llr[i] = static_cast<int8_t>(bit != 0 ? -llr[i] : llr[i]);
  }
}

}  // namespace

constexpr DemapperKernels kDemapper{"scalar", demap, descramble};

}  // namespace gstack::phy::detail::scalar
