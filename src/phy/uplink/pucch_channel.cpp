#include "phy/uplink/pucch_channel.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <numeric>
#include <utility>

#include "phy/sequences/gold.h"
#include "phy/sequences/reference_signals.h"
#include "phy/uplink/pucch_kernels.h"

namespace gstack::phy::detail {
namespace {

constexpr double kSubcarrierSpacingHz = 30e3;

// In every OFDM symbol the DM-RS are on the subcarriers k = 3 m + 1, the data on the others:
// TS 38.211 V17.11.0 6.4.1.3.2.2.
double pilot_subcarrier(size_t m) noexcept { return static_cast<double>(3 * m + 1); }
double data_subcarrier(size_t j) noexcept {
  const size_t k = (3 * j + 1) / 2;
  return static_cast<double>(k);
}

constexpr double kPilotSpacingHz = 3 * kSubcarrierSpacingHz;
// Phase between two pilots.
constexpr float kRadiansPerNs = static_cast<float>(2 * std::numbers::pi * kPilotSpacingHz * 1e-9);

// Both symbols together make one estimate.
bool is_joint(const PucchLayout& layout) noexcept {
  return layout.n_symbols == 2 && layout.n_hops == 1;
}
size_t count_estimates(const PucchLayout& layout) noexcept {
  return is_joint(layout) ? 1 : layout.n_symbols;
}

Matrix pilot_covariance(size_t n_pilots, DelaySpread spread) {
  Matrix pilots(n_pilots, std::vector<double>(n_pilots));
  for (size_t i = 0; i < n_pilots; ++i) {
    for (size_t j = 0; j < n_pilots; ++j) {
      pilots[i][j] = delay_covariance(pilot_subcarrier(i) - pilot_subcarrier(j), spread);
    }
  }
  return pilots;
}

float energy_of(std::span<const cf32> values) noexcept {
  float sum = 0;
  for (const cf32 value : values) {
    sum += std::norm(value);
  }
  return sum;
}

}  // namespace

DelayBasis make_delay_basis(size_t n_rb, DelaySpread spread, double signal_part, double flat_part,
                            size_t extra) {
  const size_t n_pilots = 4 * n_rb;
  const Eigen eigen = decompose(pilot_covariance(n_pilots, spread));
  size_t signal_dims = 0;
  double captured = 0;
  double flat = 0;  // the same for a channel without any spread
  while (captured < signal_part * static_cast<double>(n_pilots) || flat < flat_part) {
    const std::vector<double>& vector = eigen.vectors[signal_dims];
    const double sum = std::accumulate(vector.begin(), vector.end(), 0.0);
    flat += sum * sum / static_cast<double>(n_pilots);
    captured += eigen.values[signal_dims++];
  }
  const size_t rank = std::min((signal_dims + extra + 3) / 4 * 4, n_pilots);
  AlignedVector<float> analysis(n_pilots * rank);
  std::vector<float> eigenvalue(rank);
  for (size_t i = 0; i < rank; ++i) {
    eigenvalue[i] = static_cast<float>(eigen.values[i]);
    for (size_t m = 0; m < n_pilots; ++m) {
      analysis[m * rank + i] = static_cast<float>(eigen.vectors[i][m]);
    }
  }
  return {.rank = rank,
          .signal_dims = signal_dims,
          .analysis = std::move(analysis),
          .eigenvalue = std::move(eigenvalue)};
}

Format2Filter make_format2_filter(size_t n_rb) {
  // Fits the channels of TS 38.104 V17.23.0 G.2.1.1 and what find_center() leaves.
  const DelaySpread spread{.span_ns = 330};
  // Two more coordinates catch the edges of the delays, others would mostly add noise.
  DelayBasis basis = make_delay_basis(n_rb, spread, 0.95, 0.995, 2);
  const size_t n_data = 8 * n_rb;
  AlignedVector<float> synthesis(basis.rank * n_data);
  std::vector<float> data_power(basis.rank);
  for (size_t i = 0; i < basis.rank; ++i) {
    double power = 0;
    for (size_t j = 0; j < n_data; ++j) {
      double sum = 0;
      for (size_t m = 0; m < 4 * n_rb; ++m) {
        sum += delay_covariance(data_subcarrier(j) - pilot_subcarrier(m), spread) *
               static_cast<double>(basis.analysis[m * basis.rank + i]);
      }
      synthesis[i * n_data + j] = static_cast<float>(sum);
      power += sum * sum;
    }
    data_power[i] = static_cast<float>(power / static_cast<double>(n_data));
  }
  return {.basis = std::move(basis),
          .synthesis = std::move(synthesis),
          .data_power = std::move(data_power)};
}

PucchChannel::PucchChannel() {
  for (size_t w = 0; w < kWindows; ++w) {
    const double middle_ns = kFirstWindowNs + static_cast<double>(w) * kWindowDistanceNs;
    for (size_t m = 0; m < window_phases_[w].value.size(); ++m) {
      const double turns = static_cast<double>(m) * kPilotSpacingHz * middle_ns * 1e-9;
      window_phases_[w].value[m] = cf32(std::polar(1.0, 2 * std::numbers::pi * turns));
    }
  }
  for (size_t n_rb = 1; n_rb <= kMaxFormat2Rbs; ++n_rb) {
    filters_[n_rb - 1] = make_format2_filter(n_rb);
    GSTACK_ASSERT(filters_[n_rb - 1].basis.rank <= kMaxRank);
    // Few dimensions with most of the power tell a weak signal better from noise than many with all
    // of it.
    windows_[n_rb - 1] = make_delay_basis(n_rb, {.span_ns = 400}, 0.8, 0, 0);
  }
}

PucchChannel::Dimensions PucchChannel::dimensions(size_t n_rb, size_t n_antennas, size_t n_symbols,
                                                  size_t n_hops) const noexcept {
  const size_t n_estimates = n_symbols == 2 && n_hops == 1 ? 1 : n_symbols;
  const size_t signal = windows_[n_rb - 1].signal_dims * n_estimates * n_antennas;
  return {.signal = signal, .noise = 4 * n_rb * n_symbols * n_antennas - signal};
}

// The products of two pilots have the phase -2 pi 90 kHz times their distance times the delay. The
// answer starts with the delay 0 that the timing control aims at; then one distance after the other
// moves it, weighted by the information, the inverse of the variance. The answer from the shorter
// distances tells how often the phase of the next one has turned around.
float PucchChannel::find_center(const Products& products, float energy, size_t n,
                                size_t n_looks) noexcept {
  constexpr float kDelaySpreadNs = 700;
  constexpr float kPhaseSpread = kRadiansPerNs * kDelaySpreadNs;
  const auto looks = static_cast<float>(n_looks);
  const float power = energy / (static_cast<float>(n) * looks);
  const float signal = std::abs(products[1]) / (static_cast<float>(n - 1) * looks);
  const float noise = std::max({power - signal, 1e-4F * power, 1e-15F});
  float center = 0;
  float information = 1 / (kPhaseSpread * kPhaseSpread);
  for (size_t d = 1; d <= kDistances; ++d) {
    const auto distance = static_cast<float>(d);
    const auto n_products = static_cast<float>(n - d);
    const float mean = std::abs(products[d]) / (n_products * looks);
    // Across the direction of the mean: the products of noise with noise are independent of each
    // other. Those of the signal with the noise of a pilot appear twice, with opposite signs, but
    // for the pilots at both ends.
    const float ends = std::min(distance, n_products);
    const float variance =
        (signal * noise * ends / (n_products * n_products) + noise * noise / (2 * n_products)) /
        looks;
    const float more = distance * distance * mean * mean / variance;
    const cf32 rest = cmul(products[d], std::polar(1.0F, -distance * center));
    information += more;
    center += std::atan2(rest.imag(), rest.real()) / distance * more / information;
  }
  return center;
}

PucchChannel::Measured PucchChannel::measure(const ResourceGrid& grid, const PucchPdu& pdu,
                                             const PucchLayout& layout) noexcept {
  const PucchKernels& kernels = pucch_kernels();
  const size_t n = 4 * size_t{pdu.n_rb};
  const size_t n_antennas = grid.n_antennas();
  energy_ = 0;
  Products products{};
  for (size_t i = 0; i < layout.n_symbols; ++i) {
    const size_t l = pdu.start_symbol + i;
    const size_t hop = layout.hop_of(i);
    gold_qpsk(dmrs_c_init(layout.slot, static_cast<uint32_t>(l), pdu.dmrs_scrambling_id),
              4U * layout.first_crb[hop], 1, std::span(reference_.value).first(n));
    for (size_t a = 0; a < n_antennas; ++a) {
      cf32* const pilots = pilots_[i][a].value.data();
      kernels.match_pilots(grid.symbol(a, l).data() + layout.first_rb[hop] * kSubcarriersPerRb,
                           reference_.value.data(), pilots, pdu.n_rb);
      energy_ += kernels.energy(pilots, n);
      for (size_t d = 1; d <= kDistances; ++d) {
        products[d] += kernels.autocorrelate(pilots, n, d);
      }
    }
  }
  if (is_joint(layout)) {
    // The channel hardly changes from one symbol to the next: at the largest frequency offset of
    // phy.md 3.6, 380 Hz, by 5 degrees. This sum of both has the noise of one.
    for (size_t a = 0; a < n_antennas; ++a) {
      for (size_t m = 0; m < n; ++m) {
        pilots_[0][a].value[m] =
            (pilots_[0][a].value[m] + pilots_[1][a].value[m]) * (std::numbers::sqrt2_v<float> / 2);
      }
    }
  }

  const DelayBasis& window = windows_[pdu.n_rb - 1U];
  std::array<float, kWindows> in_window{};
  for (size_t e = 0; e < count_estimates(layout); ++e) {
    for (size_t a = 0; a < n_antennas; ++a) {
      const cf32* const pilots = pilots_[e][a].value.data();
      for (size_t w = 0; w < kWindows; ++w) {
        kernels.multiply(pilots, window_phases_[w].value.data(), rotated_.value.data(), n);
        kernels.combine(window.analysis.data(), rotated_.value.data(), n, coordinates_.value.data(),
                        window.rank);
        in_window[w] += energy_of(std::span(coordinates_.value).first(window.signal_dims));
      }
    }
  }
  const float signal = *std::max_element(in_window.begin(), in_window.end());
  const Dimensions dims = dimensions(pdu.n_rb, n_antennas, layout.n_symbols, layout.n_hops);
  Measured measured = powers_of(signal, dims);
  measured.ratio = signal / (static_cast<float>(dims.signal) * measured.noise);
  measured.timing_offset_ns = -std::atan2(products[1].imag(), products[1].real()) / kRadiansPerNs;
  measured.center = find_center(products, energy_, n, layout.n_symbols * n_antennas);
  return measured;
}

// signal: energy of dims.signal of the values with the energy energy_.
PucchChannel::Measured PucchChannel::powers_of(float signal, Dimensions dims) const noexcept {
  const auto n_signal = static_cast<float>(dims.signal);
  const auto n_noise = static_cast<float>(dims.noise);
  Measured measured{};
  // Rounding errors must not make the noise vanish or negative.
  measured.noise = std::max({energy_ - signal, 1e-6F * energy_, 1e-30F}) / n_noise;
  measured.signal = std::max(signal - n_signal * measured.noise, 0.0F) / (n_signal + n_noise);
  return measured;
}

float PucchChannel::equalize(const ResourceGrid& grid, const PucchPdu& pdu,
                             const PucchLayout& layout, Measured& measured,
                             std::span<cf32> symbols) noexcept {
  const PucchKernels& kernels = pucch_kernels();
  const Format2Filter& filter = filters_[pdu.n_rb - 1U];
  const DelayBasis& basis = filter.basis;
  const size_t n = 4 * size_t{pdu.n_rb};
  const size_t n_data = 8 * size_t{pdu.n_rb};
  const size_t n_antennas = grid.n_antennas();
  const size_t n_estimates = count_estimates(layout);

  // The estimate is that of the channel without the middle delay, so the data lose it too.
  const cf32 pilot_step = std::polar(1.0F, -measured.center);
  const cf32 data_step = std::polar(1.0F, -measured.center / 3);
  std::array<PerAntenna<Coordinates>, kMaxFormat2Symbols> coordinates;
  float signal = 0;
  for (size_t e = 0; e < n_estimates; ++e) {
    for (size_t a = 0; a < n_antennas; ++a) {
      // The first pilot is on subcarrier 1.
      kernels.rotate(pilots_[e][a].value.data(), data_step, pilot_step, rotated_.value.data(), n);
      kernels.combine(basis.analysis.data(), rotated_.value.data(), n, coordinates[e][a].data(),
                      basis.rank);
      signal += energy_of(std::span(coordinates[e][a]).first(basis.signal_dims));
    }
  }
  const size_t n_signal = basis.signal_dims * n_estimates * n_antennas;
  const Measured powers = powers_of(
      signal, {.signal = n_signal, .noise = n * layout.n_symbols * n_antennas - n_signal});
  measured.signal = powers.signal;
  measured.noise = powers.noise;

  // Coordinate i is u_i^H h sqrt(gain) + noise for a channel h of power P: its part in the estimate
  // is synthesis_i / sqrt(gain) / (eigenvalue_i + noise / (gain P)).
  const float gain = is_joint(layout) ? 2 : 1;
  // The lower limit is far below the errors of the model, so that eigenvalues near 0 do no harm.
  const float noise_ratio =
      std::clamp(powers.noise / (gain * std::max(powers.signal, 1e-30F)), 1e-5F, 1e3F);
  Weights weight;  // NOLINT(cppcoreguidelines-pro-type-member-init)
  float explained = 0;
  for (size_t i = 0; i < basis.rank; ++i) {
    const float share = 1 / (basis.eigenvalue[i] + noise_ratio);
    explained += filter.data_power[i] * share;
    weight[i] = share / std::sqrt(gain);
  }

  std::fill_n(symbols.data(), layout.n_symbols * n_data, cf32{});
  for (size_t e = 0; e < n_estimates; ++e) {
    for (size_t a = 0; a < n_antennas; ++a) {
      for (size_t i = 0; i < basis.rank; ++i) {
        coordinates[e][a][i] *= weight[i];
      }
      kernels.combine(filter.synthesis.data(), coordinates[e][a].data(), basis.rank,
                      channel_.data(), n_data);
      for (size_t i = e; i < (is_joint(layout) ? layout.n_symbols : e + 1); ++i) {
        kernels.rotate(grid.symbol(a, pdu.start_symbol + i).data() +
                           layout.first_rb[layout.hop_of(i)] * kSubcarriersPerRb,
                       {1, 0}, data_step, received_.data(), pdu.n_rb * kSubcarriersPerRb);
        kernels.add_matched_data(received_.data(), channel_.data(), symbols.data() + i * n_data,
                                 pdu.n_rb);
      }
    }
  }
  // The error of the estimate acts as noise, because all data symbols have the power 1.
  return powers.noise + powers.signal * std::max(1 - explained, 0.0F);
}

}  // namespace gstack::phy::detail
