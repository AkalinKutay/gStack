// Every kernel path this CPU runs, against the definition in double precision.

#include "phy/uplink/prach_kernels.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdlib>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include "common/arch/arch.h"
#include "common/rt/guard.h"
#include "tests/common/rt_guard/require.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::phy {

namespace detail {
void PrintTo(const PrachKernels* kernels, std::ostream* out) { *out << kernels->name; }
}  // namespace detail

namespace {

using detail::PrachKernels;
using cf64 = std::complex<double>;

constexpr size_t kLengths[] = {0,  1,  2,  3,  4,  5,  6,  7,  8,  9,  10,  11,  12,   13,
                               14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 139, 512, 1'536};
constexpr size_t kMargin = 8;  // elements behind the output that must not change

class PrachKernelPath : public testing::TestWithParam<const PrachKernels*> {};
constexpr const auto path_name = [](const auto& info) { return std::string(info.param->name); };
INSTANTIATE_TEST_SUITE_P(Phy, PrachKernelPath, testing::ValuesIn(detail::runnable_prach_kernels()),
                         path_name);

// The detector must not run on the slow path unnoticed.
TEST(PrachKernelSelection, FastestPathUnlessScalarIsRequested) {
  const char* mode = std::getenv("GSTACK_SIMD");  // NOLINT(concurrency-mt-unsafe)
  const bool scalar = mode != nullptr && std::string_view(mode) == "scalar";
  EXPECT_STREQ(detail::prach_kernels().name,
               !scalar && arch::cpu_features().avx2 ? "avx2" : "scalar");
}

// The arrays start `offset` elements behind a cache line and are exactly as long as needed, so that
// ASan sees every access beyond them.
template <class T>
AlignedVector<T> shifted(const std::vector<T>& values, size_t offset) {
  AlignedVector<T> moved(offset);
  moved.insert(moved.end(), values.begin(), values.end());
  return moved;
}

std::vector<cf32> random_samples(std::mt19937_64& random, size_t n) {
  std::normal_distribution<float> normal;
  std::vector<cf32> samples(n);
  std::ranges::generate(samples, [&] {
    const float re = normal(random);
    return cf32{re, normal(random)};
  });
  return samples;
}

// The 12 windows of a B4 preamble on top of each other, the largest values included.
TEST_P(PrachKernelPath, AddSamplesIsExact) {
  std::mt19937_64 random(1);
  constexpr cf32 kUntouched{0.5F, -0.5F};
  for (const size_t n : kLengths) {
    for (size_t offset = 0; offset < 8; ++offset) {
      std::vector<cf32> sum(offset, kUntouched);
      sum.resize(offset + n);
      sum.insert(sum.end(), kMargin, kUntouched);
      std::vector<std::array<int64_t, 2>> expected(n);
      for (int window = 0; window < 12; ++window) {
        std::vector<cs16> in(n);
        for (size_t i = 0; i < n; ++i) {
          in[i] = i == 0 ? cs16{-32'768, 32'767}
                         : cs16{static_cast<int16_t>(random()), static_cast<int16_t>(random())};
          expected[i][0] += in[i].i;
          expected[i][1] += in[i].q;
        }
        const AlignedVector<cs16> input = shifted(in, 7 - offset);
        const rt::RtScope scope;
        GetParam()->add_samples(input.data() + (7 - offset), sum.data() + offset, n);
      }
      for (size_t i = 0; i < n; ++i) {
        ASSERT_EQ(sum[offset + i],
                  (cf32{static_cast<float>(expected[i][0]), static_cast<float>(expected[i][1])}))
            << n << " element " << i;
      }
      ASSERT_EQ(std::ranges::count(sum, kUntouched), static_cast<ptrdiff_t>(offset + kMargin));
    }
  }
}

TEST_P(PrachKernelPath, MultiplyIsTheComplexProduct) {
  std::mt19937_64 random(2);
  constexpr cf32 kUntouched{70, -70};
  for (const size_t n : kLengths) {
    const std::vector<cf32> a = random_samples(random, n);
    const std::vector<cf32> b = random_samples(random, n);
    for (size_t offset = 0; offset < 4; ++offset) {
      const AlignedVector<cf32> first = shifted(a, offset);
      const AlignedVector<cf32> second = shifted(b, 3 - offset);
      std::vector<cf32> out(offset + n + kMargin, kUntouched);
      {
        const rt::RtScope scope;
        GetParam()->multiply(first.data() + offset, second.data() + (3 - offset),
                             out.data() + offset, n);
      }
      for (size_t i = 0; i < n; ++i) {
        const cf64 expected = cf64(a[i]) * cf64(b[i]);
        // Two products and a sum, each rounded to 2^-24 of the factors.
        ASSERT_LE(std::abs(cf64(out[offset + i]) - expected),
                  2e-7 * std::abs(cf64(a[i])) * std::abs(cf64(b[i])))
            << n << " element " << i;
      }
      ASSERT_EQ(std::ranges::count(out, kUntouched), static_cast<ptrdiff_t>(offset + kMargin));
    }
  }
}

TEST_P(PrachKernelPath, AddPowerAddsAndFindsTheLargest) {
  std::mt19937_64 random(3);
  std::uniform_real_distribution<float> start(0, 4);
  constexpr float kUntouched = -1;
  for (const size_t n : kLengths) {
    const std::vector<cf32> in = random_samples(random, n);
    std::vector<float> before(n);
    std::ranges::generate(before, [&] { return start(random); });
    // The largest value at every place once.
    for (size_t largest = 0; largest < std::max<size_t>(n, 1); ++largest) {
      const size_t offset = largest % 8;
      std::vector<float> sum(offset, kUntouched);
      sum.insert(sum.end(), before.begin(), before.end());
      sum.insert(sum.end(), kMargin, kUntouched);
      if (n > 0) {
        sum.at(offset + largest) = 100;
      }
      const std::vector<float> old = sum;
      const AlignedVector<cf32> input = shifted(in, offset % 4);
      float reported = kUntouched;
      {
        const rt::RtScope scope;
        reported = GetParam()->add_power(input.data() + offset % 4, sum.data() + offset, n);
      }
      double expected_largest = 0;
      for (size_t i = 0; i < n; ++i) {
        const double expected = static_cast<double>(old[offset + i]) + std::norm(cf64(in[i]));
        expected_largest = std::max(expected_largest, expected);
        ASSERT_NEAR(sum[offset + i], expected, 3e-7 * expected) << n << " element " << i;
      }
      ASSERT_EQ(reported, n == 0 ? 0 : *std::max_element(sum.begin(), sum.end()));
      ASSERT_NEAR(reported, expected_largest, 3e-7 * expected_largest);
      ASSERT_EQ(std::ranges::count(sum, kUntouched), static_cast<ptrdiff_t>(offset + kMargin));
    }
  }
}

}  // namespace
}  // namespace gstack::phy
