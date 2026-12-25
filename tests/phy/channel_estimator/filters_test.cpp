// The filter tables against their definition: every row solves the normal equations of the linear
// MMSE estimate, the noise figures follow from the rows, and the search predicts what filtering
// really leaves.

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <numbers>
#include <random>
#include <vector>

#include "common/types.h"
#include "phy/uplink/channel_est_filters.h"

namespace gstack::phy {
namespace {

using cf64 = std::complex<double>;
using detail::ChannelEstFilters;

constexpr size_t kSpacing = 2;  // subcarriers, DM-RS type 1

// Fourier transform of the delay spectrum, by the midpoint rule.
double correlation(double subcarriers, const detail::DelayModel& model) {
  constexpr int kSteps = 2000;
  const auto even = [&](double span_ns) {
    double sum = 0;
    for (int i = 0; i < kSteps; ++i) {
      const double delay = ((i + 0.5) / kSteps - 0.5) * span_ns * 1e-9;
      sum += std::cos(2 * std::numbers::pi * 30e3 * subcarriers * delay) / kSteps;
    }
    return sum;
  };
  return (1 - model.floor) * even(model.span_ns) +
         model.floor * even(ChannelEstFilters::kFloorSpanNs);
}

double snr_of(size_t snr_class) {
  return std::pow(10, (ChannelEstFilters::kFirstSnrDb +
                       ChannelEstFilters::kSnrStepDb * static_cast<double>(snr_class)) /
                          10);
}

TEST(ChannelEstFilters, RowsSolveTheNormalEquations) {
  const ChannelEstFilters filters;
  for (size_t model = 0; model < ChannelEstFilters::kModels.size(); ++model) {
    std::vector<double> r;  // by distance in subcarriers
    for (size_t k = 0; k <= kSpacing * ChannelEstFilters::kMaxWindow + 1; ++k) {
      r.push_back(correlation(static_cast<double>(k), ChannelEstFilters::kModels[model]));
    }
    for (size_t rbs = 1; rbs <= ChannelEstFilters::kMaxWindowRbs; ++rbs) {
      if (rbs < ChannelEstFilters::kMaxWindowRbs && model != ChannelEstFilters::kRobustModel) {
        continue;
      }
      const size_t n = rbs * 6;
      for (size_t snr = 0; snr < ChannelEstFilters::kSnrClasses; ++snr) {
        const ChannelEstFilters::Filter filter = filters.filter(rbs, model, snr);
        ASSERT_GE(filter.row_length, n);
        double noise_gain = 0;
        double residual_gain = 0;
        for (size_t row = 0; row <= kSpacing * n; ++row) {
          const float* const c = filter.rows + row * filter.row_length;
          const auto lag = [&](size_t pilot) {
            const size_t at = kSpacing * pilot + 1;
            return at > row ? at - row : row - at;
          };
          double worst = 0;
          for (size_t i = 0; i < n; ++i) {
            double sum = static_cast<double>(c[i]) / snr_of(snr);
            for (size_t j = 0; j < n; ++j) {
              sum += static_cast<double>(c[j]) * r[kSpacing * (i > j ? i - j : j - i)];
            }
            worst = std::max(worst, std::abs(sum - r[lag(i)]));
          }
          ASSERT_LT(worst, 2e-6) << rbs << " " << model << " " << snr << " " << row;
          for (size_t j = n; j < filter.row_length; ++j) {
            ASSERT_EQ(c[j], 0);
          }
          if (row == 0) {
            continue;
          }
          for (size_t j = 0; j < n; ++j) {
            noise_gain += static_cast<double>(c[j]) * static_cast<double>(c[j]);
            if ((row - 1) % kSpacing == 0) {
              const double left = (j == (row - 1) / kSpacing ? 1 : 0) - static_cast<double>(c[j]);
              residual_gain += left * left;
            }
          }
        }
        ASSERT_NEAR(static_cast<double>(filter.noise_gain), noise_gain, 1e-4 * noise_gain);
        ASSERT_NEAR(static_cast<double>(filter.residual_gain), residual_gain, 1e-4 * residual_gain);
      }
    }
  }
}

// Filtering a sequence that is zero outside its 40 elements, element by element.
TEST(ChannelEstFilters, SearchPredictsTheResidual) {
  std::mt19937_64 random(1);
  std::normal_distribution<float> normal(0, 1);
  constexpr size_t kLength = 40;
  std::vector<cf32> x(kLength);
  std::generate(x.begin(), x.end(), [&] { return cf32{normal(random), normal(random)}; });
  std::vector<cf32> autocorrelation(ChannelEstFilters::kMaxWindow);
  for (size_t d = 0; d < autocorrelation.size(); ++d) {
    cf64 sum{};
    for (size_t m = 0; m + d < kLength; ++m) {
      sum += cf64(x[m + d]) * std::conj(cf64(x[m]));
    }
    autocorrelation[d] = cf32(sum);
  }
  const ChannelEstFilters filters;
  const size_t n = ChannelEstFilters::kMaxWindowRbs * 6;
  const size_t middle = n / 2 - 1;
  for (size_t model = 0; model < ChannelEstFilters::kModels.size(); ++model) {
    for (const size_t snr : {size_t{0}, size_t{4}, size_t{8}}) {
      const ChannelEstFilters::Filter filter = filters.filter(4, model, snr);
      const float* const row = filter.rows + (kSpacing * middle + 1) * filter.row_length;
      const ChannelEstFilters::Search search = filters.search(model, snr, autocorrelation);
      EXPECT_EQ(search.own_weight, row[middle]);
      EXPECT_NEAR(static_cast<double>(search.noise_residual),
                  static_cast<double>(filter.slide_residual_gain), 1e-6);
      for (size_t shift = 0; shift < detail::kShifts; ++shift) {
        const double slope = filters.shift_slope(model, shift);
        double expected = 0;
        for (size_t first = 0; first < kLength + n; ++first) {  // first element is x[first - n]
          cf64 left{};
          for (size_t j = 0; j < n; ++j) {
            const size_t at = first + j;
            if (at >= n && at < n + kLength) {
              const double weight = (j == middle ? 1 : 0) - static_cast<double>(row[j]);
              left += weight * cf64(x[at - n]) * std::polar(1.0, -slope * static_cast<double>(at));
            }
          }
          expected += std::norm(left);
        }
        ASSERT_NEAR(static_cast<double>(search.residual[shift]), expected, 1e-4 * expected + 1e-4)
            << model << " " << snr << " " << shift;
      }
    }
  }
}

}  // namespace
}  // namespace gstack::phy
