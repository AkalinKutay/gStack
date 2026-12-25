#include <immintrin.h>

#include <algorithm>

#include "common/simd/avx2.h"
#include "phy/uplink/prach_kernels.h"

namespace gstack::phy::detail::avx2 {
namespace {

__m256 load(const cf32* from) noexcept {
  return _mm256_loadu_ps(reinterpret_cast<const float*>(from));
}

void store(cf32* to, __m256 value) noexcept {
  _mm256_storeu_ps(reinterpret_cast<float*>(to), value);
}

void add_samples(const cs16* in, cf32* sum, size_t n) noexcept {
  size_t i = 0;
  for (; i + 4 <= n; i += 4) {
    const __m128i samples = _mm_loadu_si128(reinterpret_cast<const __m128i*>(in + i));
    const __m256 values = _mm256_cvtepi32_ps(_mm256_cvtepi16_epi32(samples));
    store(sum + i, _mm256_add_ps(load(sum + i), values));
  }
  if (i < n) {
    scalar::kPrach.add_samples(in + i, sum + i, n - i);
  }
}

void multiply(const cf32* a, const cf32* b, cf32* out, size_t n) noexcept {
  size_t i = 0;
  for (; i + 4 <= n; i += 4) {
    store(out + i, simd::cmul(load(a + i), load(b + i)));
  }
  for (; i < n; ++i) {
    out[i] = cmul(a[i], b[i]);
  }
}

float add_power(const cf32* in, float* sum, size_t n) noexcept {
  __m256 largest = _mm256_setzero_ps();
  size_t i = 0;
  for (; i + 8 <= n; i += 8) {
    const __m256 a = load(in + i);
    const __m256 b = load(in + i + 4);
    // hadd works in lanes: a0 a1 b0 b1 | a2 a3 b2 b3.
    const __m256 powers = _mm256_hadd_ps(_mm256_mul_ps(a, a), _mm256_mul_ps(b, b));
    const __m256 ordered = _mm256_castpd_ps(_mm256_permute4x64_pd(_mm256_castps_pd(powers), 0xD8));
    const __m256 total = _mm256_add_ps(_mm256_loadu_ps(sum + i), ordered);
    _mm256_storeu_ps(sum + i, total);
    largest = _mm256_max_ps(largest, total);
  }
  alignas(32) float lanes[8];
  _mm256_store_ps(lanes, largest);
  float result = *std::max_element(lanes, lanes + 8);
  if (i < n) {
    result = std::max(result, scalar::kPrach.add_power(in + i, sum + i, n - i));
  }
  return result;
}

}  // namespace

const PrachKernels kPrach{"avx2", add_samples, multiply, add_power};

}  // namespace gstack::phy::detail::avx2
