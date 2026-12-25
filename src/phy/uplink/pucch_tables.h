#pragma once

// What PucchReceiver computes at start-up. Internal to uplink/ and its tests.

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "common/rt/rt_path.h"
#include "common/types.h"

namespace gstack::phy::detail {

inline constexpr size_t kMaxPucchRx = 2;  // ConfigRequest.n_rx (phy.md 6.3)
inline constexpr size_t kMaxPucch1Symbols = 14;

// --- Decision thresholds -------------------------------------------------------------------------
//
// Noise in n independent complex values of equal variance: their energy is a gamma variable of
// order n. All decisions compare energies of orthogonal parts of what was received, so their false
// alarm rates have a closed form and hold for every level and every number of values.

// The t for which P((X / a) / (Y / b) > t) = probability, X and Y: energies of a and b complex
// values of noise. It is the quantile of the F distribution with 2a and 2b degrees of freedom.
double energy_ratio_threshold(size_t a, size_t b, double probability) noexcept;

// The t for which P(|x . u| > t |x|) = probability, x: n real values of noise, u: a unit vector.
double correlation_threshold(size_t n, double probability) noexcept;

// --- Delays --------------------------------------------------------------------------------------

// Delays of a channel around their middle: spread evenly over +-span_ns, and a small part of the
// power over +-kFloorNs, for the late paths of the channels of TS 38.104 V17.23.0 G.2.1.1.
struct DelaySpread {
  static constexpr double kFloorNs = 2600, kFloorPower = 0.05;
  double span_ns;
};
// Between two subcarriers of a channel of power 1. Real, because the delays are symmetric.
double delay_covariance(double subcarriers, DelaySpread spread) noexcept;

using Matrix = std::vector<std::vector<double>>;
struct Eigen {
  std::vector<double> values;
  Matrix vectors;
};
// Of a symmetric matrix, largest value first.
Eigen decompose(Matrix a);

// --- Formats 0 and 1 -----------------------------------------------------------------------------

// A resource block seen through the 12 cyclic shifts of its sequence is a plane: value s belongs to
// shift s. A signal with a delay does not keep to its own shift m. In first order its amplitude
// gets a slope over the subcarriers, which is orthogonal to the signal and spreads over all other
// shifts.
inline constexpr size_t kDelayModes = 8;
struct ShiftGeometry {
  // Of the slope of energy 1: its part in shift m + d is conj(slope[d]). slope[0] = 0.
  std::array<cf32, 12> slope{};
  // The eigenvectors of the covariance of a signal in shift s with delays of +-1500 ns, more than
  // the timing control leaves: its values at [m - s + 11], and the part of the power that each of
  // them has. The first one is almost the signal without a delay, the next ones are close to its
  // slope and curvature. They are real for the values times turn[m]: the phase of subcarrier 5.5,
  // the middle.
  std::array<std::array<float, 23>, kDelayModes> modes{};
  std::array<float, kDelayModes> mode_power{};
  std::array<cf32, 12> turn{};
  // The slope in the same terms, but for a factor -j.
  std::array<float, 23> turned_slope{};
  // The sum over the lower half of the subcarriers is value m / 2 plus the sum over the odd d of
  // half[d] times value m + d; over the upper half it is the difference.
  std::array<cf32, 12> half{};
};
ShiftGeometry make_shift_geometry() noexcept;

// --- Format 1 ------------------------------------------------------------------------------------

inline constexpr size_t kMaxSpreading = 7;
// conj(w_i(m)) at [N_SF - 1][i][m], TS 38.211 V17.11.0 Table 6.3.2.4.1-2.
using SpreadingTable =
    std::array<std::array<std::array<cf32, kMaxSpreading>, kMaxSpreading>, kMaxSpreading>;
SpreadingTable make_spreading_table() noexcept;

}  // namespace gstack::phy::detail
