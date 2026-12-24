#include <immintrin.h>

#include <algorithm>
#include <array>

#include "phy/ldpc/rate_match_kernels.h"

// All loops keep to the two 128-bit lanes: the lower lanes of a group of vectors hold the first
// part of the interleaved data and the upper lanes the second part, so nothing crosses them.
namespace gstack::phy::detail {
namespace {

__m256i load(const void* from) noexcept {
  return _mm256_loadu_si256(static_cast<const __m256i*>(from));
}

void store(void* to, __m256i value) noexcept {
  _mm256_storeu_si256(static_cast<__m256i*>(to), value);
}

// Sixteen bytes for _mm256_shuffle_epi8, the same in both lanes.
using Lookup = std::array<uint8_t, 16>;

__m256i both_lanes(const Lookup& from) noexcept {
  return _mm256_broadcastsi128_si256(
      _mm_loadu_si128(reinterpret_cast<const __m128i*>(from.data())));
}

// Eight 16-bit elements a, b and c: the k-th element of the result is that of the first vector for
// k = 0, 3, 6, of the second for k = 1, 4, 7 and of the third for k = 2, 5.
__m256i every_third(__m256i a, __m256i b, __m256i c) noexcept {
  return _mm256_blend_epi16(_mm256_blend_epi16(a, b, 0x92), c, 0x24);
}

// Four bits of row i, the first one most significant, to where they stand in byte `byte` of the
// 4 Q_m bits of f that these four columns make up.
template <size_t kQm>
constexpr auto kSpread = [] {
  std::array<std::array<Lookup, kQm / 2>, kQm> tables{};
  for (size_t i = 0; i < kQm; ++i) {
    for (size_t bits = 0; bits < 16; ++bits) {
      for (size_t j = 0; j < 4; ++j) {
        const size_t at = i + j * kQm;
        uint8_t& byte = tables[i][at / 8][bits];
        byte = static_cast<uint8_t>(byte | (bits >> (3 - j) & 1) << (7 - at % 8));
      }
    }
  }
  return tables;
}();

// v[k] holds byte k of every group of Q_m bytes. Afterwards the lower lanes of v[0], v[1], ... hold
// the first 8 Q_m bytes in order and the upper lanes the others.
template <size_t kQm>
void merge_bytes(__m256i (&v)[kQm]) noexcept {
  if constexpr (kQm == 6) {
    // Pairs of bytes first, then three vectors of pairs into three, for either half of the lanes.
    const __m256i order_a = both_lanes({0, 1, 6, 7, 12, 13, 2, 3, 8, 9, 14, 15, 4, 5, 10, 11});
    const __m256i order_b = both_lanes({10, 11, 0, 1, 6, 7, 12, 13, 2, 3, 8, 9, 14, 15, 4, 5});
    const __m256i order_c = both_lanes({4, 5, 10, 11, 0, 1, 6, 7, 12, 13, 2, 3, 8, 9, 14, 15});
    const auto merge = [&](__m256i a, __m256i b, __m256i c, __m256i* out) noexcept {
      a = _mm256_shuffle_epi8(a, order_a);
      b = _mm256_shuffle_epi8(b, order_b);
      c = _mm256_shuffle_epi8(c, order_c);
      out[0] = every_third(a, b, c);
      out[1] = every_third(c, a, b);
      out[2] = every_third(b, c, a);
    };
    const __m256i in[6] = {v[0], v[1], v[2], v[3], v[4], v[5]};
    merge(_mm256_unpacklo_epi8(in[0], in[1]), _mm256_unpacklo_epi8(in[2], in[3]),
          _mm256_unpacklo_epi8(in[4], in[5]), &v[0]);
    merge(_mm256_unpackhi_epi8(in[0], in[1]), _mm256_unpackhi_epi8(in[2], in[3]),
          _mm256_unpackhi_epi8(in[4], in[5]), &v[3]);
  } else {
    // A perfect shuffle per step: v[k] and v[k + Q_m / 2] become neighbours.
    for (size_t step = 1; step < kQm; step *= 2) {
      __m256i in[kQm];
      std::copy_n(v, kQm, in);
      for (size_t k = 0; k < kQm / 2; ++k) {
        v[2 * k] = _mm256_unpacklo_epi8(in[k], in[k + kQm / 2]);
        v[2 * k + 1] = _mm256_unpackhi_epi8(in[k], in[k + kQm / 2]);
      }
    }
  }
}

template <size_t kQm>
void interleave(const uint64_t* e, size_t columns, uint8_t* f) noexcept {
  const __m256i swap_bytes = both_lanes({7, 6, 5, 4, 3, 2, 1, 0, 15, 14, 13, 12, 11, 10, 9, 8});
  const __m256i low_half = _mm256_set1_epi8(0x0F);
  for (size_t j = 0; j < columns; j += 256) {
    __m256i bytes[kQm];
    std::fill_n(bytes, kQm, _mm256_setzero_si256());
    for (size_t i = 0; i < kQm; ++i) {
      const size_t at = i * columns + j;
      const __m128i left = _mm_cvtsi64_si128(static_cast<int64_t>(at % 64));
      const __m128i right = _mm_cvtsi64_si128(static_cast<int64_t>(64 - at % 64));
      __m256i row = _mm256_or_si256(_mm256_sll_epi64(load(e + at / 64), left),
                                    _mm256_srl_epi64(load(e + at / 64 + 1), right));
      row = _mm256_shuffle_epi8(row, swap_bytes);
      const __m256i first = _mm256_and_si256(_mm256_srli_epi16(row, 4), low_half);
      const __m256i second = _mm256_and_si256(row, low_half);
      for (size_t k = 0; k < kQm / 2; ++k) {
        const __m256i table = both_lanes(kSpread<kQm>[i][k]);
        bytes[k] = _mm256_or_si256(bytes[k], _mm256_shuffle_epi8(table, first));
        bytes[kQm / 2 + k] =
            _mm256_or_si256(bytes[kQm / 2 + k], _mm256_shuffle_epi8(table, second));
      }
    }
    merge_bytes<kQm>(bytes);
    for (size_t k = 0; k < kQm; ++k) {
      _mm_storeu_si128(reinterpret_cast<__m128i*>(f + 16 * k), _mm256_castsi256_si128(bytes[k]));
      _mm_storeu_si128(reinterpret_cast<__m128i*>(f + 16 * (kQm + k)),
                       _mm256_extracti128_si256(bytes[k], 1));
    }
    f += 32 * kQm;
  }
}

// 32 columns of Q_m LLRs each: out[i] gets row i.
template <size_t kQm>
void split_bytes(const int8_t* f, __m256i (&out)[kQm]) noexcept {
  __m256i v[kQm];
  for (size_t k = 0; k < kQm; ++k) {
    v[k] = _mm256_inserti128_si256(
        _mm256_castsi128_si256(_mm_loadu_si128(reinterpret_cast<const __m128i*>(f + 16 * k))),
        _mm_loadu_si128(reinterpret_cast<const __m128i*>(f + 16 * (kQm + k))), 1);
  }
  if constexpr (kQm == 6) {
    // Rows 0 and 1, 2 and 3, 4 and 5 are pairs of bytes: every third pair of three vectors. They
    // are put in order with the even row in the lower and the odd row in the upper eight bytes.
    const __m256i order_a = both_lanes({0, 6, 12, 2, 8, 14, 4, 10, 1, 7, 13, 3, 9, 15, 5, 11});
    const __m256i order_b = both_lanes({2, 8, 14, 4, 10, 0, 6, 12, 3, 9, 15, 5, 11, 1, 7, 13});
    const __m256i order_c = both_lanes({4, 10, 0, 6, 12, 2, 8, 14, 5, 11, 1, 7, 13, 3, 9, 15});
    __m256i pairs[6];
    for (size_t half = 0; half < 2; ++half) {
      const __m256i a = v[3 * half];
      const __m256i b = v[3 * half + 1];
      const __m256i c = v[3 * half + 2];
      pairs[3 * half] = _mm256_shuffle_epi8(every_third(a, b, c), order_a);
      pairs[3 * half + 1] = _mm256_shuffle_epi8(every_third(c, a, b), order_b);
      pairs[3 * half + 2] = _mm256_shuffle_epi8(every_third(b, c, a), order_c);
    }
    for (size_t pair = 0; pair < 3; ++pair) {
      out[2 * pair] = _mm256_unpacklo_epi64(pairs[pair], pairs[pair + 3]);
      out[2 * pair + 1] = _mm256_unpackhi_epi64(pairs[pair], pairs[pair + 3]);
    }
  } else {
    // Transposition by perfect shuffles, the first of them within each vector.
    constexpr Lookup kByRow = [] {
      Lookup order{};
      for (size_t i = 0; i < 16; ++i) {
        order[i] = static_cast<uint8_t>(i / (16 / kQm) + i % (16 / kQm) * kQm);
      }
      return order;
    }();
    const __m256i by_row = both_lanes(kByRow);
    for (__m256i& x : v) {
      x = _mm256_shuffle_epi8(x, by_row);
    }
    if constexpr (kQm == 2) {
      out[0] = _mm256_unpacklo_epi64(v[0], v[1]);
      out[1] = _mm256_unpackhi_epi64(v[0], v[1]);
    } else if constexpr (kQm == 4) {
      const __m256i a = _mm256_unpacklo_epi32(v[0], v[1]);
      const __m256i b = _mm256_unpackhi_epi32(v[0], v[1]);
      const __m256i c = _mm256_unpacklo_epi32(v[2], v[3]);
      const __m256i d = _mm256_unpackhi_epi32(v[2], v[3]);
      out[0] = _mm256_unpacklo_epi64(a, c);
      out[1] = _mm256_unpackhi_epi64(a, c);
      out[2] = _mm256_unpacklo_epi64(b, d);
      out[3] = _mm256_unpackhi_epi64(b, d);
    } else {
      __m256i pairs[8];
      for (size_t k = 0; k < 4; ++k) {
        pairs[k] = _mm256_unpacklo_epi16(v[2 * k], v[2 * k + 1]);
        pairs[4 + k] = _mm256_unpackhi_epi16(v[2 * k], v[2 * k + 1]);
      }
      for (size_t half = 0; half < 2; ++half) {
        const __m256i* const p = &pairs[4 * half];
        const __m256i a = _mm256_unpacklo_epi32(p[0], p[1]);
        const __m256i b = _mm256_unpackhi_epi32(p[0], p[1]);
        const __m256i c = _mm256_unpacklo_epi32(p[2], p[3]);
        const __m256i d = _mm256_unpackhi_epi32(p[2], p[3]);
        out[4 * half] = _mm256_unpacklo_epi64(a, c);
        out[4 * half + 1] = _mm256_unpackhi_epi64(a, c);
        out[4 * half + 2] = _mm256_unpacklo_epi64(b, d);
        out[4 * half + 3] = _mm256_unpackhi_epi64(b, d);
      }
    }
  }
}

template <size_t kQm>
void deinterleave(const int8_t* f, size_t columns, int8_t* e) noexcept {
  if (columns < 32) {
    scalar::kRateMatch.deinterleave(f, columns, kQm, e);
    return;
  }
  for (size_t j = 0; j < columns; j += 32) {
    // The last step goes back to a full one; it writes some values a second time.
    j = std::min(j, columns - 32);
    __m256i rows[kQm];
    split_bytes<kQm>(f + j * kQm, rows);
    for (size_t i = 0; i < kQm; ++i) {
      store(e + i * columns + j, rows[i]);
    }
  }
}

void interleave(const uint64_t* e, size_t columns, size_t qm, uint8_t* f) noexcept {
  switch (qm) {
    case 2:
      return interleave<2>(e, columns, f);
    case 4:
      return interleave<4>(e, columns, f);
    case 6:
      return interleave<6>(e, columns, f);
    default:
      return interleave<8>(e, columns, f);
  }
}

void deinterleave(const int8_t* f, size_t columns, size_t qm, int8_t* e) noexcept {
  switch (qm) {
    case 2:
      return deinterleave<2>(f, columns, e);
    case 4:
      return deinterleave<4>(f, columns, e);
    case 6:
      return deinterleave<6>(f, columns, e);
    default:
      return deinterleave<8>(f, columns, e);
  }
}

void add(const int8_t* e, size_t n, int8_t* sum) noexcept {
  if (n < 32) {
    scalar::kRateMatch.add(e, n, sum);
    return;
  }
  // The last 32 sums, from the values before the loop changes some of them.
  const __m256i last = _mm256_adds_epi8(load(sum + n - 32), load(e + n - 32));
  for (size_t i = 0; i + 32 <= n; i += 32) {
    store(sum + i, _mm256_adds_epi8(load(sum + i), load(e + i)));
  }
  store(sum + n - 32, last);
}

}  // namespace

const RateMatchKernels avx2::kRateMatch = {"avx2", interleave, deinterleave, add};

}  // namespace gstack::phy::detail
