#include "phy/polar/encoder.h"

#include <algorithm>
#include <bit>

#include "phy/polar/tables/ts38212_polar.h"

namespace gstack::phy {
namespace {

constexpr size_t kMinN = 32;

// The sequences Q_0^(N-1) for N = 32, 64, ..., 1024 one after the other, the one for N at N - 32:
// scanning the full table for the indices below N would take most of the time of a DCI.
constexpr auto kSequences = [] {
  std::array<uint16_t, 2 * kMaxPolarN - kMinN> all{};
  size_t size = 0;
  for (size_t n = kMinN; n <= kMaxPolarN; n *= 2) {
    for (const uint16_t index : ts38212::kPolarSequence) {
      if (index < n) {
        all[size++] = index;
      }
    }
  }
  return all;
}();

bool test(const PolarBits& bits, size_t index) noexcept {
  return (bits[index / 64] >> (index % 64) & 1) != 0;
}

void set(PolarBits& bits, size_t index, bool value) noexcept {
  bits[index / 64] |= uint64_t{value} << (index % 64);
}

void set_range(PolarBits& bits, size_t begin, size_t end) noexcept {
  while (begin < end) {
    const size_t offset = begin % 64;
    const size_t count = std::min(64 - offset, end - begin);
    bits[begin / 64] |= ~uint64_t{0} >> (64 - count) << offset;
    begin += count;
  }
}

// The indices J(n) of 5.4.1.1 for begin <= n < end.
void set_sub_blocks(PolarBits& bits, size_t n, size_t begin, size_t end) noexcept {
  const size_t width = n / 32;
  while (begin < end) {
    const size_t offset = begin % width;
    const size_t count = std::min(width - offset, end - begin);
    const size_t at = ts38212::kPolarSubBlockInterleaver[begin / width] * width + offset;
    set_range(bits, at, at + count);
    begin += count;
  }
}

}  // namespace

bool make_polar_code(const PolarParams& params, PolarCode& code) noexcept {
  const size_t k = params.k;
  const size_t e = params.e;
  const size_t chosen_size = k + params.n_pc;
  if (k == 0 || e > kMaxPolarE || chosen_size > e || params.n_max < 5 || params.n_max > 10 ||
      params.n_pc_wm > 1 || params.n_pc_wm > params.n_pc || (params.i_il && k > 164)) {
    return false;
  }
  const auto log2_e = static_cast<unsigned>(std::bit_width(e - 1));  // rounded up
  const bool shorter = 16 * e <= 9 * (size_t{1} << log2_e) && 16 * k < 9 * e;
  const unsigned n1 = shorter ? log2_e - 1 : log2_e;
  const auto n2 = static_cast<unsigned>(std::bit_width(8 * k - 1));
  const size_t n = size_t{1} << std::max(std::min({n1, n2, unsigned{params.n_max}}), 5U);
  if (chosen_size > n) {
    return false;
  }
  code.params = params;
  code.n = static_cast<uint16_t>(n);
  code.info = {};
  code.parity = {};

  PolarBits unusable{};  // Q_F,tmp
  if (e >= n) {
    code.rate_matching = PolarRateMatching::Repetition;
  } else if (16 * k <= 7 * e) {
    code.rate_matching = PolarRateMatching::Puncturing;
    set_sub_blocks(unusable, n, 0, n - e);
    set_range(unusable, 0, 4 * e >= 3 * n ? (3 * n - 2 * e + 3) / 4 : (9 * n - 4 * e + 15) / 16);
  } else {
    code.rate_matching = PolarRateMatching::Shortening;
    set_sub_blocks(unusable, n, e, n);
  }

  // Q_I in descending order of reliability.
  uint16_t chosen[kMaxPolarN];
  const uint16_t* const sequence = &kSequences[n - kMinN];
  size_t size = 0;
  for (size_t i = n; i-- > 0 && size < chosen_size;) {
    const uint16_t index = sequence[i];
    const bool usable = !test(unusable, index);
    chosen[size] = index;
    set(code.info, index, usable);
    size += usable ? 1 : 0;
  }
  if (size < chosen_size) {
    return false;
  }

  for (size_t i = k + params.n_pc_wm; i < chosen_size; ++i) {
    set(code.parity, chosen[i], true);
  }
  if (params.n_pc_wm != 0) {
    // Row j of G_N has 2^popcount(j) ones; the first minimum is the most reliable one.
    const auto by_weight = [](uint16_t a, uint16_t b) noexcept {
      return std::popcount(a) < std::popcount(b);
    };
    set(code.parity, *std::min_element(chosen, chosen + params.k, by_weight), true);
  }
  return true;
}

void polar_transform(PolarBits& x, size_t n) noexcept {
  constexpr uint64_t kFirstHalf[6] = {0x5555555555555555, 0x3333333333333333, 0x0F0F0F0F0F0F0F0F,
                                      0x00FF00FF00FF00FF, 0x0000FFFF0000FFFF, 0x00000000FFFFFFFF};
  const size_t words = (n + 63) / 64;
  for (size_t w = 0; w < words; ++w) {
    uint64_t value = x[w];
    for (unsigned stage = 0; stage < 6; ++stage) {
      value ^= value >> (1U << stage) & kFirstHalf[stage];
    }
    x[w] = value;
  }
  for (size_t half = 1; half < words; half *= 2) {
    for (size_t first = 0; first < words; first += 2 * half) {
      for (size_t w = first; w < first + half; ++w) {
        x[w] ^= x[w + half];
      }
    }
  }
}

void polar_input_interleaver(size_t k, std::array<uint8_t, 164>& pattern) noexcept {
  const size_t skipped = pattern.size() - k;
  size_t size = 0;
  for (const uint8_t index : ts38212::kPolarInputInterleaver) {
    if (index >= skipped) {
      pattern[size++] = static_cast<uint8_t>(index - skipped);
    }
  }
}

void polar_encode(const PolarCode& code, const uint8_t* c, PolarBits& d) noexcept {
  std::array<uint8_t, 164> pattern{};
  if (code.params.i_il) {
    polar_input_interleaver(code.params.k, pattern);
  }
  d = {};
  // y_0 of 5.3.1.2 holds the sum of the information bits at the indices n - 5, n - 10, ...: one sum
  // per remainder of n modulo 5 replaces the shift register.
  uint32_t sums[5] = {};
  size_t k = 0;
  for (size_t w = 0; w < d.size(); ++w) {
    uint64_t value = 0;
    for (uint64_t rest = code.info[w]; rest != 0; rest &= rest - 1) {
      const auto bit = static_cast<unsigned>(std::countr_zero(rest));
      uint32_t& sum = sums[(w * 64 + bit) % 5];
      uint32_t u = sum;
      if ((code.parity[w] >> bit & 1) == 0) {
        const size_t source = code.params.i_il ? pattern[k] : k;
        u = uint32_t{c[source / 8]} >> (7 - source % 8) & 1;
        sum ^= u;
        ++k;
      }
      value |= uint64_t{u} << bit;
    }
    d[w] = value;
  }
  polar_transform(d, code.n);
}

}  // namespace gstack::phy
