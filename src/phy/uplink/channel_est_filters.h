#pragma once

// Filters that smooth the least squares estimates over frequency and fill in the subcarriers
// between the pilots. Internal to uplink/ and its tests.
//
// Each filter is the linear MMSE estimate of the channel from the pilots of a window of whole
// resource blocks, for one model of the delays and one SNR. The delay spectra of the models are
// symmetric, so the coefficients are real: the pilots have to be turned to the middle of the
// spectrum before. A window has one row of coefficients for each subcarrier. The first and the last
// ones serve the edges of an allocation, those of its middle pilot slide over the rest.

#include <array>
#include <cstddef>
#include <span>
#include <vector>

#include "common/rt/rt_path.h"
#include "common/types.h"
#include "phy/common/resource_grid.h"
#include "phy/uplink/channel_est_kernels.h"

namespace gstack::phy::detail {

inline constexpr size_t kPilotsPerRb = kSubcarriersPerRb / kPilotSpacing;

// The normal equations of the linear MMSE estimates. matrix: n x n, row after row, symmetric and
// positive definite; its lower triangle becomes L with L L^T = matrix, the rest is not used.
GSTACK_RT void cholesky(std::span<double> matrix, size_t n) noexcept;
// b, of n elements, becomes x with L L^T x = b.
GSTACK_RT void solve_cholesky(std::span<const double> lower, std::span<double> b) noexcept;

// Power spread evenly over delays from -span / 2 to span / 2, and a part of it, floor, over
// kFloorSpanNs.
struct DelayModel {
  double span_ns, floor;
};

class ChannelEstFilters {
 public:
  static constexpr double kFloorSpanNs = 5000;
  // The last one is for whatever cannot be measured: most of the power within 0.4 us and weak late
  // paths. It loses little on any of the channels of TS 38.104 V17.23.0 G.2.1.1. The others fit
  // these channels better but fail on a wider one.
  static constexpr std::array<DelayModel, 6> kModels = {
      {{100, 0}, {400, 0}, {900, 0}, {1600, 0}, {2800, 0}, {400, 0.03}}};
  static constexpr size_t kRobustModel = kModels.size() - 1;
  // SNR of the pilots for which the filters are made; 6 dB apart, half of that costs next to
  // nothing.
  static constexpr size_t kSnrClasses = 9;
  static constexpr double kFirstSnrDb = -8, kSnrStepDb = 6;

  static constexpr size_t kMaxWindowRbs = 4;
  static constexpr size_t kMaxWindow = kMaxWindowRbs * kPilotsPerRb;  // pilots

  ChannelEstFilters();
  // Its filters point into its tables.
  ChannelEstFilters(const ChannelEstFilters&) = delete;
  ChannelEstFilters& operator=(const ChannelEstFilters&) = delete;
  ~ChannelEstFilters() = default;

  struct Filter {
    // kPilotSpacing * pilots + 1 rows of row_length coefficients: for the subcarriers -1, 0, 1, ...
    // from the first pilot of the window on.
    const float* rows;
    size_t row_length;
    // Sums over all rows of the window but the first, and over the rows of the middle pilot alone:
    float noise_gain, slide_noise_gain;  // of the squares of the coefficients
    // of the noise power, in units of that of a pilot, in the difference between pilots and output
    float residual_gain, slide_residual_gain;
  };
  // Windows below kMaxWindowRbs exist for kRobustModel only.
  GSTACK_RT Filter filter(size_t window_rbs, size_t model, size_t snr) const noexcept;

  struct Search {
    std::array<float, kShifts> residual;  // power of pilot minus output at the middle rows
    float noise_residual;                 // the same for pilots that are noise of power 1
    float own_weight;                     // coefficient of a pilot in its own output
  };
  // What the filters of a model would leave of pilots with the given autocorrelation of
  // kMaxWindow lags, if the middle of their spectrum was shift_slope(model, i) away from
  // phase 0.
  GSTACK_RT Search search(size_t model, size_t snr,
                          std::span<const cf32> correlation) const noexcept;
  // Phase per pilot, in radians; the shifts are kShifts steps of span / kShifts around 0.
  GSTACK_RT double shift_slope(size_t model, size_t shift) const noexcept;

 private:
  struct Table {
    size_t row_length = 0;
    AlignedVector<float> rows;  // of one filter after the other
    std::vector<Filter> filters;
  };
  // Of the middle pilot, window kMaxWindowRbs: weight of the lags of the autocorrelation in the
  // power of pilot minus output.
  struct LagWeights {
    std::array<float, kMaxWindow> weight;
    float own_weight;
  };
  // Cosine and sine of the phase that a shift gives to a lag: [lag][cosine or sine][shift].
  using ShiftTable = std::array<std::array<std::array<float, kShifts>, 2>, kMaxWindow>;

  static void design(Table& table, size_t n_pilots, const DelayModel& model, double snr_db,
                     LagWeights& lags);

  std::array<Table, kMaxWindowRbs> tables_;  // by the size of the window - 1
  std::vector<LagWeights> lag_weights_;      // by model and SNR
  std::vector<ShiftTable> shift_tables_;     // by model
};

}  // namespace gstack::phy::detail
