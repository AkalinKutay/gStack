#include <cmath>
#include <limits>

#include "phy/ofdm/kernels.h"

namespace gstack::phy::detail::scalar {
namespace {

void scale(const cf32* in, cf32 factor, cf32* out, size_t n) noexcept {
  for (size_t i = 0; i < n; ++i) {
    out[i] = cmul(in[i], factor);
  }
}

void to_float(const cs16* in, cf32* out, size_t n) noexcept {
  for (size_t i = 0; i < n; ++i) {
    out[i] = {static_cast<float>(in[i].i), static_cast<float>(in[i].q)};
  }
}

// The comparisons are those of minps and maxps: NaN becomes the upper limit.
float limit(float value) noexcept {
  constexpr float kLowest = std::numeric_limits<int16_t>::min();
  constexpr float kHighest = std::numeric_limits<int16_t>::max();
  const float below = value < kHighest ? value : kHighest;
  return below > kLowest ? below : kLowest;
}

uint32_t to_int16(const cf32* in, cs16* out, size_t n) noexcept {
  uint32_t clipped = 0;
  for (size_t i = 0; i < n; ++i) {
    const float re = limit(in[i].real());
    const float im = limit(in[i].imag());
    out[i] = {static_cast<int16_t>(std::lrint(re)), static_cast<int16_t>(std::lrint(im))};
    clipped += re == in[i].real() && im == in[i].imag() ? 0U : 1U;
  }
  return clipped;
}

}  // namespace

const OfdmKernels kOfdm{"scalar", scale, to_float, to_int16};

}  // namespace gstack::phy::detail::scalar
