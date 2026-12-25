// The thresholds against tables of the F and the t distribution and against counted noise, and the
// filter of format 2 against the properties that its use relies on.

#include "phy/uplink/pucch_tables.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <numbers>
#include <random>
#include <vector>

#include "phy/uplink/pucch_channel.h"

namespace gstack::phy::detail {
namespace {

using cf64 = std::complex<double>;

// Quantiles of the F distribution with (2a, 2b) degrees of freedom, NIST/SEMATECH e-Handbook of
// Statistical Methods, 1.3.6.7.3: upper critical values at 5 % and 1 %.
TEST(PucchTables, EnergyRatioIsTheFDistribution) {
  EXPECT_NEAR(energy_ratio_threshold(1, 5, 0.05), 4.103, 1e-3);
  EXPECT_NEAR(energy_ratio_threshold(2, 5, 0.05), 3.478, 1e-3);
  EXPECT_NEAR(energy_ratio_threshold(5, 5, 0.05), 2.978, 1e-3);
  EXPECT_NEAR(energy_ratio_threshold(1, 10, 0.01), 5.849, 1e-3);
  EXPECT_NEAR(energy_ratio_threshold(3, 10, 0.01), 3.871, 1e-3);
  // phy.md 3.4, step 7: F(4, 28) and F(2, 30).
  EXPECT_NEAR(energy_ratio_threshold(2, 14, 0.05), 2.71, 5e-3);
  EXPECT_NEAR(energy_ratio_threshold(1, 15, 0.05), 3.32, 5e-3);
  // One value with signal: P = (1 + t / b)^-b.
  for (const size_t b : std::array<size_t, 4>{1, 9, 100, 336}) {
    const auto n = static_cast<double>(b);
    EXPECT_NEAR(energy_ratio_threshold(1, b, 0.00125) / (n * (std::pow(0.00125, -1 / n) - 1)), 1,
                1e-9);
  }
}

// t = c sqrt(n - 1) / sqrt(1 - c^2) has the t distribution with n - 1 degrees of freedom; two-sided
// critical values of the same handbook, 1.3.6.7.2.
TEST(PucchTables, CorrelationIsTheTDistribution) {
  const auto t_of = [](size_t n, double probability) {
    const double c = correlation_threshold(n, probability);
    return c * std::sqrt(static_cast<double>(n - 1)) / std::sqrt(1 - c * c);
  };
  EXPECT_NEAR(t_of(16, 0.05), 2.131, 1e-3);
  EXPECT_NEAR(t_of(16, 0.002), 3.733, 1e-3);
  EXPECT_NEAR(t_of(31, 0.05), 2.042, 1e-3);
  EXPECT_NEAR(t_of(31, 0.01), 2.750, 1e-3);
  EXPECT_NEAR(t_of(31, 0.002), 3.385, 1e-3);
}

TEST(PucchTables, NoiseExceedsTheThresholdsAsOftenAsTheyPromise) {
  std::mt19937_64 random(1);
  std::exponential_distribution<double> energy;
  constexpr int kTrials = 200'000;
  for (const auto& [a, b] : std::vector<std::pair<size_t, size_t>>{{1, 4}, {4, 9}, {16, 56}}) {
    const double threshold = energy_ratio_threshold(a, b, 0.01);
    int above = 0;
    for (int trial = 0; trial < kTrials; ++trial) {
      double x = 0;
      double y = 0;
      for (size_t i = 0; i < a; ++i) {
        x += energy(random);
      }
      for (size_t i = 0; i < b; ++i) {
        y += energy(random);
      }
      above += x / static_cast<double>(a) > threshold * y / static_cast<double>(b) ? 1 : 0;
    }
    // Five standard deviations of the count.
    EXPECT_NEAR(static_cast<double>(above) / kTrials, 0.01, 0.0011) << a << " " << b;
  }
}

// TS 38.211 V17.11.0 Table 6.3.2.4.1-2: two rows as printed, and all sequences orthogonal.
TEST(PucchTables, SpreadingSequences) {
  const SpreadingTable table = make_spreading_table();
  const auto expect_phases = [&](size_t length, size_t i, const std::vector<int>& phases) {
    for (size_t m = 0; m < length; ++m) {
      const cf64 w =
          std::polar(1.0, 2 * std::numbers::pi * phases[m] / static_cast<double>(length));
      EXPECT_LT(std::abs(cf64(table[length - 1][i][m]) - std::conj(w)), 1e-6);
    }
  };
  expect_phases(4, 1, {0, 2, 0, 2});
  expect_phases(4, 2, {0, 0, 2, 2});
  expect_phases(4, 3, {0, 2, 2, 0});
  expect_phases(5, 3, {0, 3, 1, 4, 2});
  expect_phases(7, 4, {0, 4, 1, 5, 2, 6, 3});
  for (size_t length = 1; length <= kMaxSpreading; ++length) {
    for (size_t i = 0; i < length; ++i) {
      for (size_t j = 0; j < length; ++j) {
        cf64 sum{};
        for (size_t m = 0; m < length; ++m) {
          sum += cf64(table[length - 1][i][m]) * std::conj(cf64(table[length - 1][j][m]));
        }
        EXPECT_NEAR(std::abs(sum), i == j ? static_cast<double>(length) : 0, 1e-5);
      }
    }
  }
}

// A signal with a slope over the subcarriers, seen through the shifts.
TEST(PucchTables, ShiftGeometry) {
  const ShiftGeometry geometry = make_shift_geometry();
  constexpr size_t kShift = 3;
  const auto shift_phase = [](size_t s, size_t k) {
    return std::polar(1 / std::sqrt(12.0),
                      2 * std::numbers::pi * static_cast<double>(s * k % 12) / 12);
  };
  std::vector<cf64> x(12);
  for (size_t k = 0; k < 12; ++k) {
    x[k] = (static_cast<double>(k) - 5.5) / std::sqrt(143.0) * std::sqrt(12.0) *
           shift_phase(kShift, k);
  }
  cf64 lower{};
  double energy = 0;
  for (size_t d = 0; d < 12; ++d) {
    cf64 value{};
    for (size_t k = 0; k < 12; ++k) {
      value += x[k] * std::conj(shift_phase((kShift + d) % 12, k));
    }
    EXPECT_LT(std::abs(value - std::conj(cf64(geometry.slope[d]))), 1e-6) << d;
    energy += std::norm(cf64(geometry.slope[d]));
    lower += value * (d == 0 ? cf64(0.5) : cf64(geometry.half[d]));
  }
  EXPECT_NEAR(energy, 1, 1e-6);
  cf64 expected{};
  for (size_t k = 0; k < 6; ++k) {
    expected += x[k] * std::conj(shift_phase(kShift, k));
  }
  EXPECT_LT(std::abs(lower - expected), 1e-6);
}

// The modes hold what a signal with any delay of the timing control leaves in the shifts.
TEST(PucchTables, DelayModes) {
  const ShiftGeometry geometry = make_shift_geometry();
  for (const size_t shift : std::array<size_t, 2>{0, 7}) {
    const auto mode = [&](size_t i, size_t m) {
      return static_cast<double>(geometry.modes[i][m + 11 - shift]);
    };
    for (size_t i = 0; i < kDelayModes; ++i) {
      for (size_t j = 0; j <= i; ++j) {
        double sum = 0;
        for (size_t m = 0; m < 12; ++m) {
          sum += mode(i, m) * mode(j, m);
        }
        EXPECT_NEAR(sum, i == j ? 1 : 0, 1e-5);
      }
    }
    for (const double delay_ns : {-1200.0, -500.0, 0.0, 300.0, 1200.0}) {
      std::array<cf64, 12> value{};
      for (size_t m = 0; m < 12; ++m) {
        for (size_t k = 0; k < 12; ++k) {
          const double turns =
              (static_cast<double>(shift) - static_cast<double>(m)) / 12 - 30e3 * delay_ns * 1e-9;
          value[m] += std::polar(1.0 / 12, 2 * std::numbers::pi * turns * static_cast<double>(k));
        }
        value[m] *= cf64(geometry.turn[m]);
      }
      double left = 1;
      for (size_t i = 0; i < kDelayModes; ++i) {
        cf64 sum{};
        for (size_t m = 0; m < 12; ++m) {
          sum += mode(i, m) * value[m];
        }
        left -= std::norm(sum);
      }
      EXPECT_LT(left, 1e-4) << delay_ns;
    }
    // In the same terms as the slope of the first decision.
    for (size_t m = 0; m < 12; ++m) {
      const cf64 slope = std::conj(cf64(geometry.slope[(m + 12 - shift) % 12])) *
                         cf64(geometry.turn[m]) * std::conj(cf64(geometry.turn[shift]));
      const cf64 turned(0, -static_cast<double>(geometry.turned_slope[m + 11 - shift]));
      EXPECT_LT(std::abs(slope - turned), 1e-6);
    }
  }
  EXPECT_NEAR(static_cast<double>(geometry.mode_power[0]), 0.8, 0.1);
  float sum = 0;
  for (const float power : geometry.mode_power) {
    sum += power;
  }
  EXPECT_NEAR(sum, 1, 1e-4F);
}

// Orthonormal coordinates: otherwise the energies of format 2 are not those of independent noise.
TEST(PucchTables, DelayBasesAreOrthonormal) {
  for (size_t n_rb = 1; n_rb <= kMaxFormat2Rbs; ++n_rb) {
    const size_t n_pilots = 4 * n_rb;
    for (const DelayBasis& basis :
         {make_format2_filter(n_rb).basis, make_delay_basis(n_rb, {.span_ns = 400}, 0.8, 0, 0)}) {
      EXPECT_EQ(basis.rank % 4, 0U);
      EXPECT_LT(basis.signal_dims, n_pilots);
      EXPECT_LE(basis.signal_dims, basis.rank);
      for (size_t i = 0; i < basis.rank; ++i) {
        for (size_t j = 0; j <= i; ++j) {
          double sum = 0;
          for (size_t m = 0; m < n_pilots; ++m) {
            sum += static_cast<double>(basis.analysis[m * basis.rank + i]) *
                   static_cast<double>(basis.analysis[m * basis.rank + j]);
          }
          EXPECT_NEAR(sum, i == j ? 1 : 0, 1e-5) << n_rb;
        }
      }
    }
  }
}

// Without noise the filter interpolates the delays of its model.
TEST(PucchTables, Format2FilterInterpolates) {
  for (size_t n_rb = 1; n_rb <= kMaxFormat2Rbs; ++n_rb) {
    const Format2Filter filter = make_format2_filter(n_rb);
    const size_t n_data = 8 * n_rb;
    for (const double delay_ns : {-330.0, -100.0, 0.0, 200.0, 330.0}) {
      const auto channel = [&](size_t k) {
        return std::polar(1.0,
                          -2 * std::numbers::pi * 30e3 * delay_ns * 1e-9 * static_cast<double>(k));
      };
      std::vector<cf64> estimate(n_data);
      for (size_t i = 0; i < filter.basis.rank; ++i) {
        cf64 coordinate{};
        for (size_t m = 0; m < 4 * n_rb; ++m) {
          coordinate += static_cast<double>(filter.basis.analysis[m * filter.basis.rank + i]) *
                        channel(3 * m + 1);
        }
        // 25 dB SNR
        coordinate /= static_cast<double>(filter.basis.eigenvalue[i]) + 3e-3;
        for (size_t j = 0; j < n_data; ++j) {
          estimate[j] += static_cast<double>(filter.synthesis[i * n_data + j]) * coordinate;
        }
      }
      double error = 0;
      for (size_t j = 0; j < n_data; ++j) {
        error += std::norm(estimate[j] - channel((3 * j + 1) / 2)) / static_cast<double>(n_data);
      }
      EXPECT_LT(error, 0.01) << n_rb << " RB, " << delay_ns << " ns";
    }
  }
}

}  // namespace
}  // namespace gstack::phy::detail
