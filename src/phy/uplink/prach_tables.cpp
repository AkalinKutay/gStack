#include "phy/uplink/prach_tables.h"

#include <algorithm>
#include <cmath>
#include <numbers>

#include "phy/common/resource_grid.h"
#include "phy/ofdm/symbol_timing.h"

namespace gstack::phy {
namespace {

constexpr size_t kFirstSubcarrier = 2;  // k-bar, TS 38.211 V17.11.0 Table 6.3.3.2-1

constexpr double kFullScale = 32'768;
constexpr double kProfileSize = kPrachProfileSize;
constexpr double kLength = kPrachLength;
constexpr double kStepsPerShift = kProfileSize / kLength;  // of a cyclic shift by one element

// A UE may send T_e = 8 * 64 * Tc = 4 steps early, TS 38.133 V17.23.0 Table 7.1.2-1; as much again
// is for the alignment of the radio.
constexpr double kEarlySteps = 8;

// The unit of T_A, 16 * 64 * Tc / 2 = 260.4 ns (TS 38.213 V17.14.0 4.2).
constexpr double kStepsPerTa = 4;

// For the 64 preambles of an occasion together: half of what TS 38.104 V17.23.0 8.4.1.2 allows.
constexpr double kFalseAlarmProbability = 5e-4;

// The sum of n unit exponential variables, which is the noise of n antennas in a step of the
// profile: its density and the probability that it exceeds x.
double noise_density(size_t n, double x) noexcept {
  double value = std::exp(-x);
  for (size_t i = 1; i < n; ++i) {
    value *= x / static_cast<double>(i);
  }
  return value;
}

double noise_tail(size_t n, double x) noexcept {
  double sum = 0;
  for (size_t i = 1; i <= n; ++i) {
    sum += noise_density(i, x);
  }
  return sum;
}

// Where a decreasing function falls to the level.
template <class Function>
double solve(const Function& function, double level) noexcept {
  double low = 0;
  double high = 200;
  for (int i = 0; i < 60; ++i) {
    const double middle = (low + high) / 2;
    (function(middle) > level ? low : high) = middle;
  }
  return high;
}

// Smallest x that the noise exceeds in no more than kFalseAlarmProbability of the occasions.
// searched_steps: length of all search windows together.
double noise_threshold(size_t n_rx, double median, size_t noise_values,
                       double searched_steps) noexcept {
  // The profile is band-limited noise with kPrachLength independent values. How often it rises
  // above x: Rice's formula for a flat spectrum, sqrt(pi x / 3) times the density for each of them.
  const double independent_values = searched_steps / kStepsPerShift;
  // The noise is estimated from a median, whose relative error is normal with this deviation.
  const double deviation =
      1 / (2 * noise_density(n_rx, median) * median * std::sqrt(static_cast<double>(noise_values)));
  const auto false_alarms = [&](double x) {
    const double rises =
        independent_values * std::sqrt(std::numbers::pi * x / 3) * noise_density(n_rx, x);
    const double error = x * deviation;
    return rises * std::exp(error * error / 2);  // mean of exp(-x (1 + error))
  };
  return solve(false_alarms, kFalseAlarmProbability);
}

// Amplitude of the interpolation function sin(pi d) / (139 sin(pi d / 139)) of a flat spectrum, by
// its envelope; within the main lobe nothing else can be told from the peak.
float leakage_at(size_t steps) noexcept {
  const double distance = static_cast<double>(std::min(steps, kPrachProfileSize - steps));
  if (distance <= kStepsPerShift) {
    return 1;
  }
  return static_cast<float>(1 / (kLength * std::sin(std::numbers::pi * distance / kProfileSize)));
}

}  // namespace

bool is_valid_prach(const ConfigRequest& config) noexcept {
  const PrachConfig& prach = config.prach;
  const size_t n_fdm = prach.n_fdm;
  return prach_format(prach.format).repetitions > 0 &&
         prach.zcz_config < std::size(kPrachShiftStep) &&
         prach.root_sequence_index < kPrachLength - 1 && prach.restricted_set == kUnrestrictedSet &&
         prach.scs_mu == 1 && config.scs_mu == 1 &&
         (n_fdm == 1 || n_fdm == 2 || n_fdm == 4 || n_fdm == 8) &&  // msg1-FDM, TS 38.331
         prach.freq_start_crb >= config.offset_to_carrier &&
         prach.freq_start_crb + kPrachBandRbs * n_fdm <=
             size_t{config.offset_to_carrier} + config.carrier_n_rb &&
         is_ofdm_fft_size(config.fft_size) &&
         kSubcarriersPerRb * config.carrier_n_rb <= config.fft_size && config.n_rx >= 1 &&
         config.n_rx <= kMaxPrachRx;
}

PrachTables make_prach_tables(const ConfigRequest& config) noexcept {
  GSTACK_ASSERT(is_valid_prach(config));
  const PrachConfig& prach = config.prach;
  const PrachFormat shape = prach_format(prach.format);
  const size_t shift_step = kPrachShiftStep[prach.zcz_config];
  const size_t shifts_per_root = shift_step == 0 ? 1 : kPrachLength / shift_step;
  const size_t n_roots = (kPrachPreambles + shifts_per_root - 1) / shifts_per_root;

  PrachTables tables;
  tables.format = prach.format;
  tables.shape = shape;
  tables.n_fdm = prach.n_fdm;
  tables.n_rx = config.n_rx;
  tables.n_roots = static_cast<uint8_t>(n_roots);
  tables.shifts_per_root = static_cast<uint8_t>(shifts_per_root);
  tables.fft_size = config.fft_size;
  // Subcarrier 0 of the preamble in the grid (phy.md 6.3), counted from the carrier centre.
  const size_t subcarrier =
      kSubcarriersPerRb * (size_t{prach.freq_start_crb} - config.offset_to_carrier) +
      kFirstSubcarrier;
  const size_t half_carrier = kSubcarriersPerRb * config.carrier_n_rb / 2;
  tables.first_bin =
      static_cast<uint16_t>((subcarrier + config.fft_size - half_carrier) % config.fft_size);

  // Search windows. The next preamble of the root begins where the window of this one would end, so
  // what is searched before delay 0 is missing at the other end.
  const double window =
      shift_step == 0 ? kProfileSize : static_cast<double>(shift_step) * kStepsPerShift;
  const double early = std::min(kEarlySteps, window / 4);
  const double prefix = shape.cyclic_prefix / 1'024.0 * kProfileSize;
  const double longest = std::min(window - early - 0.5, prefix);  // the peak lies on whole steps
  const double late = std::min(window - early, prefix + early);
  tables.max_delay = static_cast<uint16_t>(longest);
  tables.shift.fill(PrachTables::kNoShift);
  size_t searched = 0;
  for (size_t v = 0; v < shifts_per_root; ++v) {
    // x_v(n - d) = x(n + v * N_CS - d): a later start moves the peak up, the shift moves it down.
    const double start = std::fmod(
        kProfileSize - static_cast<double>(v * shift_step) * kStepsPerShift, kProfileSize);
    for (size_t step = 0; step < kPrachProfileSize; ++step) {
      const double delay =
          std::fmod(static_cast<double>(step) - start + kProfileSize, kProfileSize);
      if (delay < late || delay >= kProfileSize - early) {
        tables.shift[step] = static_cast<uint8_t>(v);
        tables.timing_advance[step] =
            delay < late ? static_cast<uint8_t>(std::lround(delay / kStepsPerTa)) : uint8_t{0};
        ++searched;
      }
    }
  }

  const size_t n_rx = config.n_rx;
  const double median = solve([&](double x) { return noise_tail(n_rx, x); }, 0.5);
  const double searched_steps = static_cast<double>(searched) /
                                static_cast<double>(shifts_per_root) * double{kPrachPreambles};
  tables.noise_median = static_cast<float>(median);
  // Some 1000 values of all profiles together: more of them cost time and gain less than 0.1 dB.
  tables.noise_stride = static_cast<uint8_t>(std::max(PrachTables::kMinNoiseStride, n_roots / 2));
  const size_t noise_values =
      n_roots * ((kPrachProfileSize + tables.noise_stride - 1) / tables.noise_stride);
  tables.threshold =
      static_cast<float>(noise_threshold(n_rx, median, noise_values, searched_steps));
  for (size_t step = 0; step < kPrachProfileSize; ++step) {
    tables.leakage[step] = leakage_at(step);
  }

  // |y| = sqrt(139), the profile adds 139 lines, the DFT fft_size samples of every repetition.
  const auto scale = static_cast<float>(
      1 / (std::sqrt(kLength) * kLength * kFullScale * shape.repetitions * config.fft_size));
  for (size_t root = 0; root < n_roots; ++root) {
    const PrachPreamble first = prach_preamble(prach.root_sequence_index, prach.zcz_config,
                                               static_cast<uint32_t>(root * shifts_per_root));
    std::ranges::transform(prach_spectrum(first), tables.reference[root].begin(),
                           [&](cf32 y) { return scale * std::conj(y); });
  }
  return tables;
}

bool is_valid(const PrachTables& tables, const PrachPdu& pdu) noexcept {
  return pdu.format == tables.format && pdu.fd_occasion < tables.n_fdm &&
         pdu.n_occasions_time >= 1 &&
         size_t{pdu.start_symbol} + size_t{pdu.n_occasions_time} * tables.shape.n_symbols <=
             kSymbolsPerSlot;
}

}  // namespace gstack::phy
