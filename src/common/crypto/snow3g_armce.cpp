#include <arm_neon.h>

#include "common/crypto/gf256.h"
#include "common/crypto/kernels.h"
#include "common/crypto/snow3g_core.h"

namespace gstack::crypto::detail::armce {
namespace {

struct SBoxes {
  // SubBytes and MixColumns of one AES round. ShiftRows moves bytes between columns; with four
  // equal columns it changes nothing.
  static uint32_t s1(uint32_t w) noexcept {
    const uint8x16_t columns = vreinterpretq_u8_u32(vdupq_n_u32(w));
    return first_column(vaesmcq_u8(vaeseq_u8(columns, vdupq_n_u8(0))));
  }

  static uint32_t s2(uint32_t w) noexcept {
    const uint8x16_t s = look_up(vreinterpretq_u8_u32(vdupq_n_u32(w)));
    // Rotating equal columns together is a rotation of each column.
    const uint8x16_t rot1 = vextq_u8(s, s, 1);
    const uint8x16_t rot2 = vextq_u8(s, s, 2);
    const uint8x16_t rot3 = vextq_u8(s, s, 3);
    const uint8x16_t doubled = times_x(veorq_u8(s, rot1));
    return first_column(veorq_u8(veorq_u8(doubled, rot1), veorq_u8(rot2, rot3)));
  }

 private:
  static uint32_t first_column(uint8x16_t v) noexcept {
    return vgetq_lane_u32(vreinterpretq_u32_u8(v), 0);
  }

  // S_Q. An index outside 0..63 yields 0 in the first look-up and keeps the value in the others.
  static uint8x16_t look_up(uint8x16_t index) noexcept {
    const uint8x16_t step = vdupq_n_u8(64);
    uint8x16_t result = vqtbl4q_u8(vld1q_u8_x4(kSqSbox.v), index);
    index = vsubq_u8(index, step);
    result = vqtbx4q_u8(result, vld1q_u8_x4(kSqSbox.v + 64), index);
    index = vsubq_u8(index, step);
    result = vqtbx4q_u8(result, vld1q_u8_x4(kSqSbox.v + 128), index);
    index = vsubq_u8(index, step);
    return vqtbx4q_u8(result, vld1q_u8_x4(kSqSbox.v + 192), index);
  }

  // MULx with 0x69: SNOW 3G specification, 3.1.1.
  static uint8x16_t times_x(uint8x16_t v) noexcept {
    const uint8x16_t carry = vreinterpretq_u8_s8(vshrq_n_s8(vreinterpretq_s8_u8(v), 7));
    return veorq_u8(vshlq_n_u8(v, 1), vandq_u8(carry, vdupq_n_u8(kSqPoly)));
  }
};

uint64x2_t multiply_low(uint64x2_t a, uint64x2_t b) noexcept {
  return vreinterpretq_u64_p128(vmull_p64(vgetq_lane_p64(vreinterpretq_p64_u64(a), 0),
                                          vgetq_lane_p64(vreinterpretq_p64_u64(b), 0)));
}
uint64x2_t multiply_high(uint64x2_t a, uint64x2_t b) noexcept {
  return vreinterpretq_u64_p128(vmull_high_p64(vreinterpretq_p64_u64(a), vreinterpretq_p64_u64(b)));
}

// 128-bit product modulo x^64 + x^4 + x^3 + x + 1. The first fold leaves at most 4 bits above x^63.
uint64x2_t reduce(uint64x2_t product) noexcept {
  const uint64x2_t poly = vdupq_n_u64(0x1b);
  const uint64x2_t fold1 = multiply_high(product, poly);
  const uint64x2_t fold2 = multiply_high(fold1, poly);
  return veorq_u64(product, veorq_u64(fold1, fold2));  // the low half is the result
}

uint64x2_t multiply(uint64x2_t a, uint64x2_t b) noexcept { return reduce(multiply_low(a, b)); }

uint64x2_t load_be64_pair(const uint8_t* p) noexcept {
  return vreinterpretq_u64_u8(vrev64q_u8(vld1q_u8(p)));
}

}  // namespace

void xor_keystream(const uint8_t* key, const uint32_t* iv, uint8_t* data, size_t size) noexcept {
  Snow3g<SBoxes>(key, iv).xor_keystream(data, size);
}

uint64_t gf64_eval(uint64_t eval, uint64_t p, const uint8_t* data, size_t words) noexcept {
  const uint64x2_t zero = vdupq_n_u64(0);
  const uint64x2_t p1 = vdupq_n_u64(p);
  uint64x2_t e = vsetq_lane_u64(eval, zero, 0);
  if (words >= 8) {
    // One reduction for four words: (e ^ m0) p^4 ^ m1 p^3 ^ m2 p^2 ^ m3 p.
    const uint64x2_t p2 = multiply(p1, p1);
    const uint64x2_t p3 = multiply(p2, p1);
    const uint64x2_t p4 = multiply(p2, p2);
    const uint64x2_t p43 = vzip1q_u64(p4, p3);
    const uint64x2_t p21 = vzip1q_u64(p2, p1);
    for (; words >= 4; words -= 4, data += 32) {
      const uint64x2_t m01 = veorq_u64(load_be64_pair(data), vzip1q_u64(e, zero));
      const uint64x2_t m23 = load_be64_pair(data + 16);
      const uint64x2_t sum01 = veorq_u64(multiply_low(m01, p43), multiply_high(m01, p43));
      const uint64x2_t sum23 = veorq_u64(multiply_low(m23, p21), multiply_high(m23, p21));
      e = reduce(veorq_u64(sum01, sum23));
    }
  }
  for (; words > 0; --words, data += 8) {
    const uint64x2_t m = vreinterpretq_u64_u8(vcombine_u8(vrev64_u8(vld1_u8(data)), vdup_n_u8(0)));
    e = multiply(veorq_u64(e, m), p1);
  }
  return vgetq_lane_u64(e, 0);
}

}  // namespace gstack::crypto::detail::armce
