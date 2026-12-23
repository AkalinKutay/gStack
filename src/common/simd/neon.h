#pragma once

// NEON helpers for *_neon.cpp and *_armce.cpp. Complex vectors hold four cf32 split into re and im,
// as vld2q_f32 loads them. Internal linkage: a copy compiled with extension flags must never
// replace the one of another file.

#include <arm_neon.h>

#include <cstdint>

#define GSTACK_SIMD_INLINE [[gnu::always_inline]] static inline

namespace gstack::simd {

GSTACK_SIMD_INLINE float32x4x2_t cmul(float32x4x2_t a, float32x4x2_t b) noexcept {
  float32x4x2_t r;
  r.val[0] = vfmsq_f32(vmulq_f32(a.val[0], b.val[0]), a.val[1], b.val[1]);
  r.val[1] = vfmaq_f32(vmulq_f32(a.val[0], b.val[1]), a.val[1], b.val[0]);
  return r;
}

// a times the conjugate of b.
GSTACK_SIMD_INLINE float32x4x2_t cmul_conj(float32x4x2_t a, float32x4x2_t b) noexcept {
  float32x4x2_t r;
  r.val[0] = vfmaq_f32(vmulq_f32(a.val[0], b.val[0]), a.val[1], b.val[1]);
  r.val[1] = vfmsq_f32(vmulq_f32(a.val[1], b.val[0]), a.val[0], b.val[1]);
  return r;
}

GSTACK_SIMD_INLINE float hsum_f32(float32x4_t v) noexcept { return vaddvq_f32(v); }

// Sum of the four complex elements: {re, im}.
GSTACK_SIMD_INLINE float32x2_t hsum_cf32(float32x4x2_t v) noexcept {
  const float32x4_t pairs = vpaddq_f32(v.val[0], v.val[1]);
  return vpadd_f32(vget_low_f32(pairs), vget_high_f32(pairs));
}

GSTACK_SIMD_INLINE int32_t hsum_s32(int32x4_t v) noexcept { return vaddvq_s32(v); }

// Saturating narrowing in element order, a first.
GSTACK_SIMD_INLINE int16x8_t pack_sat_s32_s16(int32x4_t a, int32x4_t b) noexcept {
  return vqmovn_high_s32(vqmovn_s32(a), b);
}

GSTACK_SIMD_INLINE int8x16_t pack_sat_s16_s8(int16x8_t a, int16x8_t b) noexcept {
  return vqmovn_high_s16(vqmovn_s16(a), b);
}

}  // namespace gstack::simd
