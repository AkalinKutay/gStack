#include <immintrin.h>

#include <bit>
#include <limits>

#include "common/simd/avx2.h"
#include "phy/ofdm/kernels.h"

namespace gstack::phy::detail::avx2 {
namespace {

__m256 load(const cf32* from) noexcept {
  return _mm256_loadu_ps(reinterpret_cast<const float*>(from));
}

void store(cf32* to, __m256 value) noexcept {
  _mm256_storeu_ps(reinterpret_cast<float*>(to), value);
}

void scale(const cf32* in, cf32 factor, cf32* out, size_t n) noexcept {
  const __m256 factors = _mm256_setr_ps(factor.real(), factor.imag(), factor.real(), factor.imag(),
                                        factor.real(), factor.imag(), factor.real(), factor.imag());
  size_t i = 0;
  for (; i + 4 <= n; i += 4) {
    store(out + i, simd::cmul(factors, load(in + i)));
  }
  for (; i < n; ++i) {
    out[i] = cmul(in[i], factor);
  }
}

void to_float(const cs16* in, cf32* out, size_t n) noexcept {
  size_t i = 0;
  for (; i + 4 <= n; i += 4) {
    const __m128i samples = _mm_loadu_si128(reinterpret_cast<const __m128i*>(in + i));
    store(out + i, _mm256_cvtepi32_ps(_mm256_cvtepi16_epi32(samples)));
  }
  if (i < n) {
    scalar::kOfdm.to_float(in + i, out + i, n - i);
  }
}

__m256 limit(__m256 value) noexcept {
  const __m256 below = _mm256_min_ps(value, _mm256_set1_ps(std::numeric_limits<int16_t>::max()));
  return _mm256_max_ps(below, _mm256_set1_ps(std::numeric_limits<int16_t>::min()));
}

// Two bits per sample, one for each part that the limits have changed.
uint32_t changed(__m256 value, __m256 limited) noexcept {
  return static_cast<uint32_t>(_mm256_movemask_ps(_mm256_cmp_ps(value, limited, _CMP_NEQ_UQ)));
}

uint32_t to_int16(const cf32* in, cs16* out, size_t n) noexcept {
  uint32_t clipped = 0;
  size_t i = 0;
  for (; i + 8 <= n; i += 8) {
    const __m256 a = load(in + i);
    const __m256 b = load(in + i + 4);
    const __m256 a_limited = limit(a);
    const __m256 b_limited = limit(b);
    const uint32_t parts = changed(a, a_limited) | changed(b, b_limited) << 8;
    clipped += static_cast<uint32_t>(std::popcount((parts | parts >> 1) & 0x5555U));
    _mm256_storeu_si256(
        reinterpret_cast<__m256i*>(out + i),
        simd::pack_sat_s32_s16(_mm256_cvtps_epi32(a_limited), _mm256_cvtps_epi32(b_limited)));
  }
  if (i < n) {
    clipped += scalar::kOfdm.to_int16(in + i, out + i, n - i);
  }
  return clipped;
}

}  // namespace

const OfdmKernels kOfdm{"avx2", scale, to_float, to_int16};

}  // namespace gstack::phy::detail::avx2
