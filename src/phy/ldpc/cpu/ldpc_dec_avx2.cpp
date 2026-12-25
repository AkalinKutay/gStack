#include <immintrin.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <type_traits>
#include <utility>

#include "phy/ldpc/cpu/kernels.h"

namespace gstack::phy::detail::avx2 {
namespace {

static_assert(kLdpcLanes == sizeof(__m256i));

template <size_t kValue>
using Index = std::integral_constant<size_t, kValue>;

template <class F, size_t... kIndex>
[[gnu::always_inline]] inline void unroll(const F& f, std::index_sequence<kIndex...>) noexcept {
  (f(Index<kIndex>{}), ...);
}

inline __m256i load(const int8_t* from) noexcept {
  return _mm256_load_si256(reinterpret_cast<const __m256i*>(from));
}
inline __m256i load_unaligned(const int8_t* from) noexcept {
  return _mm256_loadu_si256(reinterpret_cast<const __m256i*>(from));
}
inline void store(int8_t* to, __m256i value) noexcept {
  _mm256_store_si256(reinterpret_cast<__m256i*>(to), value);
}

constexpr size_t kMaxVectors = 16;  // of a row; 12 for the largest lifting size

// Where the vectors of a column begin, counted from `shared`: (at + 0, 32, 64, ...) mod z. Written
// down before the loop over the vectors, where it would take four instructions for each of them.
inline void find_vectors(const int8_t* column, size_t at, const int8_t* shared, size_t z,
                         uint16_t* from) noexcept {
  const __m256i steps =
      _mm256_setr_epi16(0, 32, 64, 96, 128, 160, 192, 224, 256, 288, 320, 352, 384, 416, 448, 480);
  const __m256i straight = _mm256_add_epi16(_mm256_set1_epi16(static_cast<int16_t>(at)), steps);
  // Below z the difference wraps around to a large number.
  const __m256i wrapped = _mm256_min_epu16(
      straight, _mm256_sub_epi16(straight, _mm256_set1_epi16(static_cast<int16_t>(z))));
  const __m256i base = _mm256_set1_epi16(static_cast<int16_t>(column - shared));
  _mm256_store_si256(reinterpret_cast<__m256i*>(from), _mm256_add_epi16(wrapped, base));
}
static_assert(2 * kMaxSharedColumns * kColumnStride < 1U << 16);

// The smallest magnitude of all edges but one comes from a pass forward over the edges and one
// back: 3 minima per edge. Tracking the two smallest ones takes 3 as well, but then every edge has
// to be compared with them and to choose. The degree is a constant, so both passes are unrolled.
template <size_t kDegree, bool kExtension, bool kFirst>
void update_row(const LdpcRow& row, const int8_t* shared, size_t z) noexcept {
  constexpr auto kEdges = std::make_index_sequence<kDegree>{};
  alignas(sizeof(__m256i)) uint16_t from[kDegree][kMaxVectors];
  int8_t* out[kDegree];  // a local copy: a store of int8_t may change everything behind a pointer
  for (size_t e = 0; e < kDegree; ++e) {
    const LdpcRow::Edge& edge = row.edges[e];
    find_vectors(edge.in, edge.at, shared, z, from[e]);
    out[e] = edge.out;
  }
  const int8_t* const parity = row.parity;
  int8_t* messages = row.messages;
  const __m256i offset = _mm256_set1_epi8(static_cast<char>(row.offset));
  const __m256i limit = _mm256_set1_epi8(static_cast<char>(kMaxMessage + row.offset));
  const __m256i largest = _mm256_set1_epi8(127);
  const __m256i zero = _mm256_setzero_si256();
  for (size_t vector = 0; vector * kLdpcLanes < z; ++vector) {
    const size_t w = vector * kLdpcLanes;
    __m256i input[kDegree];
    __m256i magnitude[kDegree];
    __m256i before[kDegree];  // smallest magnitude of the edges before this one
    __m256i smallest = limit;
    __m256i signs = zero;
    if constexpr (kExtension) {
      signs = load(parity + w);
      smallest = _mm256_min_epu8(limit, _mm256_abs_epi8(signs));
    }
    unroll(
        [&](auto e) __attribute__((always_inline)) {
          const __m256i value = load_unaligned(shared + from[e][vector]);
          input[e] = kFirst ? value : _mm256_subs_epi8(value, load(messages + kLdpcLanes * e));
          magnitude[e] = _mm256_abs_epi8(input[e]);
          before[e] = smallest;
          smallest = _mm256_min_epu8(smallest, magnitude[e]);
          signs = _mm256_xor_si256(signs, input[e]);
        },
        kEdges);
    // 127 or -128 with the product of all signs. Its exclusive or with an input has the sign of the
    // message and is 0 only in the exception that kernels.h describes.
    const __m256i product = _mm256_xor_si256(_mm256_cmpgt_epi8(zero, signs), largest);
    __m256i behind;  // smallest magnitude of the edges behind this one
    unroll(
        [&](auto i) __attribute__((always_inline)) {
          constexpr size_t kEdge = kDegree - 1 - i;
          __m256i others = before[kEdge];
          if constexpr (i == 0) {
            behind = magnitude[kEdge];
          } else {
            others = _mm256_min_epu8(others, behind);
            behind = _mm256_min_epu8(behind, magnitude[kEdge]);
          }
          const __m256i message = _mm256_sign_epi8(_mm256_subs_epu8(others, offset),
                                                   _mm256_xor_si256(product, input[kEdge]));
          store(messages + kLdpcLanes * kEdge, message);
          store(out[kEdge] + w, _mm256_adds_epi8(input[kEdge], message));
        },
        kEdges);
    messages += kLdpcLanes * kDegree;
  }
  // The copy behind the end. A column shorter than a vector is repeated in it, and the store has to
  // start at a multiple of its length.
  const size_t end = z >= kLdpcLanes ? z : kLdpcLanes / z * z;
  for (size_t e = 0; e < kDegree; ++e) {
    _mm256_storeu_si256(reinterpret_cast<__m256i*>(out[e] + end), load(out[e]));
  }
}

template <bool kFirst>
void iterate_rows(LdpcWorkspace& ws) noexcept {
  const size_t z = ws.z;
  const int8_t* const shared = ws.shared[0][0];
  for (size_t i = 0; i < ws.row_count; ++i) {
    const LdpcRow row = take_row(ws, ws.rows[i]);
    // The degrees of rows 0 to 3 are 19, 8 and 10; those of the others are 2 to 9.
    if (row.parity == nullptr) {
      switch (row.degree) {
        case 8:
          update_row<8, false, kFirst>(row, shared, z);
          break;
        case 10:
          update_row<10, false, kFirst>(row, shared, z);
          break;
        default:
          update_row<19, false, kFirst>(row, shared, z);
      }
      continue;
    }
    switch (row.degree) {
      case 2:
        update_row<2, true, kFirst>(row, shared, z);
        break;
      case 3:
        update_row<3, true, kFirst>(row, shared, z);
        break;
      case 4:
        update_row<4, true, kFirst>(row, shared, z);
        break;
      case 5:
        update_row<5, true, kFirst>(row, shared, z);
        break;
      case 6:
        update_row<6, true, kFirst>(row, shared, z);
        break;
      case 7:
        update_row<7, true, kFirst>(row, shared, z);
        break;
      case 8:
        update_row<8, true, kFirst>(row, shared, z);
        break;
      default:
        update_row<9, true, kFirst>(row, shared, z);
    }
  }
}

void iterate(LdpcWorkspace& ws) noexcept {
  if (ws.iteration == 0) {
    iterate_rows<true>(ws);
  } else {
    iterate_rows<false>(ws);
  }
}

// Signs of 32 values, the first one in the most significant bit of the first byte in memory.
inline uint32_t pack_signs(const int8_t* from) noexcept {
  const __m256i reversed =
      _mm256_setr_epi8(7, 6, 5, 4, 3, 2, 1, 0, 15, 14, 13, 12, 11, 10, 9, 8,  //
                       7, 6, 5, 4, 3, 2, 1, 0, 15, 14, 13, 12, 11, 10, 9, 8);
  return static_cast<uint32_t>(
      _mm256_movemask_epi8(_mm256_shuffle_epi8(load_unaligned(from), reversed)));
}

void hard_decisions(const LdpcWorkspace& ws, size_t n_bits, uint8_t* bits) noexcept {
  const size_t z = ws.z;
  const int8_t* const shared = ws.shared[0][0];
  alignas(sizeof(__m256i)) uint16_t from[kMaxVectors];
  uint64_t held = 0;  // bits that do not fill a byte yet, the last one least significant
  size_t held_count = 0;
  for (size_t column = 0; column * z < n_bits; ++column) {
    const size_t rotation = ws.rotation[column];
    find_vectors(ws.shared[ws.buffer[column]][column], rotation == 0 ? 0 : z - rotation, shared, z,
                 from);
    if (z % 8 == 0) {
      uint8_t* const to = bits + column * z / 8;
      for (size_t vector = 0; vector * kLdpcLanes < z; ++vector) {
        // Too many bits of a column are written over by the next one.
        const uint32_t signs = pack_signs(shared + from[vector]);
        std::memcpy(to + vector * sizeof(signs), &signs, sizeof(signs));
      }
      continue;
    }
    for (size_t vector = 0; vector * kLdpcLanes < z; ++vector) {
      const uint32_t signs = pack_signs(shared + from[vector]);
      const size_t count = std::min(z - vector * kLdpcLanes, kLdpcLanes);
      held = held << count | __builtin_bswap32(signs) >> (32 - count);
      held_count += count;
      while (held_count >= 8) {
        held_count -= 8;
        *bits++ = static_cast<uint8_t>(held >> held_count);
      }
    }
  }
  if (held_count != 0) {
    *bits = static_cast<uint8_t>(held << (8 - held_count));
  }
}

}  // namespace

const LdpcKernels kLdpc{"avx2", iterate, hard_decisions};

}  // namespace gstack::phy::detail::avx2
