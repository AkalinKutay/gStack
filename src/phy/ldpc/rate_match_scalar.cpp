#include <algorithm>
#include <array>

#include "phy/ldpc/encoder_bits.h"
#include "phy/ldpc/rate_match_kernels.h"

namespace gstack::phy::detail {
namespace {

// Eight bits of e_0, e_1, ..., first bit most significant, to where they stand in the first
// 8 Q_m bits of f, first bit in the most significant position of the word.
using SpreadTable = std::array<uint64_t, 256>;

constexpr SpreadTable make_spread_table(size_t qm) noexcept {
  SpreadTable table{};
  for (size_t bits = 0; bits < 256; ++bits) {
    for (size_t j = 0; j < 8; ++j) {
      table[bits] |= uint64_t{bits >> (7 - j) & 1} << (63 - j * qm);
    }
  }
  return table;
}

// For Q_m = 2, 4, 6, 8.
constexpr SpreadTable kSpread[4] = {make_spread_table(2), make_spread_table(4),
                                    make_spread_table(6), make_spread_table(8)};

void interleave(const uint64_t* e, size_t columns, size_t qm, uint8_t* f) noexcept {
  const SpreadTable& spread = kSpread[qm / 2 - 1];
  for (size_t j = 0; j < columns; j += 8) {
    uint64_t bits = 0;
    for (size_t i = 0; i < qm; ++i) {
      bits |= spread[bits_at(e, i * columns + j) >> 56] >> i;
    }
    for (size_t i = 0; i < qm; ++i) {
      *f++ = static_cast<uint8_t>(bits >> (56 - 8 * i));
    }
  }
}

void deinterleave(const int8_t* f, size_t columns, size_t qm, int8_t* e) noexcept {
  for (size_t i = 0; i < qm; ++i) {
    for (size_t j = 0; j < columns; ++j) {
      *e++ = f[i + j * qm];
    }
  }
}

void add(const int8_t* e, size_t n, int8_t* sum) noexcept {
  for (size_t i = 0; i < n; ++i) {
    sum[i] = static_cast<int8_t>(std::clamp(sum[i] + e[i], -128, 127));
  }
}

}  // namespace

const RateMatchKernels scalar::kRateMatch = {"scalar", interleave, deinterleave, add};

}  // namespace gstack::phy::detail
