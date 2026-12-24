// Every kernel path this CPU runs, against the definition in double precision.

#include "phy/ofdm/kernels.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <random>
#include <string>
#include <vector>

#include "common/rt/guard.h"
#include "tests/common/rt_guard/require.h"
#include "tests/phy/ofdm/ofdm_test_util.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::phy {

namespace detail {
void PrintTo(const OfdmKernels* kernels, std::ostream* out) { *out << kernels->name; }
}  // namespace detail

namespace {

using detail::OfdmKernels;

constexpr size_t kLengths[] = {0,  1,  2,  3,  4,  5,  6,  7,  8,  9,  10,  11,  12,  13,  14,  15,
                               16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 306, 636, 663, 741, 1536};
constexpr size_t kMargin = 8;  // elements around the output that must not change
constexpr float kInfinity = std::numeric_limits<float>::infinity();

class OfdmKernelPath : public testing::TestWithParam<const OfdmKernels*> {};
constexpr const auto path_name = [](const auto& info) { return std::string(info.param->name); };
INSTANTIATE_TEST_SUITE_P(Phy, OfdmKernelPath, testing::ValuesIn(detail::runnable_ofdm_kernels()),
                         path_name);

std::vector<cf32> random_samples(std::mt19937_64& random, size_t n, float amplitude) {
  std::normal_distribution<float> normal(0, amplitude);
  std::vector<cf32> samples(n);
  std::generate(samples.begin(), samples.end(), [&] {
    return cf32{normal(random), normal(random)};
  });
  return samples;
}

// Calls run(in, out, n) with every start of both arrays inside a vector and checks the margins.
template <class In, class Out, class Run, class Check>
void for_every_position(const std::vector<In>& input, Out untouched, const Run& run,
                        const Check& check) {
  for (const size_t n : kLengths) {
    for (size_t offset = 0; offset < 8; ++offset) {
      // Exactly as long as needed, so that ASan sees every read beyond it.
      std::vector<In> in(offset);
      in.insert(in.end(), input.begin(), input.begin() + static_cast<ptrdiff_t>(n));
      const size_t begin = kMargin + 7 - offset;
      std::vector<Out> out(begin + n + kMargin, untouched);
      {
        const rt::RtScope scope;
        run(in.data() + offset, out.data() + begin, n);
      }
      for (size_t i = 0; i < out.size(); ++i) {
        if (i < begin || i >= begin + n) {
          ASSERT_EQ(out[i], untouched) << "length " << n << " offset " << offset;
        } else {
          ASSERT_NO_FATAL_FAILURE(check(i - begin, out[i])) << "length " << n;
        }
      }
    }
  }
}

TEST_P(OfdmKernelPath, ScaleMultipliesByAComplexFactor) {
  std::mt19937_64 random(1);
  const std::vector<cf32> in = random_samples(random, 1536, 1);
  const cf32 factor{0.75F, -1.25F};
  for_every_position(
      in, cf32{7, 7},
      [&](const cf32* from, cf32* to, size_t n) { GetParam()->scale(from, factor, to, n); },
      [&](size_t i, cf32 out) {
        const cf64 expected = cf64(in[i]) * cf64(factor);
        // Three roundings of single precision, 2^-24 each, of values up to |in| * |factor|.
        ASSERT_LE(std::abs(cf64(out) - expected), 4 * 0x1p-24 * std::abs(expected)) << i;
      });
}

TEST_P(OfdmKernelPath, ToFloatIsExactForEveryValue) {
  std::vector<cs16> in(65'536);
  for (size_t i = 0; i < in.size(); ++i) {
    in[i] = {static_cast<int16_t>(i), static_cast<int16_t>(40'503 * i + 11)};
  }
  std::vector<cf32> out(in.size());
  GetParam()->to_float(in.data(), out.data(), in.size());
  for (size_t i = 0; i < in.size(); ++i) {
    ASSERT_EQ(cf64(out[i]), to_cf64(in[i])) << i;
  }
  for_every_position(
      in, cf32{0.5F, 0.5F},
      [&](const cs16* from, cf32* to, size_t n) { GetParam()->to_float(from, to, n); },
      [&](size_t i, cf32 value) { ASSERT_EQ(cf64(value), to_cf64(in[i])) << i; });
}

TEST_P(OfdmKernelPath, ToInt16RoundsAndCountsLimitedSamples) {
  std::mt19937_64 random(2);
  // A sixth of the parts exceeds the range.
  const std::vector<cf32> in = random_samples(random, 1536, 24'000);
  std::vector<uint32_t> clipped(in.size() + 1);  // before element i
  for (size_t i = 0; i < in.size(); ++i) {
    const auto outside = [](float x) { return x > 32'767 || x < -32'768; };
    clipped[i + 1] = clipped[i] + (outside(in[i].real()) || outside(in[i].imag()) ? 1 : 0);
  }
  for_every_position(
      in, cs16{99, -99},
      [&](const cf32* from, cs16* to, size_t n) {
        const uint32_t count = GetParam()->to_int16(from, to, n);
        const rt::RtExemption message;
        ASSERT_EQ(count, clipped[n]) << n;
      },
      [&](size_t i, cs16 out) { ASSERT_EQ(out, quantize(in[i])) << i; });
}

TEST_P(OfdmKernelPath, ToInt16AtTheEdges) {
  struct Edge {
    float in;
    int16_t out;
    bool clipped;
  };
  constexpr Edge kEdges[] = {
      {0.5F, 0, false},
      {1.5F, 2, false},
      {2.5F, 2, false},
      {-0.5F, 0, false},
      {-1.5F, -2, false},
      {-2.5F, -2, false},
      {32'766.5F, 32'766, false},
      {32'767, 32'767, false},
      {32'767.004F, 32'767, true},
      {32'768, 32'767, true},
      {-32'767.5F, -32'768, false},
      {-32'768, -32'768, false},
      {-32'768.004F, -32'768, true},
      {3e9F, 32'767, true},
      {-3e9F, -32'768, true},
      {1e38F, 32'767, true},
      {kInfinity, 32'767, true},
      {-kInfinity, -32'768, true},
      {std::numeric_limits<float>::quiet_NaN(), 32'767, true},
  };
  for (const Edge& edge : kEdges) {
    for (size_t n = 1; n <= 17; ++n) {
      for (size_t at = 0; at < n; ++at) {
        for (const bool imaginary : {false, true}) {
          std::vector<cf32> in(n, cf32{3, -4});
          std::vector<cs16> expected(n, cs16{3, -4});
          in[at] = imaginary ? cf32{3, edge.in} : cf32{edge.in, -4};
          expected[at] = imaginary ? cs16{3, edge.out} : cs16{edge.out, -4};
          std::vector<cs16> out(n);
          ASSERT_EQ(GetParam()->to_int16(in.data(), out.data(), n), edge.clipped ? 1 : 0)
              << edge.in << " at " << at << " of " << n;
          ASSERT_EQ(out, expected) << edge.in << " at " << at << " of " << n;
        }
        // Both parts outside: still one sample.
        std::vector<cf32> both(n);
        both[at] = {40'000, -40'000};
        std::vector<cs16> out(n);
        ASSERT_EQ(GetParam()->to_int16(both.data(), out.data(), n), 1);
        ASSERT_EQ(out[at], (cs16{32'767, -32'768}));
      }
    }
  }
}

TEST(OfdmKernels, UseTheFastestPath) {
  EXPECT_EQ(&detail::ofdm_kernels(), detail::runnable_ofdm_kernels().back());
}

}  // namespace
}  // namespace gstack::phy
