#include <immintrin.h>

#include <bit>
#include <cstring>

#include "common/crypto/kernels.h"
#include "common/crypto/snow3g_core.h"

namespace gstack::crypto::detail::aesni {
namespace {

struct SBoxes {
  // SubBytes and MixColumns of one AES round. ShiftRows moves bytes between columns; with four
  // equal columns it changes nothing.
  static uint32_t s1(uint32_t w) noexcept {
    const __m128i column = _mm_set1_epi32(std::bit_cast<int32_t>(w));
    return std::bit_cast<uint32_t>(
        _mm_cvtsi128_si32(_mm_aesenc_si128(column, _mm_setzero_si128())));
  }
  static uint32_t s2(uint32_t w) noexcept {
    return kSqMix.v[w & 0xff] ^ std::rotl(kSqMix.v[(w >> 8) & 0xff], 8) ^
           std::rotl(kSqMix.v[(w >> 16) & 0xff], 16) ^ std::rotl(kSqMix.v[w >> 24], 24);
  }
};

__m128i to_vector(uint64_t v) noexcept { return _mm_cvtsi64_si128(std::bit_cast<int64_t>(v)); }

uint64_t load_be64(const uint8_t* p) noexcept {
  uint64_t v = 0;
  std::memcpy(&v, p, sizeof(v));
  return __builtin_bswap64(v);
}

// 128-bit product modulo x^64 + x^4 + x^3 + x + 1. The first fold leaves at most 4 bits above x^63.
__m128i reduce(__m128i product) noexcept {
  const __m128i poly = _mm_cvtsi32_si128(0x1b);
  const __m128i fold1 = _mm_clmulepi64_si128(product, poly, 0x01);
  const __m128i fold2 = _mm_clmulepi64_si128(fold1, poly, 0x01);
  return _mm_xor_si128(product, _mm_xor_si128(fold1, fold2));  // the low half is the result
}

__m128i multiply(__m128i a, __m128i b) noexcept { return reduce(_mm_clmulepi64_si128(a, b, 0x00)); }

}  // namespace

void xor_keystream(const uint8_t* key, const uint32_t* iv, uint8_t* data, size_t size) noexcept {
  Snow3g<SBoxes>(key, iv).xor_keystream(data, size);
}

uint64_t gf64_eval(uint64_t eval, uint64_t p, const uint8_t* data, size_t words) noexcept {
  const __m128i p1 = to_vector(p);
  __m128i e = to_vector(eval);
  if (words >= 8) {
    // One reduction for four words: (e ^ m0) p^4 ^ m1 p^3 ^ m2 p^2 ^ m3 p.
    const __m128i p2 = multiply(p1, p1);
    const __m128i p3 = multiply(p2, p1);
    const __m128i p4 = multiply(p2, p2);
    const __m128i p12 = _mm_unpacklo_epi64(p1, p2);
    const __m128i p34 = _mm_unpacklo_epi64(p3, p4);
    // Low half: later word, high half: earlier word, as in p12 and p34.
    const __m128i swap = _mm_set_epi8(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15);
    for (; words >= 4; words -= 4, data += 32) {
      __m128i m01 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data));
      __m128i m23 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data + 16));
      m01 = _mm_xor_si128(_mm_shuffle_epi8(m01, swap), _mm_slli_si128(e, 8));
      m23 = _mm_shuffle_epi8(m23, swap);
      const __m128i sum01 =
          _mm_xor_si128(_mm_clmulepi64_si128(m01, p34, 0x11), _mm_clmulepi64_si128(m01, p34, 0x00));
      const __m128i sum23 =
          _mm_xor_si128(_mm_clmulepi64_si128(m23, p12, 0x11), _mm_clmulepi64_si128(m23, p12, 0x00));
      e = reduce(_mm_xor_si128(sum01, sum23));
    }
  }
  for (; words > 0; --words, data += 8) {
    e = multiply(_mm_xor_si128(e, to_vector(load_be64(data))), p1);
  }
  return std::bit_cast<uint64_t>(_mm_cvtsi128_si64(e));
}

}  // namespace gstack::crypto::detail::aesni
