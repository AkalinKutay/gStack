#include "phy/polar/rate_match.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "common/types.h"
#include "phy/polar/tables/ts38212_polar.h"

namespace gstack::phy {
namespace {

using ts38212::kPolarSubBlockInterleaver;

// Index in y of e_0, 5.4.1.2.
size_t first_selected(const PolarCode& code) noexcept {
  return code.rate_matching == PolarRateMatching::Puncturing ? size_t{code.n} - code.params.e : 0;
}

// T of 5.4.1.3: the smallest number of rows whose triangle holds e bits.
size_t triangle_size(size_t e) noexcept {
  auto t = static_cast<size_t>(std::sqrt(2 * static_cast<float>(e)));
  while (t > 1 && (t - 1) * t / 2 >= e) {
    --t;
  }
  while (t * (t + 1) / 2 < e) {
    ++t;
  }
  return t;
}

// The triangle of 5.4.1.3 for I_BIL = 1. The bits e_0, e_1, ... go into its rows, row i has
// size - i of them, and leave it by columns as f_0, f_1, ...
struct Triangle {
  explicit Triangle(size_t e) noexcept : size(triangle_size(e)), full_rows(size) {
    while (row(full_rows) > e) {
      --full_rows;
    }
    rest = e - row(full_rows);
  }

  // Index in e of the first bit of a row.
  size_t row(size_t i) const noexcept { return i * (2 * size + 1 - i) / 2; }
  size_t column_length(size_t j) const noexcept {
    return std::min(full_rows, size - j) + (j < rest ? 1 : 0);
  }

  size_t size;
  size_t full_rows;
  size_t rest;  // bits in the row after the full ones; all later rows are empty
};

// words[i] byte j <-> words[j] byte i.
void transpose_bytes(std::array<uint64_t, 8>& words) noexcept {
  constexpr uint64_t kLowParts[3] = {0x00000000FFFFFFFF, 0x0000FFFF0000FFFF, 0x00FF00FF00FF00FF};
  size_t distance = 4;
  for (const uint64_t low : kLowParts) {
    for (size_t i = 0; i < 8; ++i) {
      if ((i & distance) == 0) {
        const uint64_t swapped = (words[i] >> (8 * distance) ^ words[i + distance]) & low;
        words[i + distance] ^= swapped;
        words[i] ^= swapped << (8 * distance);
      }
    }
    distance /= 2;
  }
}

// e_index for f_0, f_1, ...: most of the triangle in blocks of 8 x 8, because one LLR at a time
// takes longer than all the rest of a decoder call if E is large.
void deinterleave(size_t e, const int8_t* f, int8_t* to) noexcept {
  const Triangle triangle(e);
  for (size_t first = 0; first < triangle.size; first += 8) {
    const size_t columns = std::min<size_t>(8, triangle.size - first);
    std::array<const int8_t*, 8> column{};
    for (size_t j = 0; j < columns; ++j) {
      column[j] = f;
      f += triangle.column_length(first + j);
    }
    size_t done = 0;
    if (columns == 8) {
      // Down to the shortest of the eight columns.
      const size_t rows = std::min(triangle.full_rows, triangle.size - (first + 7));
      for (; done + 8 <= rows; done += 8) {
        std::array<uint64_t, 8> block{};
        for (size_t j = 0; j < 8; ++j) {
          std::memcpy(&block[j], column[j] + done, 8);
        }
        transpose_bytes(block);
        for (size_t i = 0; i < 8; ++i) {
          std::memcpy(to + triangle.row(done + i) + first, &block[i], 8);
        }
      }
    }
    for (size_t j = 0; j < columns; ++j) {
      const size_t length = triangle.column_length(first + j);
      size_t index = triangle.row(done) + first + j;
      for (size_t i = done; i < length; ++i) {
        to[index] = column[j][i];
        index += triangle.size - i;
      }
    }
  }
}

}  // namespace

void polar_rate_match(const PolarCode& code, const PolarBits& d, uint8_t* f) noexcept {
  const size_t n = code.n;
  const size_t e = code.params.e;
  const size_t width = n / 32;
  PolarBits y{};
  for (size_t i = 0; i < 32; ++i) {
    const size_t from = kPolarSubBlockInterleaver[i] * width;
    const size_t to = i * width;
    // A sub-block has at most 32 bits and never crosses a word.
    const uint64_t block = d[from / 64] >> (from % 64) & ((uint64_t{1} << width) - 1);
    y[to / 64] |= block << (to % 64);
  }
  const size_t period = std::max(n, size_t{64});
  if (n == 32) {
    y[0] |= y[0] << 32;
  }

  const size_t first = first_selected(code);
  if (code.params.i_bil) {
    std::memset(f, 0, (e + 7) / 8);
    const Triangle triangle(e);
    size_t k = 0;
    for (size_t j = 0; j < triangle.size; ++j) {
      for (size_t i = 0; i < triangle.column_length(j); ++i, ++k) {
        const size_t at = (first + triangle.row(i) + j) % n;
        const auto bit = static_cast<uint32_t>(y[at / 64] >> (at % 64) & 1);
        f[k / 8] = static_cast<uint8_t>(f[k / 8] | bit << (7 - k % 8));
      }
    }
    return;
  }
  for (size_t done = 0; done < e; done += 64) {
    const size_t at = (first + done) % period;
    uint64_t bits = y[at / 64] >> (at % 64);
    if (at % 64 != 0) {
      bits |= y[(at / 64 + 1) % (period / 64)] << (64 - at % 64);
    }
    const size_t count = std::min(e - done, size_t{64});
    bits = reverse_in_bytes(bits & ~uint64_t{0} >> (64 - count));
    std::memcpy(f + done / 8, &bits, (count + 7) / 8);
  }
}

void polar_rate_dematch(const PolarCode& code, const int8_t* f, int16_t* d) noexcept {
  const size_t n = code.n;
  const size_t e = code.params.e;
  alignas(kCacheLine) int8_t deinterleaved[kMaxPolarE];
  const int8_t* selected = f;
  if (code.params.i_bil) {
    deinterleave(e, f, deinterleaved);
    selected = deinterleaved;
  }

  alignas(kCacheLine) std::array<int16_t, kMaxPolarN> y{};
  if (code.rate_matching == PolarRateMatching::Shortening) {
    std::fill(y.begin() + static_cast<ptrdiff_t>(e), y.begin() + static_cast<ptrdiff_t>(n),
              kPolarKnownZero);
  }
  int16_t* const first = y.data() + first_selected(code);
  for (size_t done = 0; done < e; done += n) {
    const size_t count = std::min(e - done, n);
    for (size_t i = 0; i < count; ++i) {
      first[i] = static_cast<int16_t>(first[i] + selected[done + i]);
    }
  }
  const size_t width = n / 32;
  for (size_t i = 0; i < 32; ++i) {
    std::copy_n(&y[i * width], width, d + kPolarSubBlockInterleaver[i] * width);
  }
}

}  // namespace gstack::phy
