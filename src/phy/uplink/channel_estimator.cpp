#include "phy/uplink/channel_estimator.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <numbers>

#include "common/simd/cpu.h"
#include "phy/sequences/gold.h"
#include "phy/sequences/reference_signals.h"
#include "phy/uplink/channel_est_kernels.h"

namespace gstack::phy {
namespace detail {
namespace {

struct KernelList {
  std::array<const ChannelEstKernels*, 2> table{};
  size_t size = 0;
};

const KernelList& runnable() noexcept {
  static const KernelList list = [] {
    KernelList kernels;
    kernels.table[kernels.size++] = &scalar::kChannelEst;
#if GSTACK_HAVE_AVX2
    if (simd::cpu().avx2) {
      kernels.table[kernels.size++] = &avx2::kChannelEst;
    }
#endif
    return kernels;
  }();
  return list;
}

// Before main(): the first call on a real-time thread must not read the environment.
[[maybe_unused]] const ChannelEstKernels& at_startup = channel_est_kernels();

}  // namespace

std::span<const ChannelEstKernels* const> runnable_channel_est_kernels() noexcept {
  return std::span(runnable().table).first(runnable().size);
}

const ChannelEstKernels& channel_est_kernels() noexcept {
  static const ChannelEstKernels& chosen = *runnable().table[runnable().size - 1];
  return chosen;
}

}  // namespace detail

namespace {

using detail::cf64;
using detail::ChannelEstFilters;
using detail::ChannelEstKernels;
using detail::kPilotSpacing;
using detail::kPilotsPerRb;

constexpr size_t kLags = ChannelEstFilters::kMaxWindow;
constexpr double kPi = std::numbers::pi;
constexpr double kPilotSpacingHz = 30e3 * kPilotSpacing;
// From one OFDM symbol to the next: 2048 kappa + 144 kappa samples of T_c / 2, TS 38.211 V17.11.0
// 5.3.1. The longer cyclic prefix of symbol 0 lies before its useful part.
constexpr double kSymbolSeconds = (2048 + 144) / (2 * 15e3 * 2048);

// beta_DMRS^2 where no data share the symbols of the DM-RS, 3 dB: TS 38.214 V17.16.0 Table 6.2.2-1.
constexpr double kDmrsBoost = 1.99526231496888;

// Expected spread of the delay against the FFT window and of the carrier frequency offset, for
// measurements that are mostly noise: a few resource blocks at a low SNR. TS 38.101-1 V17.23.0
// 6.4.1 allows the UE 0.1 ppm, 380 Hz at 3.8 GHz; the prefix leaves room for +-1.17 us
// (phy.md 3.1), which as an even distribution has the spread 1.17 us / sqrt(3).
constexpr double kDelaySpreadSeconds = 0.7e-6;
constexpr double kCfoSpreadHz = 270;
// Bounds what is measured from few pilots; 300 km/h at 3.6 GHz.
constexpr double kMaxDopplerHz = 1000;

// A block shorter than this does not tell more about its delays than kRobustModel assumes.
constexpr size_t kMinSearchRbs = 6;
// Neither does a longer one with an SNR of the pilots up to 1 dB, or 7 dB below kManyRbs.
constexpr size_t kMaxBlindSnrClass = 1;
constexpr size_t kManyRbs = 20;
// More of them do not improve the choice noticeably: two DM-RS symbols of 20 MHz, one of 40 MHz.
constexpr size_t kEnoughPilots = 600;
// Distances of pilots, 1 to this one, whose phases show the middle of the delays. In noise the
// phases at longer ones lose count of their turns, and with many paths they do not grow evenly.
constexpr size_t kCenterLags = 3;

cf64 unit(double phase) noexcept { return {std::cos(phase), std::sin(phase)}; }
double phase_of(cf32 value) noexcept {
  return std::atan2(static_cast<double>(value.imag()), static_cast<double>(value.real()));
}

// The slope of a straight line through 0 and the phases of correlation[d] at d = 1, 2, ... Each
// slope from the shorter distances tells how often the phase at the next one has turned around.
struct Slope {
  double value;   // radians per step
  double weight;  // sum of |correlation[d]| d^2
};
Slope fit_slope(std::span<const cf32> correlation) noexcept {
  Slope slope{0, 0};
  double sum = 0;
  for (size_t d = 1; d < correlation.size(); ++d) {
    if (correlation[d] == cf32{}) {
      continue;  // no DM-RS symbols at this distance
    }
    const auto distance = static_cast<double>(d);
    const cf32 rest = cmul(correlation[d], cf32(unit(-slope.value * distance)));
    const double weight = static_cast<double>(std::abs(rest)) * distance;
    sum += weight * (slope.value * distance + phase_of(rest));
    slope.weight += weight * distance;
    slope.value = sum / slope.weight;
  }
  return slope;
}

// Part of a measured value to believe if 0 +- spread was expected: the mean of the normal
// distribution that is left. variance: of the measurement.
double trust(double variance, double spread) noexcept {
  return spread * spread / (spread * spread + variance);
}

size_t snr_class(double signal, double noise, double rounding) noexcept {
  const double snr_db = 10 * std::log10(std::max(signal, 0.01 * noise) / noise);
  const double step = (snr_db - ChannelEstFilters::kFirstSnrDb) / ChannelEstFilters::kSnrStepDb;
  return static_cast<size_t>(
      std::clamp(step + rounding, 0.0, static_cast<double>(ChannelEstFilters::kSnrClasses - 1)));
}

// Noise must never look like nothing at all, or it cancels out of the quotients below.
constexpr double kMinNoise = 1e-12;  // of the received power

}  // namespace

ChannelEstimate::ChannelEstimate(size_t max_antennas, size_t max_n_rb)
    : max_antennas_(max_antennas),
      max_n_rb_(max_n_rb),
      // Whole cache lines, so that every symbol starts on one.
      pilot_stride_((kPilotsPerRb * max_n_rb + 7) / 8 * 8),
      channel_stride_((kSubcarriersPerRb * max_n_rb + 7) / 8 * 8),
      pilots_(max_antennas * kMaxDmrsSymbols * pilot_stride_),
      channel_(max_antennas * kMaxDmrsSymbols * channel_stride_) {}

const ChannelEstimate::Hop* ChannelEstimate::hop_of(size_t l) const noexcept {
  for (const Hop& hop : hops_) {
    if (l >= hop.layout.first_symbol &&
        l < size_t{hop.layout.first_symbol} + hop.layout.n_symbols) {
      return &hop;
    }
  }
  return nullptr;
}

ChannelEstimator::ChannelEstimator(size_t max_n_rb)
    : reference_(kPilotsPerRb * max_n_rb), centered_(kPilotsPerRb * max_n_rb + detail::kRowUnit) {}

void ChannelEstimator::estimate(const ResourceGrid& grid, const UplinkSignal& signal,
                                ChannelEstimate& out) noexcept {
  match_pilots(grid, signal, out);
  const Smoothing smoothing = choose_filter(out);
  const SmoothingNoise noise = smooth(smoothing, out);
  combine_symbols(smoothing, noise, out);
}

void ChannelEstimator::match_pilots(const ResourceGrid& grid, const UplinkSignal& signal,
                                    ChannelEstimate& out) noexcept {
  // TS 38.211 V17.11.0 Table 6.4.1.1.3-1: ports 2 and 3 use the odd subcarriers, ports 1 and 3
  // alternate in sign.
  out.dmrs_offset_ = static_cast<uint8_t>(signal.dmrs_port / 2);
  const bool alternating = signal.dmrs_port % 2 == 1;
  out.data_beside_dmrs_ = signal.n_cdm_groups_no_data == 1;
  const auto amplitude = static_cast<float>(out.data_beside_dmrs_ ? 1 : 1 / std::sqrt(kDmrsBoost));

  out.blocks_ = signal.blocks;
  out.n_antennas_ = grid.n_antennas();
  size_t n_rb = 0;
  for (const RbBlock& block : signal.blocks) {
    n_rb += block.n_rb;
  }
  out.n_pilots_ = kPilotsPerRb * n_rb;
  out.n_subcarriers_ = kSubcarriersPerRb * n_rb;
  GSTACK_ASSERT(n_rb > 0 && n_rb <= out.max_n_rb_ && out.n_antennas_ <= out.max_antennas_ &&
                out.n_pilots_ <= reference_.size());

  out.hops_.clear();
  out.n_dmrs_symbols_ = 0;
  for (const UplinkHop& layout : signal.hops) {
    const uint32_t symbols =
        layout.dmrs_symbol_mask & (((1U << layout.n_symbols) - 1U) << layout.first_symbol);
    const auto n_dmrs = static_cast<uint8_t>(std::popcount(symbols));
    GSTACK_ASSERT(n_dmrs > 0 && out.n_dmrs_symbols_ + n_dmrs <= kMaxDmrsSymbols);
    out.hops_.push_back({layout, static_cast<uint8_t>(out.n_dmrs_symbols_), n_dmrs});
    for (uint32_t rest = symbols; rest != 0; rest &= rest - 1) {
      const auto l = static_cast<uint8_t>(std::countr_zero(rest));
      const size_t index = out.n_dmrs_symbols_++;
      out.dmrs_symbols_[index] = l;
      const uint32_t c_init = dmrs_c_init(signal.slot, l, signal.dmrs_scrambling_id, signal.n_scid);
      size_t at = 0;
      for (const RbBlock& block : signal.blocks) {
        const auto first_rb = static_cast<size_t>(block.first_rb + layout.rb_shift);
        const size_t n = kPilotsPerRb * block.n_rb;
        GSTACK_ASSERT(first_rb + block.n_rb <= grid.n_rb());
        const std::span<cf32> reference(reference_.data(), n);
        gold_qpsk(c_init, static_cast<uint32_t>(kPilotsPerRb * (signal.grid_start_crb + first_rb)),
                  amplitude, reference);
        if (alternating) {
          for (size_t m = 1; m < n; m += 2) {
            reference[m] = -reference[m];
          }
        }
        for (size_t a = 0; a < out.n_antennas_; ++a) {
          detail::channel_est_kernels().match(
              grid.symbol(a, l).data() + first_rb * kSubcarriersPerRb + out.dmrs_offset_,
              reference.data(),
              out.pilots_.data() + out.position(a, index) * out.pilot_stride_ + at, n);
        }
        at += n;
      }
    }
  }
}

// Mean over the blocks of at least min_rbs, all antennas and, with a taper, only as many of the
// DM-RS symbols as the choice of a filter needs.
ChannelEstimator::Lags ChannelEstimator::correlate(const ChannelEstimate& estimate, size_t min_rbs,
                                                   size_t n_lags, bool tapered) noexcept {
  const ChannelEstKernels& kernels = detail::channel_est_kernels();
  Lags mean{};
  std::array<double, kLags> n_products{};
  const size_t enough = (kEnoughPilots + estimate.n_antennas_ * estimate.n_pilots_ - 1) /
                        (estimate.n_antennas_ * estimate.n_pilots_);
  const size_t n_symbols =
      tapered ? std::min(enough, estimate.n_dmrs_symbols_) : estimate.n_dmrs_symbols_;
  size_t begin = 0;
  for (const RbBlock& block : estimate.blocks_) {
    const size_t n = kPilotsPerRb * block.n_rb;
    if (block.n_rb >= min_rbs) {
      const size_t lags = std::min(n, n_lags);
      const double step = kPi / static_cast<double>(n);
      for (size_t a = 0; a < estimate.n_antennas_; ++a) {
        for (size_t i = 0; i < n_symbols; ++i) {
          // Spread over the slot, so that both hops take part.
          const size_t symbol = i * estimate.n_dmrs_symbols_ / n_symbols;
          const cf32* pilots = estimate.pilots(a, symbol).data() + begin;
          if (tapered) {
            kernels.taper(pilots, unit(step / 2), unit(step), centered_.data(), n);
            pilots = centered_.data();
          }
          kernels.autocorrelate(pilots, n, lags, mean.data());
        }
      }
      for (size_t d = 0; d < lags; ++d) {
        // The squares of a Hann window add up to 3/8 of its length.
        n_products[d] += tapered ? 0.375 * static_cast<double>(n) : static_cast<double>(n - d);
      }
    }
    begin += n;
  }
  const auto looks = static_cast<double>(estimate.n_antennas_ * n_symbols);
  for (size_t d = 0; d < n_lags; ++d) {
    if (n_products[d] > 0) {
      mean[d] *= static_cast<float>(1 / (looks * n_products[d]));
    }
  }
  return mean;
}

ChannelEstimator::Smoothing ChannelEstimator::choose_filter(ChannelEstimate& out) noexcept {
  size_t longest_rbs = 0;
  for (const RbBlock& block : out.blocks_) {
    longest_rbs = std::max<size_t>(longest_rbs, block.n_rb);
  }
  const bool search = longest_rbs >= kMinSearchRbs;

  // Without a taper, for the delay: phy.md 3.6 takes the phase between neighbours.
  const Lags plain = correlate(out, 1, search ? 2 : kCenterLags + 1, false);
  out.timing_offset_ns_ =
      static_cast<float>(-phase_of(plain[1]) / (2 * kPi * kPilotSpacingHz) * 1e9);

  // The residuals of the search are small differences of large sums. With the taper these belong to
  // a sequence that is filtered as a whole; without it, the ends of the block would drown them.
  const Lags correlation =
      search ? correlate(out, kMinSearchRbs, ChannelEstFilters::kMaxWindow, true) : plain;
  const auto received = static_cast<double>(correlation[0].real());

  // The middle of the delays. Every product of two pilots counts as an independent measurement: the
  // noise that neighbours share turns their phases in opposite directions and cancels in the sum,
  // except at the ends of a block. Computed for a single path, one resource block from 0 dB on
  // tells as much as 5 independent products at each distance, two from -4 dB on as much as 16, four
  // as much as 50. Only for one is the number of its pilots, 6, more than that.
  const auto n_products =
      static_cast<double>(out.n_pilots_ * out.n_antennas_ * out.n_dmrs_symbols_);
  const Slope slope = fit_slope(std::span(correlation).first(kCenterLags + 1));
  const double neighbours =
      std::max(static_cast<double>(std::abs(correlation[1])), 1e-9 * received);
  const double noise_ratio = std::max(received / neighbours - 1, 1e-6);
  const double variance =  // of a slope, from the noise of n_products phases at every distance
      received > 0 ? noise_ratio * (2 + noise_ratio) * neighbours / (n_products * slope.weight)
                   : std::numeric_limits<double>::infinity();
  const double center =
      slope.value * trust(variance, 2 * kPi * kPilotSpacingHz * kDelaySpreadSeconds);

  constexpr size_t kLastSnr = ChannelEstFilters::kSnrClasses - 1;
  if (!search) {
    // The noise is what the most permissive filter leaves over. An SNR class too high costs less
    // than one too low, which mistakes weak late paths for noise.
    const Smoothing permissive{ChannelEstFilters::kRobustModel, kLastSnr, center, center};
    const double noise = std::max(smooth(permissive, out).pilot_noise, kMinNoise * received);
    if (!(noise > 0)) {
      return permissive;
    }
    return {ChannelEstFilters::kRobustModel, snr_class(received - noise, noise, 1), center, center};
  }

  std::array<cf32, kLags> centered{};
  detail::channel_est_kernels().rotate(correlation.data(), {1, 0}, unit(-center), centered.data(),
                                       centered.size());
  constexpr size_t kWidest = ChannelEstFilters::kRobustModel - 1;
  const ChannelEstFilters::Search widest = filters_.search(kWidest, kLastSnr, centered);
  const double noise = std::max(
      static_cast<double>(*std::min_element(widest.residual.begin(), widest.residual.end())) /
          static_cast<double>(widest.noise_residual),
      kMinNoise * received);
  if (!(noise > 0)) {
    return {ChannelEstFilters::kRobustModel, kLastSnr, center, center};
  }
  const size_t snr = snr_class(received - noise, noise, 0.5);
  Smoothing best{ChannelEstFilters::kRobustModel, snr, center, center};
  if (snr <= kMaxBlindSnrClass + (longest_rbs < kManyRbs ? 1U : 0U)) {
    return best;
  }
  // Mallows' C_p: the expected error of the output is, but for a constant, what the filter leaves
  // of the pilots plus twice the noise that a pilot brings into its own output.
  double least = std::numeric_limits<double>::infinity();
  for (size_t model = 0; model < ChannelEstFilters::kRobustModel; ++model) {
    const ChannelEstFilters::Search result = filters_.search(model, snr, centered);
    const double own_noise = 2 * noise * static_cast<double>(result.own_weight);
    for (size_t i = 0; i < detail::kShifts; ++i) {
      const double error = static_cast<double>(result.residual[i]) + own_noise;
      if (error < least) {
        least = error;
        best.model = model;
        best.slope = center + filters_.shift_slope(model, i);
      }
    }
  }
  return best;
}

ChannelEstimator::SmoothingNoise ChannelEstimator::smooth(const Smoothing& smoothing,
                                                          ChannelEstimate& out) noexcept {
  const ChannelEstKernels& kernels = detail::channel_est_kernels();
  const size_t offset = out.dmrs_offset_;
  double residual = 0;
  double residual_gain = 0;
  double noise_gain = 0;
  size_t pilots_begin = 0;
  size_t channel_begin = 0;
  for (const RbBlock& block : out.blocks_) {
    const size_t n = kPilotsPerRb * block.n_rb;
    const size_t n_subcarriers = kSubcarriersPerRb * block.n_rb;
    const size_t window_rbs = std::min<size_t>(block.n_rb, ChannelEstFilters::kMaxWindowRbs);
    const size_t window = kPilotsPerRb * window_rbs;
    const bool narrow = window_rbs < ChannelEstFilters::kMaxWindowRbs;
    const ChannelEstFilters::Filter filter = filters_.filter(
        window_rbs, narrow ? ChannelEstFilters::kRobustModel : smoothing.model, smoothing.snr);
    const double slope = narrow ? smoothing.center : smoothing.slope;  // per pilot
    const double turn = slope / kPilotSpacing;                         // per subcarrier

    const size_t before = window / 2 - 1;  // pilots of the window before the middle one
    const size_t n_slides = n - window + 1;
    const size_t low = offset + kPilotSpacing * before;  // subcarriers before the middle rows
    const size_t high = low + kPilotSpacing * n_slides;
    const float* const middle = filter.rows + (kPilotSpacing * before + 1) * filter.row_length;
    for (size_t a = 0; a < out.n_antennas_; ++a) {
      for (size_t i = 0; i < out.n_dmrs_symbols_; ++i) {
        kernels.rotate(out.pilots(a, i).data() + pilots_begin,
                       unit(-turn * static_cast<double>(offset)), unit(-slope), centered_.data(),
                       n);
        cf32* const h =
            out.channel_.data() + out.position(a, i) * out.channel_stride_ + channel_begin;
        kernels.apply_rows(filter.rows + (1 - offset) * filter.row_length, filter.row_length, low,
                           centered_.data(), h);
        static_assert(kPilotSpacing == 2);
        kernels.slide_two_rows(middle, filter.row_length, centered_.data(), h + low, n_slides);
        kernels.apply_rows(middle + kPilotSpacing * filter.row_length, filter.row_length,
                           n_subcarriers - high, centered_.data() + n - window, h + high);
        residual += static_cast<double>(kernels.distance(centered_.data(), h + offset, n));
      }
    }
    const auto n_more = static_cast<double>(n - window);
    residual_gain += static_cast<double>(filter.residual_gain) +
                     n_more * static_cast<double>(filter.slide_residual_gain);
    noise_gain += static_cast<double>(filter.noise_gain) +
                  n_more * static_cast<double>(filter.slide_noise_gain);
    pilots_begin += n;
    channel_begin += n_subcarriers;
  }
  const auto looks = static_cast<double>(out.n_antennas_ * out.n_dmrs_symbols_);
  return {residual / (looks * residual_gain), noise_gain / static_cast<double>(out.n_subcarriers_),
          noise_gain / static_cast<double>(kPilotSpacing)};
}

void ChannelEstimator::combine_symbols(const Smoothing& smoothing, const SmoothingNoise& noise,
                                       ChannelEstimate& out) noexcept {
  const ChannelEstKernels& kernels = detail::channel_est_kernels();
  const double boost = out.data_beside_dmrs_ ? 1 : kDmrsBoost;
  const double error = noise.pilot_noise * noise.gain;
  out.noise_var_ = static_cast<float>(boost * noise.pilot_noise);
  out.error_var_ = static_cast<float>(error);

  // Mean products of the estimates of two DM-RS symbols of the same hop, by position and by
  // distance in time.
  std::array<std::array<cf32, kMaxDmrsSymbols>, kMaxDmrsSymbols> products{};
  std::array<cf32, kSymbolsPerSlot> by_distance{};
  std::array<uint8_t, kSymbolsPerSlot> n_pairs{};
  double power = 0;
  const float scale = 1.0F / static_cast<float>(out.n_subcarriers_ * out.n_antennas_);
  const auto distance = [&](size_t i, size_t j) noexcept {
    return static_cast<double>(out.dmrs_symbols_[i]) - static_cast<double>(out.dmrs_symbols_[j]);
  };
  for (const ChannelEstimate::Hop& hop : out.hops_) {
    const size_t end = size_t{hop.first_dmrs} + hop.n_dmrs;
    for (size_t i = hop.first_dmrs; i < end; ++i) {
      for (size_t j = hop.first_dmrs; j <= i; ++j) {
        cf32 sum{};
        for (size_t a = 0; a < out.n_antennas_; ++a) {
          sum +=
              kernels.dot(out.channel(a, i).data(), out.channel(a, j).data(), out.n_subcarriers_);
        }
        products[i][j] = sum * scale;
        if (i != j) {
          const size_t d = out.dmrs_symbols_[i] - size_t{out.dmrs_symbols_[j]};
          by_distance[d] += products[i][j];
          ++n_pairs[d];
        }
      }
      power += static_cast<double>(products[i][i].real());
    }
  }
  power = power / static_cast<double>(out.n_dmrs_symbols_) - error;
  out.channel_power_ = static_cast<float>(std::max(power, 0.0));
  power = std::max({power, 0.1 * error, static_cast<double>(std::numeric_limits<float>::min())});
  const double error_ratio = error / power;

  // Carrier frequency offset, as phase per OFDM symbol.
  const Slope slope = fit_slope(by_distance);
  out.cfo_hz_ = static_cast<float>(slope.value / (2 * kPi * kSymbolSeconds));
  double turn = 0;
  if (slope.weight > 0) {
    const double components = noise.components * static_cast<double>(out.n_antennas_);
    const double from_noise =
        std::max(error_ratio * (1 + error_ratio / 2), 1e-12) * power / (components * slope.weight);
    // Fading turns the phase as well: that between two values with the correlation rho has the
    // variance (1 - rho^2) / (2 rho^2), and neighbouring subcarriers do not average it out.
    double squares = 0;
    double distances = 0;
    for (size_t d = 1; d < by_distance.size(); ++d) {
      if (n_pairs[d] != 0) {
        const double rho = static_cast<double>(std::abs(by_distance[d])) / (n_pairs[d] * power);
        const double rho_square = std::clamp(rho * rho, 1e-6, 1.0);
        squares += (1 - rho_square) / (2 * rho_square);
        distances += static_cast<double>(d * d);
      }
    }
    turn = slope.value *
           trust(from_noise + squares / distances, 2 * kPi * kSymbolSeconds * kCfoSpreadHz);
  }

  // How fast the channel changes otherwise: the mean of |h(t + d) - h(t)|^2 is 2 power (1 - J_0(w
  // d)), which begins with power (w d)^2 / 2, w = 2 pi times the Doppler frequency.
  double excess = 0;
  double basis = 0;
  for (const ChannelEstimate::Hop& hop : out.hops_) {
    const size_t end = size_t{hop.first_dmrs} + hop.n_dmrs;
    for (size_t i = hop.first_dmrs; i < end; ++i) {
      for (size_t j = hop.first_dmrs; j < i; ++j) {
        const double square = distance(i, j) * distance(i, j);
        const cf32 turned = cmul(products[i][j], cf32(unit(-turn * distance(i, j))));
        const double change = static_cast<double>(products[i][i].real()) +
                              static_cast<double>(products[j][j].real()) -
                              2 * static_cast<double>(turned.real()) - 2 * error;
        excess += change * square;
        basis += power / 2 * square * square;
      }
    }
  }
  constexpr double kMaxTurn = 2 * kPi * kMaxDopplerHz * kSymbolSeconds;
  const double doppler_square =
      basis > 0 ? std::clamp(excess / basis, 0.0, kMaxTurn * kMaxTurn) : 0;

  for (const ChannelEstimate::Hop& hop : out.hops_) {
    set_weights(hop, doppler_square, error_ratio, power, turn, out);
  }

  // The estimates get the delay back that smooth() took out, and lose the turns of the carrier.
  const std::span<const RbBlock> blocks = out.blocks();
  for (size_t a = 0; a < out.n_antennas_; ++a) {
    for (size_t i = 0; i < out.n_dmrs_symbols_; ++i) {
      cf32* h = out.channel_.data() + out.position(a, i) * out.channel_stride_;
      const cf64 first = unit(-turn * static_cast<double>(out.dmrs_symbols_[i]));
      for (const RbBlock& block : blocks) {
        const bool narrow = block.n_rb < ChannelEstFilters::kMaxWindowRbs;
        const double per_pilot = narrow ? smoothing.center : smoothing.slope;
        const size_t n = kSubcarriersPerRb * block.n_rb;
        kernels.rotate(h, first, unit(per_pilot / kPilotSpacing), h, n);
        h += n;
      }
    }
  }
}

// MMSE interpolation in time: with little noise the weights are those of the line through the two
// DM-RS symbols (phy.md 3.3, step 5), in noise they go towards the mean, and more than two symbols
// share the work.
void ChannelEstimator::set_weights(const ChannelEstimate::Hop& hop, double doppler_square,
                                   double error_ratio, double power, double turn,
                                   ChannelEstimate& out) noexcept {
  const size_t n = hop.n_dmrs;
  // J_0(sqrt(doppler_square) d) as a power series; the first omitted term is below 1e-5 at
  // kMaxDopplerHz over a whole slot.
  const auto correlation = [&](double d) noexcept {
    const double q = doppler_square * d * d / 4;
    return 1 - q * (1 - q / 4 * (1 - q / 9 * (1 - q / 16 * (1 - q / 25 * (1 - q / 36)))));
  };
  const auto when = [&](size_t i) noexcept {
    return static_cast<double>(out.dmrs_symbols_[hop.first_dmrs + i]);
  };
  std::array<double, kMaxDmrsSymbols * kMaxDmrsSymbols> lower{};
  for (size_t i = 0; i < n; ++i) {
    for (size_t j = 0; j <= i; ++j) {
      lower[i * n + j] = correlation(when(i) - when(j)) + (i == j ? error_ratio + 1e-9 : 0);
    }
  }
  detail::cholesky(lower, n);
  // One solution for each DM-RS symbol, not one for each OFDM symbol: divisions take long.
  std::array<std::array<double, kMaxDmrsSymbols>, kMaxDmrsSymbols> inverse{};
  for (size_t i = 0; i < n; ++i) {
    inverse[i][i] = 1;
    detail::solve_cholesky(lower, std::span(inverse[i]).first(n));
  }
  const size_t end = size_t{hop.layout.first_symbol} + hop.layout.n_symbols;
  for (size_t l = hop.layout.first_symbol; l < end; ++l) {
    ChannelEstimate::SymbolWeights& weights = out.weights_[l];
    weights.weight = {};
    weights.rotation = cf32(unit(-turn * static_cast<double>(l)));
    if (n == 1) {
      weights.weight[0] = 1;
      weights.error_var = out.error_var_;
      continue;
    }
    std::array<double, kMaxDmrsSymbols> target{};
    for (size_t i = 0; i < n; ++i) {
      target[i] = correlation(static_cast<double>(l) - when(i));
    }
    double explained = 0;
    for (size_t i = 0; i < n; ++i) {
      double w = 0;
      for (size_t j = 0; j < n; ++j) {
        w += inverse[i][j] * target[j];
      }
      explained += w * target[i];
      weights.weight[i] = static_cast<float>(w);
    }
    weights.error_var = static_cast<float>(power * std::max(1 - explained, 0.0));
  }
}

}  // namespace gstack::phy
