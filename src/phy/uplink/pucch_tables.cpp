#include "phy/uplink/pucch_tables.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <numbers>
#include <numeric>
#include <utility>

#include "phy/common/resource_grid.h"

namespace gstack::phy::detail {
namespace {

constexpr double kPi = std::numbers::pi;

// The argument at which a function that falls from 1 at low to 0 at high takes a value.
template <class Function>
double solve_falling(const Function& function, double value, double low, double high) noexcept {
  for (int step = 0; step < 60; ++step) {
    const double middle = (low + high) / 2;
    (function(middle) > value ? low : high) = middle;
  }
  return (low + high) / 2;
}

double sinc(double x) noexcept { return x == 0 ? 1 : std::sin(kPi * x) / (kPi * x); }

}  // namespace

double delay_covariance(double subcarriers, DelaySpread spread) noexcept {
  const double turns_per_ns = subcarriers * 30e3 * 1e-9;
  return (1 - DelaySpread::kFloorPower) * sinc(2 * spread.span_ns * turns_per_ns) +
         DelaySpread::kFloorPower * sinc(2 * DelaySpread::kFloorNs * turns_per_ns);
}

// Cyclic Jacobi rotations.
Eigen decompose(Matrix a) {
  const size_t n = a.size();
  Matrix v(n, std::vector<double>(n));
  for (size_t i = 0; i < n; ++i) {
    v[i][i] = 1;
  }
  const auto rotate = [](double c, double s, double& x, double& y) noexcept {
    const double old = x;
    x = c * old - s * y;
    y = s * old + c * y;
  };
  constexpr int kSweeps = 12;  // the error shrinks quadratically: far more than enough
  for (int sweep = 0; sweep < kSweeps; ++sweep) {
    for (size_t p = 0; p + 1 < n; ++p) {
      for (size_t q = p + 1; q < n; ++q) {
        if (std::abs(a[p][q]) < 1e-17) {
          continue;
        }
        const double theta = (a[q][q] - a[p][p]) / (2 * a[p][q]);
        const double t = std::copysign(1.0, theta) / (std::abs(theta) + std::hypot(theta, 1.0));
        const double c = 1 / std::hypot(t, 1.0);
        for (size_t k = 0; k < n; ++k) {
          rotate(c, t * c, a[k][p], a[k][q]);
        }
        for (size_t k = 0; k < n; ++k) {
          rotate(c, t * c, a[p][k], a[q][k]);
          rotate(c, t * c, v[p][k], v[q][k]);  // rows are the vectors
        }
      }
    }
  }
  std::vector<size_t> order(n);
  std::iota(order.begin(), order.end(), size_t{0});
  std::sort(order.begin(), order.end(), [&](size_t i, size_t j) { return a[i][i] > a[j][j]; });
  Eigen eigen;
  for (const size_t i : order) {
    eigen.values.push_back(a[i][i]);
    eigen.vectors.push_back(v[i]);
  }
  return eigen;
}

double energy_ratio_threshold(size_t a, size_t b, double probability) noexcept {
  // P(X / (X + Y) > g) for energies of a and b values: at most a - 1 of the events of a process
  // that ends with the b-th failure, (1 - g)^b sum over j < a of (b + j - 1 over j) g^j.
  const auto tail = [&](double g) noexcept {
    double term = 1;
    double sum = 1;
    for (size_t j = 1; j < a; ++j) {
      term *= g * static_cast<double>(b + j - 1) / static_cast<double>(j);
      sum += term;
    }
    return sum * std::pow(1 - g, static_cast<double>(b));
  };
  const double g = solve_falling(tail, probability, 0, 1);
  return g * static_cast<double>(b) / ((1 - g) * static_cast<double>(a));
}

double correlation_threshold(size_t n, double probability) noexcept {
  // The cosine c of the angle to a random direction in n dimensions has a density proportional to
  // sin^(n - 2) over the angle. Simpson's rule.
  const auto area = [&](double from) noexcept {
    constexpr int kSteps = 400;
    const double width = (kPi / 2 - from) / kSteps;
    double sum = 0;
    for (int i = 0; i <= kSteps; ++i) {
      const double weight = i == 0 || i == kSteps ? 1 : i % 2 == 1 ? 4 : 2;
      sum += weight * std::pow(std::cos(from + i * width), static_cast<double>(n - 2));
    }
    return sum * width / 3;
  };
  // from: angle to the plane across u, so that its sine is the correlation.
  const double all = area(0);
  return std::sin(solve_falling([&](double from) noexcept { return area(from) / all; }, probability,
                                0, kPi / 2));
}

ShiftGeometry make_shift_geometry() noexcept {
  ShiftGeometry geometry{};
  for (size_t d = 1; d < kSubcarriersPerRb; ++d) {
    std::complex<double> slope{};
    std::complex<double> half{};
    for (size_t k = 0; k < kSubcarriersPerRb; ++k) {
      const std::complex<double> phase =
          std::polar(1.0, 2 * kPi * static_cast<double>(d * k % 12) / 12);
      // The squares of k - 5.5 add up to 143.
      slope += (static_cast<double>(k) - 5.5) / std::sqrt(143.0 * 12) * phase;
      half += k < 6 ? phase / 12.0 : 0;
    }
    geometry.slope[d] = cf32(slope);
    geometry.half[d] = d % 2 == 1 ? cf32(half) : cf32{};
  }

  constexpr DelaySpread kSpread{.span_ns = 1500};
  Matrix covariance(kSubcarriersPerRb, std::vector<double>(kSubcarriersPerRb));
  for (size_t k = 0; k < kSubcarriersPerRb; ++k) {
    for (size_t n = 0; n < kSubcarriersPerRb; ++n) {
      covariance[k][n] = delay_covariance(static_cast<double>(k) - static_cast<double>(n), kSpread);
    }
  }
  const Eigen eigen = decompose(std::move(covariance));
  for (size_t i = 0; i < geometry.turned_slope.size(); ++i) {
    // Odd vectors and the slope only have a sine, even ones only a cosine.
    std::array<double, kDelayModes> modes{};
    double slope = 0;
    for (size_t k = 0; k < kSubcarriersPerRb; ++k) {
      const double phase =
          2 * kPi * (static_cast<double>(i) - 11) * (static_cast<double>(k) - 5.5) / 12;
      slope += (static_cast<double>(k) - 5.5) / std::sqrt(143.0 * 12) * std::sin(phase);
      for (size_t j = 0; j < kDelayModes; ++j) {
        modes[j] += eigen.vectors[j][k] / std::sqrt(12.0) *
                    (j % 2 == 0 ? std::cos(phase) : std::sin(phase));
      }
    }
    geometry.turned_slope[i] = static_cast<float>(slope);
    for (size_t j = 0; j < kDelayModes; ++j) {
      geometry.modes[j][i] = static_cast<float>(modes[j]);
    }
  }
  for (size_t j = 0; j < kDelayModes; ++j) {
    geometry.mode_power[j] = static_cast<float>(eigen.values[j] / 12);
  }
  for (size_t m = 0; m < geometry.turn.size(); ++m) {
    geometry.turn[m] = cf32(std::polar(1.0, 2 * kPi * 5.5 * static_cast<double>(m) / 12));
  }
  return geometry;
}

SpreadingTable make_spreading_table() noexcept {
  SpreadingTable table{};
  for (size_t n = 1; n <= kMaxSpreading; ++n) {
    for (size_t i = 0; i < n; ++i) {
      for (size_t m = 0; m < n; ++m) {
        // The sequences are those of a DFT but for N_SF = 4, which has Walsh sequences:
        // 0000, 0202, 0022, 0220.
        constexpr size_t kWalsh[4][4] = {{0, 0, 0, 0}, {0, 2, 0, 2}, {0, 0, 2, 2}, {0, 2, 2, 0}};
        const size_t phi = n == 4 ? kWalsh[i][m] : i * m % n;
        const double phase = -2 * kPi * static_cast<double>(phi) / static_cast<double>(n);
        table[n - 1][i][m] = {static_cast<float>(std::cos(phase)),
                              static_cast<float>(std::sin(phase))};
      }
    }
  }
  return table;
}

}  // namespace gstack::phy::detail
