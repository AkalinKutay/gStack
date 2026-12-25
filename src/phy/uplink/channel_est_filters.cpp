#include "phy/uplink/channel_est_filters.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace gstack::phy::detail {
namespace {

constexpr double kSubcarrierSpacingHz = 30e3;

// Correlation of two subcarriers when the power is spread evenly over span_ns.
double even_correlation(double subcarriers, double span_ns) noexcept {
  const double x = std::numbers::pi * subcarriers * kSubcarrierSpacingHz * span_ns * 1e-9;
  return x == 0 ? 1 : std::sin(x) / x;
}

double correlation(double subcarriers, const DelayModel& model) noexcept {
  return (1 - model.floor) * even_correlation(subcarriers, model.span_ns) +
         model.floor * even_correlation(subcarriers, ChannelEstFilters::kFloorSpanNs);
}

}  // namespace

void cholesky(std::span<double> matrix, size_t n) noexcept {
  for (size_t j = 0; j < n; ++j) {
    for (size_t i = j; i < n; ++i) {
      double sum = matrix[i * n + j];
      for (size_t k = 0; k < j; ++k) {
        sum -= matrix[i * n + k] * matrix[j * n + k];
      }
      matrix[i * n + j] = i == j ? std::sqrt(sum) : sum / matrix[j * n + j];
    }
  }
}

void solve_cholesky(std::span<const double> lower, std::span<double> b) noexcept {
  const size_t n = b.size();
  for (size_t i = 0; i < n; ++i) {
    for (size_t k = 0; k < i; ++k) {
      b[i] -= lower[i * n + k] * b[k];
    }
    b[i] /= lower[i * n + i];
  }
  for (size_t i = n; i-- > 0;) {
    for (size_t k = i + 1; k < n; ++k) {
      b[i] -= lower[k * n + i] * b[k];
    }
    b[i] /= lower[i * n + i];
  }
}

ChannelEstFilters::ChannelEstFilters() {
  for (size_t rbs = 1; rbs <= kMaxWindowRbs; ++rbs) {
    const size_t n = rbs * kPilotsPerRb;
    Table& table = tables_[rbs - 1];
    table.row_length = (n + kRowUnit - 1) / kRowUnit * kRowUnit;
    const size_t first_model = rbs == kMaxWindowRbs ? 0 : kRobustModel;
    const size_t filter_size = (kPilotSpacing * n + 1) * table.row_length;
    // The filters point into the rows, which must not move any more.
    table.rows.reserve((kModels.size() - first_model) * kSnrClasses * filter_size);
    for (size_t model = first_model; model < kModels.size(); ++model) {
      for (size_t snr = 0; snr < kSnrClasses; ++snr) {
        LagWeights lags{};
        design(table, n, kModels[model], kFirstSnrDb + kSnrStepDb * static_cast<double>(snr), lags);
        if (rbs == kMaxWindowRbs) {
          lag_weights_.push_back(lags);
        }
      }
    }
  }
  for (size_t model = 0; model < kModels.size(); ++model) {
    ShiftTable& table = shift_tables_.emplace_back();
    for (size_t lag = 0; lag < kMaxWindow; ++lag) {
      for (size_t i = 0; i < kShifts; ++i) {
        const double phase = shift_slope(model, i) * static_cast<double>(lag);
        table[lag][0][i] = static_cast<float>(std::cos(phase));
        table[lag][1][i] = static_cast<float>(std::sin(phase));
      }
    }
  }
}

void ChannelEstFilters::design(Table& table, size_t n_pilots, const DelayModel& model,
                               double snr_db, LagWeights& lags) {
  const size_t n = n_pilots;
  const auto pilot = [](size_t j) { return static_cast<double>(kPilotSpacing * j); };
  std::vector<double> lower(n * n);
  for (size_t i = 0; i < n; ++i) {
    for (size_t j = 0; j < n; ++j) {
      lower[i * n + j] =
          correlation(pilot(i) - pilot(j), model) + (i == j ? std::pow(10, -snr_db / 10) : 0);
    }
  }
  cholesky(lower, n);

  const size_t middle = n / 2 - 1;
  const size_t begin = table.rows.size();
  double noise_gain = 0;
  double slide_noise_gain = 0;
  double residual_gain = 0;
  double slide_residual_gain = 0;
  std::vector<double> row(n);
  for (size_t r = 0; r <= kPilotSpacing * n; ++r) {
    for (size_t j = 0; j < n; ++j) {
      row[j] = correlation(static_cast<double>(r) - 1 - pilot(j), model);
    }
    solve_cholesky(lower, row);
    for (size_t j = 0; j < table.row_length; ++j) {
      table.rows.push_back(j < n ? static_cast<float>(row[j]) : 0.0F);
    }
    if (r == 0) {
      continue;
    }
    double squares = 0;
    for (const double c : row) {
      squares += c * c;
    }
    const size_t own = (r - 1) / kPilotSpacing;
    noise_gain += squares;
    slide_noise_gain += own == middle ? squares : 0;
    if ((r - 1) % kPilotSpacing != 0) {
      continue;
    }
    // Pilot minus output has the coefficients 1 - c at the pilot itself and -c elsewhere.
    const double left = squares + 1 - 2 * row[own];
    residual_gain += left;
    if (own != middle) {
      continue;
    }
    slide_residual_gain = left;
    lags.own_weight = static_cast<float>(row[own]);
    row[own] -= 1;
    for (size_t d = 0; d < n; ++d) {
      double products = 0;
      for (size_t j = 0; j + d < n; ++j) {
        products += row[j] * row[j + d];
      }
      lags.weight[d] = static_cast<float>(d == 0 ? products : 2 * products);
    }
  }
  table.filters.push_back({table.rows.data() + begin, table.row_length,
                           static_cast<float>(noise_gain), static_cast<float>(slide_noise_gain),
                           static_cast<float>(residual_gain),
                           static_cast<float>(slide_residual_gain)});
}

ChannelEstFilters::Filter ChannelEstFilters::filter(size_t window_rbs, size_t model,
                                                    size_t snr) const noexcept {
  const size_t first_model = window_rbs == kMaxWindowRbs ? 0 : kRobustModel;
  return tables_[window_rbs - 1].filters[(model - first_model) * kSnrClasses + snr];
}

double ChannelEstFilters::shift_slope(size_t model, size_t shift) const noexcept {
  const double part = static_cast<double>(shift) / kShifts - 0.5;
  return -2 * std::numbers::pi * static_cast<double>(kPilotSpacing) * kSubcarrierSpacingHz * part *
         kModels[model].span_ns * 1e-9;
}

ChannelEstFilters::Search ChannelEstFilters::search(
    size_t model, size_t snr, std::span<const cf32> correlation) const noexcept {
  const LagWeights& lags = lag_weights_[model * kSnrClasses + snr];
  // With x[d] = weight[d] correlation[d]: the sum of Re(x[d] e^(-j phase)).
  std::array<cf32, kMaxWindow> weighted{};
  for (size_t d = 0; d < kMaxWindow; ++d) {
    weighted[d] = correlation[d] * lags.weight[d];
  }
  Search result{};
  channel_est_kernels().project(weighted.data(), shift_tables_[model][0][0].data(), kMaxWindow,
                                result.residual.data());
  result.noise_residual = lags.weight[0];
  result.own_weight = lags.own_weight;
  return result;
}

}  // namespace gstack::phy::detail
