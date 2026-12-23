#include <gtest/gtest.h>

#include <algorithm>
#include <complex>
#include <numeric>

#include "tests/common/base/isa.h"

// Files without an extension suffix must not see extension flags (platform.md 5).
#if defined(__AVXVNNI__) || defined(__GFNI__) || defined(__AES__) || defined(__VAES__) || \
    defined(__VPCLMULQDQ__) || defined(__AVX512F__) || defined(__ARM_FEATURE_AES) ||      \
    defined(__ARM_FEATURE_CRYPTO)
#error "an extension flag leaks into the baseline"
#endif
#if !defined(__STRICT_ANSI__) || __cplusplus < 202002L
#error "expected -std=c++20 without GNU extensions"
#endif
#if defined(__FAST_MATH__)
#error "-ffast-math is forbidden (platform.md 6.2)"
#endif

namespace gstack::isa {
namespace {

template <class Out, class In, size_t N>
std::array<Out, N> clamp_all(const std::array<In, N>& in) {
  std::array<Out, N> out{};
  std::transform(in.begin(), in.end(), out.begin(), [](In v) {
    return static_cast<Out>(
        std::clamp<In>(v, std::numeric_limits<Out>::min(), std::numeric_limits<Out>::max()));
  });
  return out;
}

}  // namespace

Product carryless_multiply(uint64_t a, uint64_t b) {
  Product r{0, 0};
  for (unsigned i = 0; i < 64; ++i) {
    if (((b >> i) & 1U) != 0) {
      r.low ^= a << i;
      r.high ^= i == 0 ? 0 : a >> (64 - i);
    }
  }
  return r;
}

std::array<int16_t, 16> saturate(const std::array<int32_t, 16>& in) {
  return clamp_all<int16_t>(in);
}
std::array<int8_t, 32> saturate(const std::array<int16_t, 32>& in) { return clamp_all<int8_t>(in); }
int64_t sum(std::span<const int32_t> in) {
  return std::accumulate(in.begin(), in.end(), int64_t{0});
}

double relative_error(std::span<const cf32, 4> got, bool conjugate) {
  double worst = 0;
  for (size_t i = 0; i < 4; ++i) {
    const std::complex<double> a = kA[i];
    const std::complex<double> b = conjugate ? std::conj(std::complex<double>(kB[i])) : kB[i];
    worst = std::max(worst, std::abs(std::complex<double>(got[i]) - a * b) / std::abs(a * b));
  }
  return worst;
}

TEST(Isa, CarrylessModel) {
  // (x + 1)^2 = x^2 + 1 over GF(2); x^63 * x = x^64.
  EXPECT_EQ(carryless_multiply(3, 3), (Product{5, 0}));
  EXPECT_EQ(carryless_multiply(uint64_t{1} << 63, 2), (Product{0, 1}));
}

TEST(Isa, ScalarComplexProducts) {
  std::array<cf32, 4> product{};
  std::array<cf32, 4> conjugate{};
  for (size_t i = 0; i < 4; ++i) {
    product[i] = cmul(kA[i], kB[i]);
    conjugate[i] = cmul_conj(kA[i], kB[i]);
  }
  EXPECT_LT(relative_error(product, false), 2e-7);
  EXPECT_LT(relative_error(conjugate, true), 2e-7);
}

}  // namespace gstack::isa
