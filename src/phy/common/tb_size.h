#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>

#include "common/rt/rt_path.h"

// The TB size that L1 expects for a new TB, in DL and UL (phy.md 2.3). L2 has a calculation of its
// own; the two check each other, so neither uses the other one.
namespace gstack::phy {

// N'_RE counts for at most so many REs per PRB, TS 38.214 V17.16.0 5.1.3.2, step 1, and 6.1.4.2.
inline constexpr uint32_t kMaxTbsRePerPrb = 156;

namespace detail {

// TS 38.214 V17.16.0 Table 5.1.3.2-1.
inline constexpr std::array<uint16_t, 93> kSmallTbs = {
    24,   32,   40,   48,   56,   64,   72,   80,   88,   96,   104,  112,  120,  128,  136,  144,
    152,  160,  168,  176,  184,  192,  208,  224,  240,  256,  272,  288,  304,  320,  336,  352,
    368,  384,  408,  432,  456,  480,  504,  528,  552,  576,  608,  640,  672,  704,  736,  768,
    808,  848,  888,  928,  984,  1032, 1064, 1128, 1160, 1192, 1224, 1256, 1288, 1320, 1352, 1416,
    1480, 1544, 1608, 1672, 1736, 1800, 1864, 1928, 2024, 2088, 2152, 2216, 2280, 2408, 2472, 2536,
    2600, 2664, 2728, 2792, 2856, 2976, 3104, 3240, 3368, 3496, 3624, 3752, 3824};

}  // namespace detail

// Bits of the TB for one layer and an MCS with a code rate, TS 38.214 V17.16.0 5.1.3.2, steps 2 to
// 4, which 6.1.4.2 takes over for PUSCH. n_re: N_RE, not 0. tb_scaling: PdschPdu.tb_scaling, which
// stands for S = 1, 1/2, 1/4; PUSCH has none.
[[nodiscard]] GSTACK_RT constexpr uint32_t expected_tb_bits(uint32_t n_re,
                                                            uint32_t code_rate_x10240,
                                                            uint32_t qam_order,
                                                            uint32_t tb_scaling = 0) noexcept {
  // N_info = info / unit, without rounding.
  const uint64_t unit = uint64_t{10240} << tb_scaling;
  const uint64_t info = uint64_t{n_re} * code_rate_x10240 * qam_order;
  const auto log2_floor = [](uint64_t x) noexcept { return 63 - std::countl_zero(x); };

  if (info <= 3824 * unit) {
    const uint64_t whole = info / unit;
    const int n = std::max(3, log2_floor(whole) - 6);
    const uint64_t quantized = std::max<uint64_t>(24, whole >> n << n);
    uint32_t size = detail::kSmallTbs.back();
    for (const uint16_t candidate : detail::kSmallTbs) {
      if (candidate >= quantized) {
        size = candidate;
        break;
      }
    }
    return size;
  }

  const uint64_t rest = info - 24 * unit;
  const int n = log2_floor(rest / unit) - 5;
  const uint64_t step = unit << n;
  const uint64_t quantized = std::max<uint64_t>(3840, (2 * rest + step) / (2 * step) << n);
  const auto ceil_div = [](uint64_t a, uint64_t b) noexcept { return (a + b - 1) / b; };
  uint64_t blocks = 1;  // C
  if (4 * uint64_t{code_rate_x10240} <= 10240) {
    blocks = ceil_div(quantized + 24, 3816);
  } else if (quantized > 8424) {
    blocks = ceil_div(quantized + 24, 8424);
  }
  return static_cast<uint32_t>(8 * blocks * ceil_div(quantized + 24, 8 * blocks) - 24);
}

}  // namespace gstack::phy
