// demap() and descramble() on every path this CPU runs. The expected LLRs come from a search over
// all points of the constellation in double precision; the points are those of the reference
// vectors. The calls run inside an RtScope.

#include "phy/modulation/demapper.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <limits>
#include <map>
#include <random>
#include <span>
#include <string>
#include <vector>

#include "common/rt/guard.h"
#include "common/simd/cpu.h"
#include "phy/modulation/demapper_kernels.h"
#include "tests/phy/modulation/modulation_test_util.h"
#include "tests/vectors/io/vector_file.h"

namespace gstack::phy {

namespace detail {
void PrintTo(const DemapperKernels* kernels, std::ostream* out) { *out << kernels->name; }
}  // namespace detail

namespace {

using detail::DemapperKernels;
using test::kOrders;

constexpr float kInfinity = std::numeric_limits<float>::infinity();

const std::vector<std::complex<double>>& reference_constellation(uint8_t qam_order) {
  static const auto points = [] {
    std::map<uint8_t, std::vector<std::complex<double>>> result;
    const auto file = vectors::VectorFile::open("ofdm/modulation.vec");
    for (const uint8_t order : kOrders) {
      const auto& c = file["qm" + std::to_string(order) + "/constellation"];
      const auto labels = c["constellation"].array<cf32>();
      result[order].assign(labels.begin(), labels.end());
    }
    return result;
  }();
  return points.at(qam_order);
}

// ln(P(0) / P(1)) of all bits of one symbol with the max-log approximation.
std::vector<double> max_log(uint8_t qam_order, cf32 symbol, double noise_var) {
  const auto& points = reference_constellation(qam_order);
  std::vector<double> llr(qam_order);
  for (size_t k = 0; k < qam_order; ++k) {
    double nearest[2] = {std::numeric_limits<double>::max(), std::numeric_limits<double>::max()};
    for (size_t label = 0; label < points.size(); ++label) {
      double& best = nearest[label >> (qam_order - 1 - k) & 1];
      best = std::min(best, std::norm(std::complex<double>(symbol) - points[label]));
    }
    llr[k] = (nearest[1] - nearest[0]) / noise_var;
  }
  return llr;
}

struct Received {
  std::vector<cf32> symbols;
  std::vector<float> noise_var;
  test::Bits bits;
};

// n random symbols, each with its own SNR between the limits, as behind a fading channel.
Received receive(std::mt19937_64& random, uint8_t qam_order, size_t n, double min_snr_db,
                 double max_snr_db) {
  const auto& points = reference_constellation(qam_order);
  std::uniform_real_distribution<double> snr_db(min_snr_db, max_snr_db);
  std::normal_distribution<double> normal;
  Received r;
  for (size_t i = 0; i < n; ++i) {
    const size_t label = random() % points.size();
    const double noise_var = std::pow(10.0, -snr_db(random) / 10);
    const double axis = std::sqrt(noise_var / 2);
    const std::complex<double> noise(axis * normal(random), axis * normal(random));
    r.symbols.emplace_back(points[label] + noise);
    r.noise_var.push_back(static_cast<float>(noise_var));
    for (size_t k = 0; k < qam_order; ++k) {
      r.bits.push_back(static_cast<uint8_t>(label >> (qam_order - 1 - k) & 1));
    }
  }
  return r;
}

class DemapperPath : public testing::TestWithParam<const DemapperKernels*> {
 protected:
  static std::vector<int8_t> run(const DemapperKernels& kernels, uint8_t qam_order,
                                 std::span<const cf32> symbols, std::span<const float> noise_var,
                                 float llr_scale) {
    // Elements around the result that must not change.
    constexpr int8_t kUntouched = -128;
    const size_t n = qam_order * symbols.size();
    std::vector<int8_t> llr(n + 2, kUntouched);
    {
      const rt::RtScope scope;
      detail::demap(kernels, qam_order, symbols, noise_var, llr_scale,
                    std::span(llr).subspan(1, n));
    }
    EXPECT_EQ(llr.front(), kUntouched);
    EXPECT_EQ(llr.back(), kUntouched);
    return {llr.begin() + 1, llr.end() - 1};
  }
  std::vector<int8_t> run(uint8_t qam_order, const Received& r, float llr_scale) const {
    return run(*GetParam(), qam_order, r.symbols, r.noise_var, llr_scale);
  }

  // llr against rounding and clipping of the search. tolerance: of the LLR before rounding, which
  // allows either neighbour if it is that close to the middle.
  static void check(uint8_t qam_order, const Received& r, float llr_scale,
                    const std::vector<int8_t>& llr, double tolerance) {
    for (size_t i = 0; i < r.symbols.size(); ++i) {
      const std::vector<double> expected =
          max_log(qam_order, r.symbols[i], static_cast<double>(r.noise_var[i]));
      for (size_t k = 0; k < qam_order; ++k) {
        const double scaled =
            std::clamp(expected[k] * static_cast<double>(llr_scale), -127.0, 127.0);
        ASSERT_NEAR(llr[qam_order * i + k], scaled, 0.5 + tolerance)
            << "Q_m " << int{qam_order} << " symbol " << i << " " << r.symbols[i] << " noise_var "
            << r.noise_var[i] << " bit " << k;
      }
    }
  }
};
constexpr const auto path_name = [](const auto& info) { return std::string(info.param->name); };
INSTANTIATE_TEST_SUITE_P(Phy, DemapperPath, testing::ValuesIn(detail::runnable_demapper_kernels()),
                         path_name);

// At most half a step from the exact max-log value: the rounding itself and nothing else.
TEST_P(DemapperPath, EqualsSearchOverTheConstellation) {
  std::mt19937_64 random(11);
  for (const uint8_t order : kOrders) {
    for (const float scale : {4.0F, 1.0F, 7.3F}) {
      const Received r = receive(random, order, 4000, -12, 45);
      check(order, r, scale, run(order, r, scale), 0.01);
    }
  }
}

// Every segment of the piecewise linear functions and their corners, far beyond the outer levels.
TEST_P(DemapperPath, EqualsSearchOnAGrid) {
  for (const uint8_t order : kOrders) {
    const double unit = detail::level_unit(order);
    Received r;
    for (int i = -400; i <= 400; ++i) {
      const double x = i * unit / 16;
      r.symbols.emplace_back(static_cast<float>(x), static_cast<float>(-x / 3));
      r.noise_var.push_back(static_cast<float>(unit * unit * 9));
    }
    check(order, r, 4, run(order, r, 4), 1e-3);
  }
}

TEST_P(DemapperPath, EveryLength) {
  std::mt19937_64 random(13);
  for (const uint8_t order : kOrders) {
    for (size_t n = 0; n <= 40; ++n) {
      const Received r = receive(random, order, n, 0, 30);
      check(order, r, 4, run(order, r, 4), 0.01);
    }
  }
}

TEST_P(DemapperPath, UnalignedInput) {
  std::mt19937_64 random(17);
  for (const uint8_t order : kOrders) {
    const Received r = receive(random, order, 61, 0, 30);
    const std::vector<int8_t> whole = run(order, r, 4);
    for (size_t skip = 1; skip < 9; ++skip) {
      const std::vector<int8_t> llr = run(*GetParam(), order, std::span(r.symbols).subspan(skip),
                                          std::span(r.noise_var).subspan(skip), 4);
      EXPECT_TRUE(
          std::equal(llr.begin(), llr.end(), whole.begin() + static_cast<ptrdiff_t>(skip * order)));
    }
  }
}

TEST_P(DemapperPath, HardDecisionsOfTheReferenceVectors) {
  const auto file = vectors::VectorFile::open("ofdm/modulation.vec");
  size_t checked = 0;
  for (const auto& c : file.cases()) {
    const auto order = static_cast<uint8_t>(c["qm"].integer());
    if (order == 1 || c.find("bits") == nullptr) {
      continue;
    }
    const auto symbols = c["symbols"].array<cf32>();
    const std::vector<float> noise_var(symbols.size(), 0.01F);
    const std::vector<uint8_t> bits = c["bits"].unpack_bits();
    const std::vector<int8_t> llr = run(*GetParam(), order, symbols, noise_var, 4);
    ASSERT_EQ(llr.size(), bits.size());
    for (size_t i = 0; i < bits.size(); ++i) {
      ASSERT_NE(llr[i], 0);
      ASSERT_EQ(llr[i] < 0, bits[i] != 0) << c.name() << " bit " << i;
    }
    ++checked;
  }
  EXPECT_EQ(checked, 4 * 9);
}

// Levels far from every decision threshold saturate when the noise vanishes; overflow on the way
// must not change a sign, and -128 has no negative.
TEST_P(DemapperPath, SaturatesSymmetrically) {
  for (const uint8_t order : kOrders) {
    const auto& points = reference_constellation(order);
    const std::vector<cf32> symbols(points.begin(), points.end());
    for (const float noise_var : {1e-6F, 1e-20F, 1e-38F, 0.0F}) {
      const std::vector<int8_t> llr =
          run(*GetParam(), order, symbols, std::vector(symbols.size(), noise_var), 4);
      for (size_t i = 0; i < llr.size(); ++i) {
        const bool one = (i / order >> (order - 1 - i % order) & 1) != 0;
        ASSERT_EQ(llr[i], one ? -127 : 127) << "noise_var " << noise_var << " LLR " << i;
      }
    }
  }
  // Large values, as a zero-forcing equalizer produces them in a fade.
  for (const float x : {40.0F, 1e4F, 1e18F}) {
    const std::vector<int8_t> llr =
        run(*GetParam(), 8, std::vector<cf32>{{x, -x}}, std::vector<float>{0.01F}, 4);
    EXPECT_EQ(llr, (std::vector<int8_t>{127, -127, -127, -127, -127, -127, -127, -127}));
  }
}

TEST_P(DemapperPath, InfiniteNoiseErases) {
  std::mt19937_64 random(19);
  for (const uint8_t order : kOrders) {
    Received r = receive(random, order, 21, 10, 30);
    for (size_t i = 0; i < r.symbols.size(); i += 2) {
      r.noise_var[i] = kInfinity;
    }
    const std::vector<int8_t> llr = run(order, r, 4);
    for (size_t i = 0; i < llr.size(); ++i) {
      if (i / order % 2 == 0) {
        EXPECT_EQ(llr[i], 0);
      }
    }
    EXPECT_NE(std::count(llr.begin(), llr.end(), int8_t{0}), static_cast<ptrdiff_t>(llr.size()));
  }
}

TEST_P(DemapperPath, EqualsScalarPath) {
  const DemapperKernels& scalar = *detail::runnable_demapper_kernels()[0];
  std::mt19937_64 random(23);
  for (const uint8_t order : kOrders) {
    for (const float scale : {4.0F, 0.37F, 11.0F}) {
      Received r = receive(random, order, 30000, -20, 70);
      // Values at which signs, rounding and saturation are decided.
      const auto unit = static_cast<float>(detail::level_unit(order));
      size_t i = 0;
      for (const float x : {0.0F, -0.0F, unit, 2 * unit, -4 * unit, 6 * unit, 8 * unit, 1e-30F,
                            -1e-30F, 1e10F, -1e18F}) {
        for (const float noise_var : {0.0F, 1e-38F, 1e-30F, 1e-10F, 1.0F, 1e10F, kInfinity}) {
          r.symbols[i] = {x, -x};
          r.noise_var[i++] = noise_var;
        }
      }
      EXPECT_EQ(run(order, r, scale), run(scalar, order, r.symbols, r.noise_var, scale));
    }
  }
}

TEST_P(DemapperPath, Descramble) {
  std::mt19937_64 random(29);
  for (size_t n = 0; n <= 200; ++n) {
    const test::Bits sequence = test::random_bits(random, n);
    const std::vector<uint8_t> packed = test::pack(sequence);
    std::vector<int8_t> llr(n + 2, int8_t{77});
    for (size_t i = 1; i <= n; ++i) {
      llr[i] = static_cast<int8_t>(static_cast<int>(random() % 255) - 127);
    }
    std::vector<int8_t> expected = llr;
    for (size_t i = 0; i < n; ++i) {
      if (sequence[i] != 0) {
        expected[i + 1] = static_cast<int8_t>(-expected[i + 1]);
      }
    }
    {
      const rt::RtScope scope;
      GetParam()->descramble(packed.data(), llr.data() + 1, n);
    }
    ASSERT_EQ(llr, expected) << n;
  }
}

// PUSCH of the reference transmitter: mapped symbols back to the bits before scrambling.
TEST_P(DemapperPath, ReferencePusch) {
  const auto file = vectors::VectorFile::open("uplink/pusch.vec");
  std::map<uint8_t, size_t> checked;
  for (const auto& c : file.cases()) {
    SCOPED_TRACE(std::string(c.name()));
    const auto order = static_cast<uint8_t>(c["qam_order"].integer());
    const auto re = c["re"].array<cf32>();
    std::vector<cf32> symbols;
    size_t next = 0;
    for (const uint8_t owner : c["owner"].array<uint8_t>()) {
      if (owner == 2) {
        symbols.push_back(re[next]);
      }
      next += owner != 0 ? 1 : 0;
    }
    const std::vector<uint8_t> g = c["g_ul_sch"].unpack_bits();
    const std::vector<uint8_t> scrambled = c["scrambled"].unpack_bits();
    ASSERT_EQ(g.size(), symbols.size() * order);
    ASSERT_EQ(scrambled.size(), g.size());
    test::Bits sequence(g.size());
    std::transform(g.begin(), g.end(), scrambled.begin(), sequence.begin(),
                   [](uint8_t a, uint8_t b) { return static_cast<uint8_t>(a ^ b); });
    std::vector<int8_t> llr =
        run(*GetParam(), order, symbols, std::vector(symbols.size(), 1e-3F), 4);
    GetParam()->descramble(test::pack(sequence).data(), llr.data(), llr.size());
    for (size_t i = 0; i < g.size(); ++i) {
      ASSERT_EQ(llr[i] < 0, g[i] != 0) << i;
    }
    ++checked[order];
  }
  for (const uint8_t order : kOrders) {
    EXPECT_GT(checked[order], 0U) << int{order};
  }
}

// All paths give the same result, so a fall back to the scalar one would only show in the run time.
TEST(Demapper, UsesTheFastestPath) {
  std::mt19937_64 random(31);
  const DemapperKernels* last = detail::runnable_demapper_kernels().back();
  EXPECT_EQ(&detail::demapper_kernels(), last);
  if (simd::cpu().avx2) {
    EXPECT_STREQ(last->name, "avx2");
  }
  const Received r = receive(random, 6, 100, 10, 20);
  const std::vector<uint8_t> sequence = test::pack(test::random_bits(random, 600));
  std::vector<int8_t> expected(600);
  std::vector<int8_t> llr(600);
  detail::demap(*last, 6, r.symbols, r.noise_var, kLlrScale, expected);
  last->descramble(sequence.data(), expected.data(), expected.size());
  {
    const rt::RtScope scope;
    demap(6, r.symbols, r.noise_var, kLlrScale, llr);
    descramble(sequence.data(), llr);
  }
  EXPECT_EQ(llr, expected);
}

TEST(DemapperDeathTest, RejectsWrongArguments) {
  const std::vector<cf32> symbols(3);
  const std::vector<float> noise_var(3, 1.0F);
  std::vector<int8_t> llr(12);
  EXPECT_DEATH(demap(5, symbols, noise_var, 4, llr), "is_qam_order");
  EXPECT_DEATH(demap(4, symbols, std::span(noise_var).first(2), 4, llr), "noise_var.size");
  EXPECT_DEATH(demap(4, symbols, noise_var, 4, std::span(llr).first(11)), "llr.size");
}

}  // namespace
}  // namespace gstack::phy
