#include <immintrin.h>

#include <cstring>

#include "phy/modulation/demapper_kernels.h"

namespace gstack::phy::detail::avx2 {
namespace {

constexpr size_t kBlock = 8;  // symbols

struct Constants {
  explicit Constants(uint8_t qam_order, float llr_scale) noexcept
      : scale(_mm256_set1_ps(llr_scale)) {
    const auto unit = static_cast<float>(level_unit(qam_order));
    unit2 = _mm256_set1_ps(2 * unit);
    unit4 = _mm256_set1_ps(4 * unit);
    unit8 = _mm256_set1_ps(8 * unit);
  }
  __m256 scale, unit2, unit4, unit8;
};

__m256 magnitude(__m256 v) noexcept { return _mm256_andnot_ps(_mm256_set1_ps(-0.0F), v); }

// The two axes of four symbols: |LLR| as integers and values with the signs of the LLRs. Values out
// of the range of int32_t become its minimum, which clip() treats as large.
template <size_t kAxisBits>
struct Soft {
  __m256i size[kAxisBits];
  __m256i sign[kAxisBits];
};

template <size_t kAxisBits>
[[gnu::always_inline]] inline Soft<kAxisBits> soft_bits(__m256 x, __m256 weight,
                                                        const Constants& c) noexcept {
  Soft<kAxisBits> soft;  // NOLINT(cppcoreguidelines-pro-type-member-init): all of it below
  __m256 distance[kAxisBits];
  distance[0] = magnitude(x);
  soft.sign[0] = _mm256_castps_si256(x);
  for (size_t k = 1; k < kAxisBits; ++k) {
    const size_t rest = kAxisBits - k;
    const __m256 edge = rest == 3 ? c.unit8 : rest == 2 ? c.unit4 : c.unit2;
    const __m256 t = _mm256_sub_ps(edge, distance[k - 1]);
    distance[k] = magnitude(t);
    soft.sign[k] = _mm256_castps_si256(t);
  }
  constexpr size_t kLast = kAxisBits - 1;
  if constexpr (kLast > 0) {
    const __m256 nearest = _mm256_mul_ps(distance[kLast], _mm256_sub_ps(c.unit2, distance[kLast]));
    for (size_t k = 0; k < kLast; ++k) {
      const __m256 difference =
          _mm256_fmadd_ps(distance[k], _mm256_add_ps(distance[k], c.unit2), nearest);
      soft.size[k] = _mm256_cvtps_epi32(_mm256_mul_ps(difference, weight));
    }
  }
  soft.size[kLast] =
      _mm256_cvtps_epi32(_mm256_mul_ps(_mm256_mul_ps(distance[kLast], c.unit4), weight));
  return soft;
}

// Packed bytes: size to [0, 127], then the sign. As unsigned bytes, everything that saturated on
// the way, in either direction, is at least 127.
__m256i clip(__m256i size, __m256i sign) noexcept {
  return _mm256_sign_epi8(_mm256_min_epu8(size, _mm256_set1_epi8(127)), sign);
}

template <uint8_t kOrder>
[[gnu::always_inline]] inline void demap_block(const cf32* symbols, const float* noise_var,
                                               const Constants& c, int8_t* llr) noexcept {
  constexpr size_t kAxisBits = kOrder / 2;
  const auto* in = reinterpret_cast<const float*>(symbols);
  const __m256 noise = _mm256_max_ps(_mm256_loadu_ps(noise_var), _mm256_set1_ps(kMinNoiseVar));
  const __m256 weight = _mm256_div_ps(c.scale, noise);
  const __m256i twice_low = _mm256_setr_epi32(0, 0, 1, 1, 2, 2, 3, 3);
  const __m256i twice_high = _mm256_setr_epi32(4, 4, 5, 5, 6, 6, 7, 7);
  const Soft<kAxisBits> a =
      soft_bits<kAxisBits>(_mm256_loadu_ps(in), _mm256_permutevar8x32_ps(weight, twice_low), c);
  const Soft<kAxisBits> b = soft_bits<kAxisBits>(_mm256_loadu_ps(in + 8),
                                                 _mm256_permutevar8x32_ps(weight, twice_high), c);
  // The packs keep the two 128-bit lanes, each with two symbols of a and later two of b, apart.
  // [k s] below: the bits 2k and 2k + 1 of symbol s.
  if constexpr (kOrder == 2) {
    const __m256i size = _mm256_packs_epi32(a.size[0], b.size[0]);
    const __m256i sign = _mm256_packs_epi32(a.sign[0], b.sign[0]);
    // [0 0] [0 1] [0 4] [0 5] | [0 2] [0 3] [0 6] [0 7]
    const __m256i packed = clip(_mm256_packs_epi16(size, size), _mm256_packs_epi16(sign, sign));
    const __m128i result =
        _mm_unpacklo_epi32(_mm256_castsi256_si128(packed), _mm256_extracti128_si256(packed, 1));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(llr), result);
  } else if constexpr (kOrder == 4) {
    const auto pack = [](const __m256i(&x)[2], const __m256i(&y)[2]) noexcept {
      return _mm256_packs_epi16(_mm256_packs_epi32(x[0], x[1]), _mm256_packs_epi32(y[0], y[1]));
    };
    // [0 0] [0 1] [1 0] [1 1] [0 4] [0 5] [1 4] [1 5] | the same for symbols 2, 3, 6, 7
    const __m256i packed = clip(pack(a.size, b.size), pack(a.sign, b.sign));
    const __m256i order = _mm256_broadcastsi128_si256(
        _mm_setr_epi8(0, 1, 4, 5, 2, 3, 6, 7, 8, 9, 12, 13, 10, 11, 14, 15));
    const __m256i result = _mm256_permute4x64_epi64(_mm256_shuffle_epi8(packed, order), 0xD8);
    _mm256_storeu_si256(reinterpret_cast<__m256i*>(llr), result);
  } else if constexpr (kOrder == 6) {
    const auto pack = [](const __m256i(&x)[3]) noexcept {
      return _mm256_packs_epi16(_mm256_packs_epi32(x[0], x[1]), _mm256_packs_epi32(x[2], x[2]));
    };
    const auto lanes = [&](const Soft<3>& soft) noexcept {
      const __m256i order = _mm256_broadcastsi128_si256(
          _mm_setr_epi8(0, 1, 4, 5, 8, 9, 2, 3, 6, 7, 10, 11, -1, -1, -1, -1));
      return _mm256_shuffle_epi8(clip(pack(soft.size), pack(soft.sign)), order);
    };
    // 12 bytes per lane. The stores overlap; the last one must not write beyond the 48 bytes.
    const __m256i first = lanes(a);
    const __m256i second = lanes(b);
    const __m128i last = _mm256_extracti128_si256(second, 1);
    _mm_storeu_si128(reinterpret_cast<__m128i*>(llr), _mm256_castsi256_si128(first));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(llr + 12), _mm256_extracti128_si256(first, 1));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(llr + 24), _mm256_castsi256_si128(second));
    _mm_storel_epi64(reinterpret_cast<__m128i*>(llr + 36), last);
    _mm_storeu_si32(llr + 44, _mm_shuffle_epi32(last, 2));
  } else {
    const auto pack = [](const __m256i(&x)[4]) noexcept {
      return _mm256_packs_epi16(_mm256_packs_epi32(x[0], x[1]), _mm256_packs_epi32(x[2], x[3]));
    };
    const auto store = [&](const Soft<4>& soft, int8_t* out) noexcept {
      const __m256i order = _mm256_broadcastsi128_si256(
          _mm_setr_epi8(0, 1, 4, 5, 8, 9, 12, 13, 2, 3, 6, 7, 10, 11, 14, 15));
      _mm256_storeu_si256(reinterpret_cast<__m256i*>(out),
                          _mm256_shuffle_epi8(clip(pack(soft.size), pack(soft.sign)), order));
    };
    store(a, llr);
    store(b, llr + 32);
  }
}

template <uint8_t kOrder>
void demap_order(const cf32* symbols, const float* noise_var, size_t n, float llr_scale,
                 int8_t* llr) noexcept {
  const Constants c(kOrder, llr_scale);
  if (n >= kBlock) {
    for (size_t i = 0; i + kBlock <= n; i += kBlock) {
      demap_block<kOrder>(symbols + i, noise_var + i, c, llr + i * kOrder);
    }
    // The last block overlaps the one before and writes the same values again.
    if (const size_t i = n - kBlock; n % kBlock != 0) {
      demap_block<kOrder>(symbols + i, noise_var + i, c, llr + i * kOrder);
    }
  } else if (n != 0) {
    alignas(32) cf32 symbols_left[kBlock] = {};
    alignas(32) float noise_var_left[kBlock] = {};
    alignas(32) int8_t llr_left[kBlock * kOrder];
    std::memcpy(symbols_left, symbols, n * sizeof(cf32));
    std::memcpy(noise_var_left, noise_var, n * sizeof(float));
    demap_block<kOrder>(symbols_left, noise_var_left, c, llr_left);
    std::memcpy(llr, llr_left, n * kOrder);
  }
}

void demap(uint8_t qam_order, const cf32* symbols, const float* noise_var, size_t n,
           float llr_scale, int8_t* llr) noexcept {
  switch (qam_order) {
    case 2:
      return demap_order<2>(symbols, noise_var, n, llr_scale, llr);
    case 4:
      return demap_order<4>(symbols, noise_var, n, llr_scale, llr);
    case 6:
      return demap_order<6>(symbols, noise_var, n, llr_scale, llr);
    default:
      return demap_order<8>(symbols, noise_var, n, llr_scale, llr);
  }
}

// bits: 32 bits of the sequence, first byte lowest.
__m256i negate_ones(__m256i llr, int32_t bits) noexcept {
  const __m256i spread = _mm256_setr_epi8(0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1,  //
                                          2, 2, 2, 2, 2, 2, 2, 2, 3, 3, 3, 3, 3, 3, 3, 3);
  const __m256i bit = _mm256_set1_epi64x(0x0102040810204080);  // byte i: bit i, first = 0x80
  const __m256i bytes = _mm256_shuffle_epi8(_mm256_set1_epi32(bits), spread);
  const __m256i ones = _mm256_cmpeq_epi8(_mm256_and_si256(bytes, bit), bit);
  return _mm256_sub_epi8(_mm256_xor_si256(llr, ones), ones);
}

void descramble(const uint8_t* sequence, int8_t* llr, size_t n) noexcept {
  int32_t bits = 0;
  for (; n >= 32; n -= 32, llr += 32, sequence += 4) {
    std::memcpy(&bits, sequence, sizeof(bits));
    auto* block = reinterpret_cast<__m256i*>(llr);
    _mm256_storeu_si256(block, negate_ones(_mm256_loadu_si256(block), bits));
  }
  if (n != 0) {
    alignas(32) int8_t rest[32] = {};
    bits = 0;
    std::memcpy(&bits, sequence, (n + 7) / 8);
    std::memcpy(rest, llr, n);
    auto* block = reinterpret_cast<__m256i*>(rest);
    _mm256_store_si256(block, negate_ones(_mm256_load_si256(block), bits));
    std::memcpy(llr, rest, n);
  }
}

}  // namespace

constexpr DemapperKernels kDemapper{"avx2", demap, descramble};

}  // namespace gstack::phy::detail::avx2
