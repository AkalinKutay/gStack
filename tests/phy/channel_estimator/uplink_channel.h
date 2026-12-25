#pragma once

// Channel between a transmitted and a received resource grid, computed in double precision for each
// subcarrier and OFDM symbol, and transmissions with known data.

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <random>
#include <span>
#include <utility>
#include <vector>

#include "common/types.h"
#include "phy/common/resource_grid.h"
#include "phy/sequences/gold.h"
#include "phy/sequences/reference_signals.h"
#include "phy/uplink/channel_estimator.h"

namespace gstack::phy::test {

using cf64 = std::complex<double>;

inline constexpr double kPi = std::numbers::pi;
inline constexpr double kSubcarrierHz = 30e3;
// Useful part and cyclic prefix, (2048 + 144) kappa T_c / 2: TS 38.211 V17.11.0 5.3.1.
inline constexpr double kSymbolSeconds = 2192.0 / (30e3 * 2048);

struct Path {
  double delay_ns, power_db;
};

// TS 38.104 V17.23.0 Tables G.2.1.1-2, -3 and -4.
inline constexpr std::array<Path, 12> kTdlA30 = {{{0, -15.5},
                                                  {10, 0},
                                                  {15, -5.1},
                                                  {20, -5.1},
                                                  {25, -9.6},
                                                  {50, -8.2},
                                                  {65, -13.1},
                                                  {75, -11.5},
                                                  {105, -11.0},
                                                  {135, -16.2},
                                                  {150, -16.6},
                                                  {290, -26.2}}};
inline constexpr std::array<Path, 12> kTdlB100 = {{{0, 0},
                                                   {10, -2.2},
                                                   {20, -0.6},
                                                   {30, -0.6},
                                                   {35, -0.3},
                                                   {45, -1.2},
                                                   {55, -5.9},
                                                   {120, -2.2},
                                                   {170, -0.8},
                                                   {245, -6.3},
                                                   {330, -7.5},
                                                   {480, -7.1}}};
inline constexpr std::array<Path, 12> kTdlC300 = {{{0, -6.9},
                                                   {65, 0},
                                                   {70, -7.7},
                                                   {190, -2.5},
                                                   {195, -2.4},
                                                   {200, -9.9},
                                                   {240, -8.0},
                                                   {325, -6.6},
                                                   {520, -7.1},
                                                   {1045, -13.0},
                                                   {1510, -14.2},
                                                   {2595, -16.0}}};

struct ChannelSpec {
  std::span<const Path> paths;  // empty: one path of constant power
  double doppler_hz = 0;
  double delay_ns = 0;  // of all paths, on top of their own
  double cfo_hz = 0;
};

// Frequency response h[symbol][subcarrier] of one antenna, mean power 1. Every path is a sum of 16
// waves from evenly spread directions with random phases (Clarke's model).
class Response {
 public:
  Response(const ChannelSpec& spec, size_t n_subcarriers, std::mt19937_64& random)
      : n_subcarriers_(n_subcarriers), h_(kSymbolsPerSlot * n_subcarriers) {
    constexpr size_t kWaves = 16;
    std::uniform_real_distribution<double> angle(0, 2 * kPi);
    const std::array<Path, 1> single = {{{0, 0}}};
    const bool fading = !spec.paths.empty();
    const std::span<const Path> paths = fading ? spec.paths : std::span<const Path>(single);
    double total = 0;
    for (const Path& path : paths) {
      total += std::pow(10, path.power_db / 10);
    }
    for (const Path& path : paths) {
      std::array<double, kWaves> phase{};
      std::array<double, kWaves> turn{};
      const size_t n_waves = fading ? kWaves : 1;
      const double direction = angle(random) / kWaves;
      for (size_t w = 0; w < n_waves; ++w) {
        phase[w] = angle(random);
        const double doppler =
            spec.doppler_hz * std::cos(direction + 2 * kPi * static_cast<double>(w) / kWaves);
        turn[w] = 2 * kPi * kSymbolSeconds * (fading ? doppler : 0);
      }
      const double amplitude =
          std::sqrt(std::pow(10, path.power_db / 10) / total / static_cast<double>(n_waves));
      const cf64 step =
          std::polar(1.0, -2 * kPi * kSubcarrierHz * (path.delay_ns + spec.delay_ns) * 1e-9);
      for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
        const auto time = static_cast<double>(l);
        cf64 gain{};
        for (size_t w = 0; w < n_waves; ++w) {
          gain += std::polar(amplitude, phase[w] + turn[w] * time);
        }
        gain *= std::polar(1.0, 2 * kPi * spec.cfo_hz * kSymbolSeconds * time);
        for (size_t k = 0; k < n_subcarriers; ++k) {
          h_[l * n_subcarriers + k] += gain;
          gain *= step;
        }
      }
    }
  }

  // h: [symbol][subcarrier]
  Response(size_t n_subcarriers, std::vector<cf64> h)
      : n_subcarriers_(n_subcarriers), h_(std::move(h)) {}

  cf64 at(size_t l, size_t k) const { return h_[l * n_subcarriers_ + k]; }
  void replace_from(size_t first_symbol, const Response& other) {
    const auto begin = static_cast<std::ptrdiff_t>(first_symbol * n_subcarriers_);
    std::copy(other.h_.begin() + begin, other.h_.end(), h_.begin() + begin);
  }

 private:
  size_t n_subcarriers_;
  std::vector<cf64> h_;
};

// Grid of one antenna times a response, plus noise of the given power per resource element.
inline void receive(const ResourceGrid& sent, std::span<const Response> responses, double noise_var,
                    std::mt19937_64& random, ResourceGrid& received) {
  std::normal_distribution<double> noise(0, std::sqrt(noise_var / 2));
  for (size_t a = 0; a < received.n_antennas(); ++a) {
    for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
      const std::span<const cf32> in = sent.symbol(0, l);
      const std::span<cf32> out = received.symbol(a, l);
      for (size_t k = 0; k < in.size(); ++k) {
        cf64 value = responses[a].at(l, k) * cf64(in[k]);
        if (noise_var > 0) {
          value += cf64{noise(random), noise(random)};
        }
        out[k] = cf32(value);
      }
    }
  }
}

// The channel that the equalizer uses in symbol l, put together from the parts of the estimate.
inline std::vector<cf64> estimated_channel(const ChannelEstimate& estimate, size_t antenna,
                                           size_t l) {
  const ChannelEstimate::Hop& hop = *estimate.hop_of(l);
  const ChannelEstimate::SymbolWeights& weights = estimate.weights(l);
  std::vector<cf64> h(estimate.channel(antenna, 0).size());
  for (size_t i = 0; i < hop.n_dmrs; ++i) {
    const std::span<const cf32> part = estimate.channel(antenna, hop.first_dmrs + i);
    for (size_t k = 0; k < h.size(); ++k) {
      h[k] += static_cast<double>(weights.weight[i]) * cf64(part[k]) *
              std::conj(cf64(weights.rotation));
    }
  }
  return h;
}

// The subcarriers of the grid that carry the signal in one hop, ascending.
inline std::vector<size_t> subcarriers_of(const UplinkSignal& signal, const UplinkHop& hop) {
  std::vector<size_t> subcarriers;
  for (const RbBlock& block : signal.blocks) {
    const size_t first = static_cast<size_t>(block.first_rb + hop.rb_shift) * kSubcarriersPerRb;
    for (size_t k = 0; k < block.n_rb * kSubcarriersPerRb; ++k) {
      subcarriers.push_back(first + k);
    }
  }
  return subcarriers;
}

// The subcarriers of the grid with data in one OFDM symbol, ascending.
inline std::vector<size_t> data_positions(const UplinkSignal& signal, size_t l) {
  std::vector<size_t> positions;
  for (const UplinkHop& hop : signal.hops) {
    if (l < hop.first_symbol || l >= size_t{hop.first_symbol} + hop.n_symbols) {
      continue;
    }
    const bool with_dmrs = (uint32_t{hop.dmrs_symbol_mask} >> l & 1U) != 0;
    if (with_dmrs && signal.n_cdm_groups_no_data == 2) {
      continue;
    }
    for (const size_t k : subcarriers_of(signal, hop)) {
      if (!with_dmrs || k % 2 != signal.dmrs_port / 2U) {
        positions.push_back(k);
      }
    }
  }
  return positions;
}

// Fills the allocation: DM-RS as in TS 38.211 V17.11.0 6.4.1.1, data of random QPSK.
inline void send_qpsk(const UplinkSignal& signal, std::mt19937_64& random, ResourceGrid& grid) {
  const double amplitude = signal.n_cdm_groups_no_data == 2 ? std::pow(10, 3 / 20.0) : 1;
  std::vector<cf32> dmrs(6 * grid.n_rb());
  grid.clear();
  for (const UplinkHop& hop : signal.hops) {
    const std::vector<size_t> subcarriers = subcarriers_of(signal, hop);
    for (size_t l = hop.first_symbol; l < size_t{hop.first_symbol} + hop.n_symbols; ++l) {
      const std::span<cf32> symbol = grid.symbol(0, l);
      const bool with_dmrs = (uint32_t{hop.dmrs_symbol_mask} >> l & 1U) != 0;
      if (with_dmrs) {
        const uint32_t c_init = dmrs_c_init(signal.slot, static_cast<uint32_t>(l),
                                            signal.dmrs_scrambling_id, signal.n_scid);
        gold_qpsk(c_init, 6U * signal.grid_start_crb, static_cast<float>(amplitude), dmrs);
      }
      for (const size_t k : subcarriers) {
        if (with_dmrs && k % 2 == signal.dmrs_port / 2U) {
          const size_t m = k / 2;
          symbol[k] = signal.dmrs_port % 2 == 1 && m % 2 == 1 ? -dmrs[m] : dmrs[m];
        } else if (!with_dmrs || signal.n_cdm_groups_no_data == 1) {
          const uint64_t bits = random();
          symbol[k] = {(bits & 1) != 0 ? 0.70710678F : -0.70710678F,
                       (bits & 2) != 0 ? 0.70710678F : -0.70710678F};
        }
      }
    }
  }
}

}  // namespace gstack::phy::test
