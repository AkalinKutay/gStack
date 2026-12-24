#include "phy/polar/short_block.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdlib>

#include "common/simd/cpu.h"
#include "phy/polar/short_block_kernels.h"
#include "phy/polar/short_block_table.h"

namespace gstack::phy {
namespace {

using ts38212::kSmallBlockBasis;

// M_(row, first) + 2 M_(row, first + 1) + ..., five columns.
constexpr uint32_t five_columns(size_t row, size_t first) noexcept {
  uint32_t value = 0;
  for (size_t i = 0; i < 5; ++i) {
    value |= (uint32_t{kSmallBlockBasis[row]} >> (10 - first - i) & 1) << i;
  }
  return value;
}

// Where ShortBlockInput holds the LLR of d_i.
constexpr auto kPosition = [] {
  std::array<uint8_t, 32> position{};
  for (size_t i = 0; i < 32; ++i) {
    position[i] = static_cast<uint8_t>(five_columns(i, 1));
  }
  return position;
}();
static_assert([] {
  uint32_t seen = 0;
  for (const uint8_t position : kPosition) {
    seen |= uint32_t{1} << position;
  }
  return seen == 0xFFFFFFFF;
}());

// The k low bits of value in reverse order.
uint32_t reverse_bits(uint32_t value, size_t k) noexcept {
  uint32_t reversed = 0;
  for (size_t i = 0; i < k; ++i) {
    reversed |= (value >> i & 1) << (k - 1 - i);
  }
  return reversed;
}

}  // namespace

namespace detail {
namespace {

constexpr ShortBlockSigns make_signs() noexcept {
  ShortBlockSigns signs{};
  for (uint32_t mask = 0; mask < 32; ++mask) {
    for (size_t i = 0; i < 32; ++i) {
      const bool one = std::popcount(five_columns(i, 6) & mask) % 2 != 0;
      signs[mask][kPosition[i]] = one ? -1 : 1;
    }
  }
  return signs;
}

}  // namespace

alignas(kCacheLine) constexpr ShortBlockSigns kShortBlockSigns = make_signs();

namespace {

struct KernelList {
  std::array<const ShortBlockKernels*, 2> table{};
  size_t size = 0;
};

const KernelList& runnable() noexcept {
  static const KernelList list = [] {
    KernelList kernels;
    kernels.table[kernels.size++] = &scalar::kShortBlock;
#if GSTACK_HAVE_AVX2
    if (simd::cpu().avx2) {
      kernels.table[kernels.size++] = &avx2::kShortBlock;
    }
#endif
    return kernels;
  }();
  return list;
}

// Chosen before main(): the first call on a real-time thread must not read the environment.
const ShortBlockKernels& kernels() noexcept {
  static const ShortBlockKernels& chosen = *runnable().table[runnable().size - 1];
  return chosen;
}
[[maybe_unused]] const ShortBlockKernels& at_startup = kernels();

}  // namespace

std::span<const ShortBlockKernels* const> runnable_short_block_kernels() noexcept {
  return std::span(runnable().table).first(runnable().size);
}

ShortBlockResult short_block_decode(const ShortBlockKernels& kernels, std::span<const int8_t> llr,
                                    size_t k) noexcept {
  std::array<int32_t, 32> sums{};
  // Whole codewords first: the compiler turns only a loop of fixed length into vectors.
  size_t done = 0;
  for (; done + 32 <= llr.size(); done += 32) {
    for (size_t i = 0; i < 32; ++i) {
      sums[i] += llr[done + i];
    }
  }
  for (size_t i = done; i < llr.size(); ++i) {
    sums[i - done] += llr[i];
  }
  int32_t largest = 0;
  for (const int32_t sum : sums) {
    largest = std::max(largest, std::abs(sum));
  }
  int32_t divisor = 1;
  while (largest / divisor > 1023) {
    divisor *= 2;
  }
  ShortBlockInput input;
  int32_t energy = 0;
  for (size_t i = 0; i < 32; ++i) {
    const int32_t value = sums[i] / divisor;
    input.llr[kPosition[i]] = static_cast<int16_t>(value);
    energy += value * value;
  }
  if (energy == 0) {
    return {.c = 0, .correlation = 0};
  }
  const uint32_t n_masks = k > 6 ? 1U << (k - 6) : 1U;
  const uint32_t n_walsh = k > 6 ? 32U : 1U << (k - 1);
  const ShortBlockPeak peak = kernels.find_peak(input, n_masks, n_walsh);
  const uint32_t c = (peak.value < 0 ? 1U : 0U) | peak.walsh << 1 | peak.mask << 6;
  return {.c = reverse_bits(c, k),
          .correlation = static_cast<float>(std::abs(peak.value)) /
                         std::sqrt(32.0F * static_cast<float>(energy))};
}

}  // namespace detail

size_t encode_one_or_two_bits(uint32_t c, size_t k, size_t qm, uint8_t* d) noexcept {
  const size_t symbols = k == 1 ? 1 : 3;
  std::fill_n(d, symbols * qm, kPlaceholderX);
  if (k == 1) {
    d[0] = static_cast<uint8_t>(c);
    if (qm > 1) {
      d[1] = kPlaceholderY;
    }
    return qm;
  }
  const uint8_t values[3] = {static_cast<uint8_t>(c >> 1), static_cast<uint8_t>(c & 1),
                             static_cast<uint8_t>((c >> 1) ^ (c & 1))};
  const size_t per_symbol = std::min<size_t>(qm, 2);
  size_t next = 0;
  for (size_t symbol = 0; symbol < symbols; ++symbol) {
    for (size_t i = 0; i < per_symbol; ++i) {
      d[symbol * qm + i] = values[next++ % 3];
    }
  }
  return symbols * qm;
}

void short_block_encode(uint32_t c, size_t k, size_t e, uint8_t* f) noexcept {
  const uint32_t columns = c << (kMaxShortBlockBits - k);
  std::fill_n(f, (e + 7) / 8, uint8_t{0});
  for (size_t i = 0; i < e; ++i) {
    const uint32_t bit = std::popcount(kSmallBlockBasis[i % 32] & columns) % 2 != 0 ? 1 : 0;
    f[i / 8] = static_cast<uint8_t>(f[i / 8] | bit << (7 - i % 8));
  }
}

ShortBlockResult decode_one_or_two_bits(std::span<const int8_t> llr, size_t k, size_t qm) noexcept {
  const size_t symbols = k == 1 ? 1 : 3;
  const size_t per_symbol = std::min<size_t>(qm, 2);
  int32_t sums[3] = {};
  int64_t energy = 0;
  size_t used = 0;
  for (size_t symbol = 0; symbol * qm < llr.size(); ++symbol) {
    for (size_t i = 0; i < per_symbol && symbol * qm + i < llr.size(); ++i) {
      const size_t at = symbol * qm + i;
      sums[used++ % symbols] += llr[at];
      energy += int64_t{llr[at]} * llr[at];
    }
  }
  if (energy == 0) {
    return {.c = 0, .correlation = 0};
  }
  uint32_t c = sums[0] < 0 ? 1U : 0U;
  int32_t correlation = std::abs(sums[0]);
  if (k == 2) {
    // The codewords of c_0 c_1 = 00, 01, 10, 11 with c_2 = c_0 + c_1. Their correlations add up to
    // 0, so the largest one is not negative.
    const int32_t correlations[4] = {sums[0] + sums[1] + sums[2], sums[0] - sums[1] - sums[2],
                                     sums[1] - sums[0] - sums[2], sums[2] - sums[0] - sums[1]};
    const int32_t* const best = std::max_element(correlations, correlations + 4);
    c = static_cast<uint32_t>(best - correlations);
    correlation = *best;
  }
  return {.c = c,
          .correlation = static_cast<float>(correlation) /
                         std::sqrt(static_cast<float>(used) * static_cast<float>(energy))};
}

ShortBlockResult short_block_decode(std::span<const int8_t> llr, size_t k) noexcept {
  return detail::short_block_decode(detail::kernels(), llr, k);
}

}  // namespace gstack::phy
