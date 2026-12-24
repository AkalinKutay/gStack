#include "phy/sequences/low_papr.h"

#include <array>
#include <numbers>

#include "phy/sequences/tables/ts38211_low_papr.h"
#include "phy/sequences/zadoff_chu.h"

namespace gstack::phy {
namespace {

// exp(j 2 pi k / 24): multiples of pi / 4 from the tables plus multiples of pi / 6 from the shift.
constexpr std::array<cf32, 24> kUnitCircle = [] {
  const auto cosine = [](size_t k) {
    constexpr double kSqrt2 = std::numbers::sqrt2;
    constexpr double kSqrt3 = std::numbers::sqrt3;
    constexpr double kQuarter[7] = {1,   kSqrt2 * (kSqrt3 + 1) / 4, kSqrt3 / 2, kSqrt2 / 2,
                                    0.5, kSqrt2 * (kSqrt3 - 1) / 4, 0};
    k %= 24;
    k = k > 12 ? 24 - k : k;
    return static_cast<float>(k > 6 ? -kQuarter[12 - k] : kQuarter[k]);
  };
  std::array<cf32, 24> circle{};
  for (size_t k = 0; k < circle.size(); ++k) {
    circle[k] = {cosine(k), cosine(k + 18)};
  }
  return circle;
}();

// exp(j phase pi / 4) times exp(j 2 pi step / 12), phase >= -3.
cf32 element(int8_t phase, size_t step) noexcept {
  return kUnitCircle[(static_cast<size_t>(24 + 3 * phase) + 2 * step) % kUnitCircle.size()];
}

template <size_t kLength>
void from_table(const int8_t (&phases)[kLength], std::span<cf32> out) noexcept {
  for (size_t n = 0; n < kLength; ++n) {
    out[n] = element(phases[n], 0);
  }
}

uint32_t largest_prime_below(uint32_t limit) noexcept {
  const auto is_prime = [](uint32_t n) {
    for (uint32_t d = 2; d * d <= n; ++d) {
      if (n % d == 0) {
        return false;
      }
    }
    return true;
  };
  uint32_t n = limit - 1;
  while (!is_prime(n)) {
    --n;
  }
  return n;
}

}  // namespace

void low_papr_base(uint32_t u, uint32_t v, std::span<cf32> out) noexcept {
  const auto length = static_cast<uint32_t>(out.size());
  GSTACK_ASSERT(u < kLowPaprGroups && v <= (length >= 72 ? 1U : 0U));
  switch (length) {
    case 6:
      return from_table(ts38211::kLowPaprPhase6[u], out);
    case 12:
      return from_table(ts38211::kLowPaprPhase12[u], out);
    case 18:
      return from_table(ts38211::kLowPaprPhase18[u], out);
    case 24:
      return from_table(ts38211::kLowPaprPhase24[u], out);
    case 30:
      for (uint32_t n = 0; n < length; ++n) {
        out[n] = zadoff_chu(u + 1, n + 1, 31);
      }
      return;
    default:
      break;
  }
  GSTACK_ASSERT(length >= 36);
  const uint32_t n_zc = largest_prime_below(length);
  // q_bar = N_ZC (u + 1) / 31; q = floor(q_bar + 1/2) + v (-1)^floor(2 q_bar)
  const uint32_t twice = 2 * n_zc * (u + 1);
  uint32_t q = (twice + 31) / 62;
  if (v == 1) {
    q = twice / 31 % 2 == 0 ? q + 1 : q - 1;
  }
  for (uint32_t n = 0; n < length; ++n) {
    out[n] = zadoff_chu(q, n % n_zc, n_zc);
  }
}

void low_papr_rb(uint32_t u, uint32_t shift, std::span<cf32, 12> out) noexcept {
  GSTACK_ASSERT(u < kLowPaprGroups && shift < 12);
  for (size_t n = 0; n < out.size(); ++n) {
    out[n] = element(ts38211::kLowPaprPhase12[u][n], shift * n);
  }
}

}  // namespace gstack::phy
