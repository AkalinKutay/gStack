// map() on every path this CPU runs: against the reference vectors of tests/reference and against
// the formulas of TS 38.211 typed in again. The calls run inside an RtScope.

#include "phy/modulation/mapper.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <complex>
#include <cstdint>
#include <initializer_list>
#include <random>
#include <span>
#include <string>
#include <vector>

#include "common/rt/guard.h"
#include "common/simd/cpu.h"
#include "phy/modulation/mapper_kernels.h"
#include "tests/common/rt_guard/require.h"
#include "tests/phy/modulation/modulation_test_util.h"
#include "tests/vectors/io/vector_file.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::phy {

namespace detail {
void PrintTo(const MapperKernels* kernels, std::ostream* out) { *out << kernels->name; }
}  // namespace detail

namespace {

using detail::MapperKernels;
using test::kOrders;

// Relative error of a correctly rounded float and of a product of two of them.
constexpr double kRounded = 6.0e-8;
constexpr double kProduct = 1.8e-7;

class MapperPath : public testing::TestWithParam<const MapperKernels*> {
 protected:
  std::vector<cf32> run(uint8_t qam_order, const std::vector<uint8_t>& packed, size_t first,
                        float amplitude, size_t n) const {
    // Elements around the result that must not change.
    const cf32 untouched(-7, 7);
    std::vector<cf32> symbols(n + 2, untouched);
    {
      const rt::RtScope scope;
      detail::map(*GetParam(), qam_order, packed.data(), first, amplitude,
                  std::span(symbols).subspan(1, n));
    }
    EXPECT_EQ(symbols.front(), untouched);
    EXPECT_EQ(symbols.back(), untouched);
    return {symbols.begin() + 1, symbols.end() - 1};
  }
};
constexpr const auto path_name = [](const auto& info) { return std::string(info.param->name); };
INSTANTIATE_TEST_SUITE_P(Phy, MapperPath, testing::ValuesIn(detail::runnable_mapper_kernels()),
                         path_name);

void expect_near(cf32 actual, std::complex<double> expected, double relative_error) {
  EXPECT_NEAR(actual.real(), expected.real(), relative_error * std::abs(expected.real()));
  EXPECT_NEAR(actual.imag(), expected.imag(), relative_error * std::abs(expected.imag()));
}

TEST_P(MapperPath, ReferenceVectors) {
  const auto file = vectors::VectorFile::open("ofdm/modulation.vec");
  size_t checked = 0;
  for (const auto& c : file.cases()) {
    const auto order = static_cast<uint8_t>(c["qm"].integer());
    if (order == 1 || c.find("bits") == nullptr) {
      continue;  // BPSK is not a modulation of the shared channels here
    }
    SCOPED_TRACE(std::string(c.name()));
    const auto expected = c["symbols"].array<cf32>();
    const std::vector<uint8_t> packed = test::pack(c["bits"].unpack_bits());
    const std::vector<cf32> symbols = run(order, packed, 0, 1, expected.size());
    for (size_t i = 0; i < expected.size(); ++i) {
      expect_near(symbols[i], std::complex<double>(expected[i]), kRounded);
    }
    ++checked;
  }
  EXPECT_EQ(checked, 4 * 9);
}

TEST_P(MapperPath, EveryLabelOfTheReferenceConstellations) {
  const auto file = vectors::VectorFile::open("ofdm/modulation.vec");
  for (const uint8_t order : kOrders) {
    const auto& c = file["qm" + std::to_string(order) + "/constellation"];
    const auto expected = c["constellation"].array<cf32>();
    ASSERT_EQ(expected.size(), size_t{1} << order);
    test::Bits bits;
    for (size_t label = 0; label < expected.size(); ++label) {
      for (size_t k = 0; k < order; ++k) {
        bits.push_back(static_cast<uint8_t>(label >> (order - 1 - k) & 1));
      }
    }
    const std::vector<cf32> symbols = run(order, test::pack(bits), 0, 1, expected.size());
    for (size_t label = 0; label < expected.size(); ++label) {
      SCOPED_TRACE(label);
      expect_near(symbols[label], std::complex<double>(expected[label]), kRounded);
    }
  }
}

// Every length and start around the block sizes, on a buffer that ends with the last bit.
TEST_P(MapperPath, EveryLengthAndStart) {
  std::mt19937_64 random(3);
  constexpr float kAmplitude = 1.4125F;
  for (const uint8_t order : kOrders) {
    for (size_t n = 0; n <= 35; ++n) {
      for (size_t first = 0; first <= 17; ++first) {
        const test::Bits bits = test::random_bits(random, order * (first + n));
        const std::vector<cf32> symbols = run(order, test::pack(bits), first, kAmplitude, n);
        for (size_t i = 0; i < n; ++i) {
          const std::complex<double> d =
              test::modulate(std::span(bits).subspan(order * (first + i), order));
          SCOPED_TRACE(testing::Message() << "Q_m " << int{order} << " n " << n << " first "
                                          << first << " symbol " << i);
          expect_near(symbols[i], static_cast<double>(kAmplitude) * d, kProduct);
        }
        if (HasFailure()) {
          return;
        }
      }
    }
  }
}

// A run may start anywhere in a long codeword and gives the same symbols as one call for all.
TEST_P(MapperPath, RunsJoin) {
  std::mt19937_64 random(5);
  for (const uint8_t order : kOrders) {
    constexpr size_t kSymbols = 1272;
    const std::vector<uint8_t> packed = test::pack(test::random_bits(random, order * kSymbols));
    const std::vector<cf32> whole = run(order, packed, 0, 0.7F, kSymbols);
    for (size_t first = 0; first < kSymbols;) {
      const size_t n = std::min<size_t>(random() % 40, kSymbols - first);
      const std::vector<cf32> part = run(order, packed, first, 0.7F, n);
      EXPECT_TRUE(
          std::equal(part.begin(), part.end(), whole.begin() + static_cast<ptrdiff_t>(first)));
      first += n;
    }
  }
}

TEST_P(MapperPath, EqualsScalarPath) {
  std::mt19937_64 random(7);
  for (const uint8_t order : kOrders) {
    for (const float amplitude : {1.0F, 0.123456F, 3.9810717F}) {
      const std::vector<uint8_t> packed =
          test::pack(test::random_bits(random, size_t{5000} * order));
      std::vector<cf32> expected(5000);
      detail::map(*detail::runnable_mapper_kernels()[0], order, packed.data(), 0, amplitude,
                  expected);
      EXPECT_EQ(run(order, packed, 0, amplitude, 5000), expected);
    }
  }
}

// All paths give the same result, so a fall back to the scalar one would only show in the run time.
TEST(Mapper, UsesTheFastestPath) {
  std::mt19937_64 random(9);
  const MapperKernels* last = detail::runnable_mapper_kernels().back();
  EXPECT_EQ(&detail::mapper_kernels(), last);
  if (simd::cpu().avx2) {
    EXPECT_STREQ(last->name, "avx2");
  }
  const std::vector<uint8_t> packed = test::pack(test::random_bits(random, 600));
  std::vector<cf32> expected(100);
  std::vector<cf32> symbols(100);
  detail::map(*last, 6, packed.data(), 0, 2, expected);
  {
    const rt::RtScope scope;
    map(6, packed.data(), 0, 2, symbols);
  }
  EXPECT_EQ(symbols, expected);
}

TEST(MapperDeathTest, RejectsOtherOrders) {
  const uint8_t bits[2] = {};
  cf32 symbol;
  for (const uint8_t order : std::initializer_list<uint8_t>{0, 1, 3, 10}) {
    EXPECT_DEATH(map(order, bits, 0, 1, {&symbol, 1}), "is_qam_order");
  }
}

}  // namespace
}  // namespace gstack::phy
