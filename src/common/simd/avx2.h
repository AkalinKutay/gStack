#pragma once

// AVX2 helpers for *_avx2.cpp and the x86 extension kernels. Complex vectors hold four cf32,
// interleaved re, im. Internal linkage: a copy compiled with extension flags must never replace the
// one of another file.

#include <immintrin.h>

#include <cstdint>

#define GSTACK_SIMD_INLINE [[gnu::always_inline]] static inline

namespace gstack::simd {

GSTACK_SIMD_INLINE __m256 cmul(__m256 a, __m256 b) noexcept {
  const __m256 b_swapped = _mm256_permute_ps(b, 0xB1);
  return _mm256_fmaddsub_ps(_mm256_moveldup_ps(a), b,
                            _mm256_mul_ps(_mm256_movehdup_ps(a), b_swapped));
}

// a times the conjugate of b.
GSTACK_SIMD_INLINE __m256 cmul_conj(__m256 a, __m256 b) noexcept {
  const __m256 a_swapped = _mm256_permute_ps(a, 0xB1);
  return _mm256_fmsubadd_ps(a, _mm256_moveldup_ps(b),
                            _mm256_mul_ps(a_swapped, _mm256_movehdup_ps(b)));
}

GSTACK_SIMD_INLINE float hsum_f32(__m256 v) noexcept {
  const __m128 half = _mm_add_ps(_mm256_castps256_ps128(v), _mm256_extractf128_ps(v, 1));
  const __m128 pair = _mm_add_ps(half, _mm_movehl_ps(half, half));
  return _mm_cvtss_f32(_mm_add_ss(pair, _mm_movehdup_ps(pair)));
}

// Sum of the four complex elements: {re, im} in the low half.
GSTACK_SIMD_INLINE __m128 hsum_cf32(__m256 v) noexcept {
  const __m128 half = _mm_add_ps(_mm256_castps256_ps128(v), _mm256_extractf128_ps(v, 1));
  return _mm_add_ps(half, _mm_movehl_ps(half, half));
}

GSTACK_SIMD_INLINE int32_t hsum_s32(__m256i v) noexcept {
  const __m128i half = _mm_add_epi32(_mm256_castsi256_si128(v), _mm256_extracti128_si256(v, 1));
  const __m128i pair = _mm_add_epi32(half, _mm_unpackhi_epi64(half, half));
  return _mm_cvtsi128_si32(_mm_add_epi32(pair, _mm_shuffle_epi32(pair, 0x55)));
}

// Saturating narrowing in element order (a first); the plain instructions interleave the lanes.
GSTACK_SIMD_INLINE __m256i pack_sat_s32_s16(__m256i a, __m256i b) noexcept {
  return _mm256_permute4x64_epi64(_mm256_packs_epi32(a, b), 0xD8);
}

GSTACK_SIMD_INLINE __m256i pack_sat_s16_s8(__m256i a, __m256i b) noexcept {
  return _mm256_permute4x64_epi64(_mm256_packs_epi16(a, b), 0xD8);
}

}  // namespace gstack::simd
