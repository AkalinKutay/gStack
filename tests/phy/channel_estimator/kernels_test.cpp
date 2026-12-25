// Every kernel path this CPU runs, against the definitions in double precision.

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numbers>
#include <ostream>
#include <random>
#include <string>
#include <vector>

#include "common/types.h"
#include "phy/common/llr.h"
#include "phy/modulation/demapper.h"
#include "phy/uplink/channel_est_kernels.h"
#include "phy/uplink/equalizer_kernels.h"

namespace gstack::phy {

namespace detail {
void PrintTo(const ChannelEstKernels* kernels, std::ostream* out) { *out << kernels->name; }
void PrintTo(const EqualizerKernels* kernels, std::ostream* out) { *out << kernels->name; }
}  // namespace detail

namespace {

using detail::cf64;
using detail::ChannelEstKernels;
using detail::EqualizerInput;
using detail::EqualizerKernels;

// Of the root of the sum of the squares of everything that enters a result.
constexpr double kTolerance = 1e-6;
constexpr double kPi = std::numbers::pi;

constexpr size_t kLengths[] = {1,  2,  3,  4,  5,  6,  7,  8,  9,  10, 11, 12,  13,  15,  16,
                               17, 18, 19, 23, 24, 25, 31, 32, 33, 34, 63, 306, 636, 637, 1272};
constexpr size_t kOffsets[] = {0, 1, 3};  // elements between the start and a vector boundary
constexpr cf32 kUntouched{123.25F, -77.5F};

class ChannelEstPath : public testing::TestWithParam<const ChannelEstKernels*> {
 protected:
  const ChannelEstKernels& kernels() const { return *GetParam(); }
};
class EqualizerPath : public testing::TestWithParam<const EqualizerKernels*> {};
constexpr const auto path_name = [](const auto& info) { return std::string(info.param->name); };
INSTANTIATE_TEST_SUITE_P(Phy, ChannelEstPath,
                         testing::ValuesIn(detail::runnable_channel_est_kernels()), path_name);
INSTANTIATE_TEST_SUITE_P(Phy, EqualizerPath,
                         testing::ValuesIn(detail::runnable_equalizer_kernels()), path_name);

// Exactly n elements behind offset others: ASan sees every read beyond them.
std::vector<cf32> random_samples(std::mt19937_64& random, size_t offset, size_t n) {
  std::normal_distribution<float> normal(0, 1);
  std::vector<cf32> samples(offset + n);
  std::generate(samples.begin(), samples.end(), [&] {
    return cf32{normal(random), normal(random)};
  });
  return samples;
}

double root_of_squares(const std::vector<cf32>& x) {
  double sum = 0;
  for (const cf32 value : x) {
    sum += std::norm(cf64(value));
  }
  return std::sqrt(sum);
}

TEST_P(ChannelEstPath, Match) {
  std::mt19937_64 random(1);
  for (const size_t n : kLengths) {
    for (const size_t offset : kOffsets) {
      const std::vector<cf32> received = random_samples(random, offset, 2 * (n - 1) + 1);
      const std::vector<cf32> reference = random_samples(random, offset, n);
      std::vector<cf32> out(offset + n + 1, kUntouched);
      kernels().match(received.data() + offset, reference.data() + offset, out.data() + offset, n);
      for (size_t m = 0; m < n; ++m) {
        const cf64 a(received[offset + 2 * m]);
        const cf64 b(reference[offset + m]);
        ASSERT_LE(std::abs(cf64(out[offset + m]) - a * std::conj(b)),
                  kTolerance * std::abs(a) * std::abs(b));
      }
      ASSERT_EQ(out.back(), kUntouched);
    }
  }
}

TEST_P(ChannelEstPath, Autocorrelate) {
  std::mt19937_64 random(2);
  for (const size_t n : kLengths) {
    for (const size_t offset : kOffsets) {
      const std::vector<cf32> x = random_samples(random, offset, n);
      const double scale = std::norm(root_of_squares(x));
      for (const size_t lags : {size_t{1}, size_t{2}, size_t{5}, size_t{6}, size_t{24}}) {
        if (lags > n) {
          continue;
        }
        std::vector<cf32> sum(lags + 1, kUntouched);
        kernels().autocorrelate(x.data() + offset, n, lags, sum.data());
        for (size_t d = 0; d < lags; ++d) {
          cf64 expected(kUntouched);
          for (size_t m = offset; m + d < x.size(); ++m) {
            expected += cf64(x[m + d]) * std::conj(cf64(x[m]));
          }
          ASSERT_LE(std::abs(cf64(sum[d]) - expected), kTolerance * (scale + std::abs(expected)))
              << n << " " << d;
        }
        ASSERT_EQ(sum.back(), kUntouched);
      }
    }
  }
}

TEST_P(ChannelEstPath, Dot) {
  std::mt19937_64 random(3);
  for (const size_t n : kLengths) {
    for (const size_t offset : kOffsets) {
      const std::vector<cf32> a = random_samples(random, offset, n);
      const std::vector<cf32> b = random_samples(random, 0, n);
      cf64 expected{};
      for (size_t k = 0; k < n; ++k) {
        expected += cf64(a[offset + k]) * std::conj(cf64(b[k]));
      }
      const cf32 result = kernels().dot(a.data() + offset, b.data(), n);
      ASSERT_LE(std::abs(cf64(result) - expected),
                kTolerance * root_of_squares(a) * root_of_squares(b));
    }
  }
}

TEST_P(ChannelEstPath, Rotate) {
  std::mt19937_64 random(4);
  for (const double step : {0.0, 0.01, -0.3, 1.9, kPi}) {
    const cf64 first = std::polar(1.0, 0.7);
    for (const size_t n : kLengths) {
      for (const size_t offset : kOffsets) {
        const std::vector<cf32> in = random_samples(random, offset, n);
        std::vector<cf32> out(offset + n + 1, kUntouched);
        kernels().rotate(in.data() + offset, first, std::polar(1.0, step), out.data() + offset, n);
        for (size_t k = 0; k < n; ++k) {
          const cf64 expected =
              cf64(in[offset + k]) * std::polar(1.0, 0.7 + step * static_cast<double>(k));
          // The products of 159 steps in a row.
          ASSERT_LE(std::abs(cf64(out[offset + k]) - expected), 1e-5 * std::abs(expected))
              << n << " " << k;
        }
        ASSERT_EQ(out.back(), kUntouched);

        std::vector<cf32> in_place = in;
        kernels().rotate(in_place.data() + offset, first, std::polar(1.0, step),
                         in_place.data() + offset, n);
        for (size_t k = 0; k < n; ++k) {
          ASSERT_EQ(in_place[offset + k], out[offset + k]);
        }
      }
    }
  }
}

TEST_P(ChannelEstPath, Taper) {
  std::mt19937_64 random(9);
  for (const size_t n : kLengths) {
    const double step = kPi / static_cast<double>(n);
    const std::vector<cf32> in = random_samples(random, 1, n);
    std::vector<cf32> out(n + 1, kUntouched);
    kernels().taper(in.data() + 1, std::polar(1.0, step / 2), std::polar(1.0, step), out.data(), n);
    for (size_t k = 0; k < n; ++k) {
      const double sine = std::sin(step * (static_cast<double>(k) + 0.5));
      const cf64 expected = cf64(in[k + 1]) * sine * sine;
      ASSERT_LE(std::abs(cf64(out[k]) - expected), 1e-5 * std::abs(cf64(in[k + 1])))
          << n << " " << k;
    }
    ASSERT_EQ(out.back(), kUntouched);
  }
}

TEST_P(ChannelEstPath, Rows) {
  std::mt19937_64 random(5);
  std::normal_distribution<float> normal(0, 1);
  for (const size_t length :
       {size_t{4}, size_t{8}, size_t{12}, size_t{16}, size_t{20}, size_t{24}}) {
    for (const size_t n : kLengths) {
      std::vector<float> rows(length * std::max<size_t>(n, 2));
      std::generate(rows.begin(), rows.end(), [&] { return normal(random); });
      const auto expect_row = [&](cf32 result, size_t row, const cf32* in) {
        cf64 expected{};
        double squares = 0;
        for (size_t j = 0; j < length; ++j) {
          const cf64 product = static_cast<double>(rows[row * length + j]) * cf64(in[j]);
          expected += product;
          squares += std::norm(product);
        }
        ASSERT_LE(std::abs(cf64(result) - expected), kTolerance * std::sqrt(squares) * 2);
      };
      const std::vector<cf32> in = random_samples(random, 1, length);
      std::vector<cf32> out(n + 1, kUntouched);
      kernels().apply_rows(rows.data(), length, n, in.data() + 1, out.data());
      for (size_t i = 0; i < n; ++i) {
        expect_row(out[i], i, in.data() + 1);
      }
      ASSERT_EQ(out.back(), kUntouched);

      const std::vector<cf32> line = random_samples(random, 1, n + length - 1);
      std::vector<cf32> pairs(2 * n + 1, kUntouched);
      kernels().slide_two_rows(rows.data(), length, line.data() + 1, pairs.data(), n);
      for (size_t i = 0; i < 2 * n; ++i) {
        expect_row(pairs[i], i % 2, line.data() + 1 + i / 2);
      }
      ASSERT_EQ(pairs.back(), kUntouched);
    }
  }
}

TEST_P(ChannelEstPath, Project) {
  std::mt19937_64 random(10);
  std::normal_distribution<float> normal(0, 1);
  for (const size_t n : {size_t{1}, size_t{2}, size_t{16}, size_t{24}}) {
    const std::vector<cf32> x = random_samples(random, 1, n);
    std::vector<float> table(1 + 2 * n * detail::kShifts);
    std::generate(table.begin(), table.end(), [&] { return normal(random); });
    std::vector<float> sum(detail::kShifts + 1, -1.0F);
    kernels().project(x.data() + 1, table.data() + 1, n, sum.data());
    for (size_t i = 0; i < detail::kShifts; ++i) {
      double expected = 0;
      for (size_t d = 0; d < n; ++d) {
        const size_t at = 1 + 2 * d * detail::kShifts + i;
        expected +=
            static_cast<double>(x[d + 1].real()) * static_cast<double>(table[at]) +
            static_cast<double>(x[d + 1].imag()) * static_cast<double>(table[at + detail::kShifts]);
      }
      ASSERT_NEAR(static_cast<double>(sum[i]), expected, 1e-5);
    }
    ASSERT_EQ(sum.back(), -1.0F);
  }
}

TEST_P(ChannelEstPath, Distance) {
  std::mt19937_64 random(6);
  for (const size_t n : kLengths) {
    const std::vector<cf32> a = random_samples(random, 1, n);
    const std::vector<cf32> b = random_samples(random, 1, 2 * (n - 1) + 1);
    double expected = 0;
    for (size_t m = 0; m < n; ++m) {
      expected += std::norm(cf64(a[1 + m]) - cf64(b[1 + 2 * m]));
    }
    ASSERT_NEAR(static_cast<double>(kernels().distance(a.data() + 1, b.data() + 1, n)), expected,
                kTolerance * expected);
  }
}

// One subcarrier of the definition in equalizer_kernels.h.
void expect_equalized(const EqualizerInput& in, size_t k, cf32 symbol, float noise_var) {
  cf64 sum{};
  double power = 0;
  double scale = 0;
  for (size_t a = 0; a < in.n_antennas; ++a) {
    cf64 h{};
    double parts = 0;
    for (size_t w = 0; w < in.n_weights; ++w) {
      const cf64 part = static_cast<double>(in.weight[w]) * cf64(in.channel[a][w][k]);
      h += part;
      parts += std::abs(part);
    }
    sum += cf64(in.received[a][k]) * std::conj(h);
    power += std::norm(h);
    scale += std::abs(cf64(in.received[a][k])) * parts + parts * parts;
  }
  const double tolerance = 2e-6 * scale / power;
  const cf64 expected = cf64(in.rotation) * sum / power;
  ASSERT_LE(std::abs(cf64(symbol) - expected), tolerance * (1 + std::abs(expected)));
  ASSERT_NEAR(static_cast<double>(noise_var) * power / static_cast<double>(in.noise_var), 1,
              tolerance);
}

TEST_P(EqualizerPath, Definition) {
  std::mt19937_64 random(7);
  for (size_t antennas = 1; antennas <= detail::kMaxRxAntennas; ++antennas) {
    for (size_t weights = 1; weights <= detail::kMaxTimeWeights; ++weights) {
      for (const size_t n : kLengths) {
        std::vector<std::vector<cf32>> inputs;
        for (size_t i = 0; i < antennas * (weights + 1); ++i) {
          inputs.push_back(random_samples(random, i % 3, n));
        }
        EqualizerInput in;
        in.n_antennas = antennas;
        in.n_weights = weights;
        in.weight = {0.75F, 0.375F, -0.125F, 0.5F};
        in.rotation = cf32(std::polar(1.0, -2.1));
        in.noise_var = 0.03F;
        size_t next = 0;
        for (size_t a = 0; a < antennas; ++a) {
          in.received[a] = inputs[next].data() + next % 3;
          ++next;
          for (size_t w = 0; w < weights; ++w) {
            in.channel[a][w] = inputs[next].data() + next % 3;
            ++next;
          }
        }
        std::vector<cf32> symbols(n + 2, kUntouched);
        std::vector<float> noise_var(n + 2, -1.0F);
        GetParam()->equalize(in, symbols.data() + 1, noise_var.data() + 1, n);
        for (size_t k = 0; k < n; ++k) {
          ASSERT_NO_FATAL_FAILURE(expect_equalized(in, k, symbols[k + 1], noise_var[k + 1]))
              << antennas << " " << weights << " " << n << " " << k;
        }
        ASSERT_EQ(symbols.front(), kUntouched);
        ASSERT_EQ(symbols.back(), kUntouched);
        ASSERT_EQ(noise_var.front(), -1.0F);
        ASSERT_EQ(noise_var.back(), -1.0F);
      }
    }
  }
}

// Without a channel there is no symbol: 0 / 0 or an overflow would turn into certain, wrong bits.
TEST_P(EqualizerPath, ErasesWithoutAChannel) {
  std::mt19937_64 random(8);
  for (const float size : {0.0F, 1e-30F, 1e-16F}) {
    for (const float noise : {0.0F, 1e-6F}) {
      for (const size_t n : {size_t{5}, size_t{8}, size_t{17}}) {
        const std::vector<cf32> received = random_samples(random, 0, n);
        std::vector<cf32> channel(n, cf32{size, -size});
        channel.at(2) = {0.5F, 0};  // the neighbours keep theirs
        EqualizerInput in;
        in.n_antennas = 1;
        in.n_weights = 1;
        in.received[0] = received.data();
        in.channel[0][0] = channel.data();
        in.weight = {1, 0, 0, 0};
        in.rotation = {1, 0};
        in.noise_var = noise;
        std::vector<cf32> symbols(n);
        std::vector<float> noise_var(n);
        std::vector<int8_t> llr(8 * n);
        GetParam()->equalize(in, symbols.data(), noise_var.data(), n);
        demap(8, symbols, noise_var, kLlrScale, llr);
        for (size_t k = 0; k < n; ++k) {
          if (k == 2) {
            ASSERT_LE(std::abs(cf64(symbols[k]) - 2.0 * cf64(received[k])), 1e-5);
            ASSERT_NEAR(static_cast<double>(noise_var[k]), 4.0 * static_cast<double>(noise), 1e-12);
            continue;
          }
          ASSERT_EQ(symbols[k], cf32{});
          ASSERT_EQ(noise_var[k], std::numeric_limits<float>::infinity());
          for (size_t bit = 0; bit < 8; ++bit) {
            ASSERT_EQ(llr[8 * k + bit], 0);
          }
        }
      }
    }
  }
}

}  // namespace
}  // namespace gstack::phy
