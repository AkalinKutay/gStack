#include <immintrin.h>

#include <array>
#include <cstring>
#include <limits>

#include "common/simd/avx2.h"
#include "phy/uplink/equalizer_kernels.h"

namespace gstack::phy::detail::avx2 {
namespace {

constexpr size_t kBlock = 8;  // resource elements

const float* floats(const cf32* x) noexcept { return reinterpret_cast<const float*>(x); }

// The input as local values: the compiler cannot tell the outputs from the members of an
// EqualizerInput in memory and would read these again in every block.
template <size_t kAntennas, size_t kWeights>
struct Setup {
  explicit Setup(const EqualizerInput& in) noexcept
      : rotation_re(_mm256_set1_ps(in.rotation.real())),
        rotation_im(_mm256_set1_ps(in.rotation.imag())),
        noise_var(_mm256_set1_ps(in.noise_var)) {
    for (size_t a = 0; a < kAntennas; ++a) {
      received[a] = floats(in.received[a]);
      for (size_t w = 0; w < kWeights; ++w) {
        channel[a][w] = floats(in.channel[a][w]);
      }
    }
    for (size_t w = 0; w < kWeights; ++w) {
      weight[w] = _mm256_set1_ps(in.weight[w]);
    }
  }
  const float* received[kAntennas] = {};
  const float* channel[kAntennas][kWeights] = {};
  __m256 weight[kWeights] = {};
  __m256 rotation_re, rotation_im, noise_var;
};

template <size_t kAntennas, size_t kWeights>
[[gnu::always_inline]] inline void equalize_block(const Setup<kAntennas, kWeights>& in, size_t k,
                                                  cf32* symbols, float* noise_var) noexcept {
  __m256 sum[2];
  __m256 squares[2];
  for (size_t half = 0; half < 2; ++half) {
    const size_t at = 2 * k + 8 * half;
    for (size_t a = 0; a < kAntennas; ++a) {
      __m256 h = _mm256_mul_ps(_mm256_loadu_ps(in.channel[a][0] + at), in.weight[0]);
      for (size_t w = 1; w < kWeights; ++w) {
        h = _mm256_fmadd_ps(_mm256_loadu_ps(in.channel[a][w] + at), in.weight[w], h);
      }
      const __m256 product = simd::cmul_conj(_mm256_loadu_ps(in.received[a] + at), h);
      sum[half] = a == 0 ? product : _mm256_add_ps(sum[half], product);
      squares[half] = a == 0 ? _mm256_mul_ps(h, h) : _mm256_fmadd_ps(h, h, squares[half]);
    }
  }
  // re^2 + im^2 of the elements 0 1 4 5 | 2 3 6 7
  const __m256 power = _mm256_hadd_ps(squares[0], squares[1]);
  const __m256 least = _mm256_set1_ps(kMinChannelPower);
  const __m256 usable = _mm256_cmp_ps(power, least, _CMP_GE_OQ);
  const __m256 inverse =
      _mm256_and_ps(usable, _mm256_div_ps(_mm256_set1_ps(1), _mm256_max_ps(power, least)));
  const __m256 scale[2] = {_mm256_unpacklo_ps(inverse, inverse),
                           _mm256_unpackhi_ps(inverse, inverse)};
  for (size_t half = 0; half < 2; ++half) {
    const __m256 rotated =
        _mm256_fmaddsub_ps(sum[half], in.rotation_re,
                           _mm256_mul_ps(_mm256_permute_ps(sum[half], 0xB1), in.rotation_im));
    _mm256_storeu_ps(reinterpret_cast<float*>(symbols + 4 * half),
                     _mm256_mul_ps(rotated, scale[half]));
  }
  const __m256 noise = _mm256_or_ps(
      _mm256_mul_ps(inverse, in.noise_var),
      _mm256_andnot_ps(usable, _mm256_set1_ps(std::numeric_limits<float>::infinity())));
  _mm256_storeu_ps(noise_var,
                   _mm256_castpd_ps(_mm256_permute4x64_pd(_mm256_castps_pd(noise), 0xD8)));
}

template <size_t kAntennas, size_t kWeights>
void equalize_all(const EqualizerInput& in, cf32* symbols, float* noise_var, size_t n) noexcept {
  if (n >= kBlock) {
    const Setup<kAntennas, kWeights> setup(in);
    for (size_t k = 0; k + kBlock <= n; k += kBlock) {
      equalize_block(setup, k, symbols + k, noise_var + k);
    }
    // The last block overlaps the one before and writes the same values again.
    if (const size_t k = n - kBlock; n % kBlock != 0) {
      equalize_block(setup, k, symbols + k, noise_var + k);
    }
    return;
  }
  alignas(32) cf32 received[kAntennas][kBlock] = {};
  alignas(32) cf32 channel[kAntennas][kWeights][kBlock] = {};
  alignas(32) cf32 symbols_left[kBlock];
  alignas(32) float noise_var_left[kBlock];
  EqualizerInput left = in;
  for (size_t a = 0; a < kAntennas; ++a) {
    std::memcpy(received[a], in.received[a], n * sizeof(cf32));
    left.received[a] = received[a];
    for (size_t w = 0; w < kWeights; ++w) {
      std::memcpy(channel[a][w], in.channel[a][w], n * sizeof(cf32));
      left.channel[a][w] = channel[a][w];
    }
  }
  equalize_block(Setup<kAntennas, kWeights>(left), 0, symbols_left, noise_var_left);
  std::memcpy(symbols, symbols_left, n * sizeof(cf32));
  std::memcpy(noise_var, noise_var_left, n * sizeof(float));
}

using Variant = void (*)(const EqualizerInput&, cf32*, float*, size_t) noexcept;
constexpr std::array<std::array<Variant, kMaxTimeWeights>, kMaxRxAntennas> kVariants = {{
    {equalize_all<1, 1>, equalize_all<1, 2>, equalize_all<1, 3>, equalize_all<1, 4>},
    {equalize_all<2, 1>, equalize_all<2, 2>, equalize_all<2, 3>, equalize_all<2, 4>},
}};

void equalize(const EqualizerInput& in, cf32* symbols, float* noise_var, size_t n) noexcept {
  kVariants[in.n_antennas - 1][in.n_weights - 1](in, symbols, noise_var, n);
}

}  // namespace

constexpr EqualizerKernels kEqualizer{"avx2", equalize};

}  // namespace gstack::phy::detail::avx2
