#include <limits>

#include "phy/uplink/equalizer_kernels.h"

namespace gstack::phy::detail::scalar {
namespace {

void equalize(const EqualizerInput& in, cf32* symbols, float* noise_var, size_t n) noexcept {
  for (size_t k = 0; k < n; ++k) {
    cf32 sum{};
    float power = 0;
    for (size_t a = 0; a < in.n_antennas; ++a) {
      cf32 h{};
      for (size_t w = 0; w < in.n_weights; ++w) {
        h += in.weight[w] * in.channel[a][w][k];
      }
      sum += cmul_conj(in.received[a][k], h);
      power += h.real() * h.real() + h.imag() * h.imag();
    }
    if (!(power >= kMinChannelPower)) {
      symbols[k] = {};
      noise_var[k] = std::numeric_limits<float>::infinity();
      continue;
    }
    const float inverse = 1 / power;
    symbols[k] = cmul(sum, in.rotation) * inverse;
    noise_var[k] = in.noise_var * inverse;
  }
}

}  // namespace

constexpr EqualizerKernels kEqualizer{"scalar", equalize};

}  // namespace gstack::phy::detail::scalar
