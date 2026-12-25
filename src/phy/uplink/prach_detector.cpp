#include "phy/uplink/prach_detector.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "phy/ofdm/symbol_timing.h"
#include "phy/uplink/prach_kernels.h"

namespace gstack::phy {
namespace {

// The noise of a single profile is known to 13 % on one antenna; only a difference beyond three
// times that is a real one.
constexpr float kOwnNoiseMargin = 1.4F;

// A preamble also leaves a part of its amplitude at other delays of its root, which depend on the
// root: 6 % if it comes 9.4 us late and so misses the first 6 % of the windows (A2), and 3 % with a
// frequency offset of 900 Hz, 3 % of the subcarrier spacing.
constexpr float kSelfNoise = 0.1F;

struct Peak {
  float amplitude;  // of all antennas together
  uint16_t step;
};

// Of every stride-th step; the lower one of two in the middle.
float median(std::span<const float, kPrachProfileSize> profile, size_t stride) noexcept {
  std::array<float, kPrachProfileSize / PrachTables::kMinNoiseStride> values{};
  // The minimum is never values.size(): it shows g++ that the loop stays inside.
  const size_t n_values = std::min(values.size(), (kPrachProfileSize + stride - 1) / stride);
  for (size_t i = 0; i < n_values; ++i) {
    values[i] = profile[i * stride];
  }
  const auto middle = values.begin() + (n_values - 1) / 2;
  std::nth_element(values.begin(), middle, values.begin() + n_values);
  return *middle;
}

// Local maxima above the level, the strongest first.
void find_peaks(std::span<const float, kPrachProfileSize> profile, float level,
                StaticVector<Peak, kPrachProfileSize / 2>& peaks) noexcept {
  for (size_t step = 0; step < kPrachProfileSize; ++step) {
    const float power = profile[step];
    if (power > level && power >= profile[(step + kPrachProfileSize - 1) % kPrachProfileSize] &&
        power > profile[(step + 1) % kPrachProfileSize]) {
      peaks.push_back({.amplitude = std::sqrt(power), .step = static_cast<uint16_t>(step)});
    }
  }
  std::sort(peaks.begin(), peaks.end(), [](const Peak& a, const Peak& b) {
    return a.amplitude != b.amplitude ? a.amplitude > b.amplitude : a.step < b.step;
  });
}

float to_db(float ratio) noexcept { return 10 * std::log10(ratio); }

}  // namespace

PrachDetector::PrachDetector(size_t max_fft_size, size_t max_n_rx, FftPlanning planning)
    : window_fft_(FftDirection::Forward, max_fft_size, planning),
      profile_fft_(kPrachProfileSize, FftDirection::Inverse, planning),
      lines_(kPrachProfileSize),
      delays_(kPrachProfileSize),
      spectra_(max_n_rx),
      profiles_(kPrachPreambles) {
  GSTACK_ASSERT(max_n_rx <= kMaxPrachRx);
}

void PrachDetector::detect(const PrachTables& tables, const PrachPdu& pdu, size_t occasion,
                           std::span<const std::span<const cs16>> samples,
                           PrachDetections& found) noexcept {
  GSTACK_ASSERT(is_valid(tables, pdu) && occasion < pdu.n_occasions_time &&
                samples.size() == tables.n_rx && samples.size() <= spectra_.size());
  found.clear();

  const size_t size = tables.fft_size;
  const size_t symbol = pdu.start_symbol + occasion * tables.shape.n_symbols;
  const size_t first_bin =
      (tables.first_bin + kPrachBandRbs * kSubcarriersPerRb * pdu.fd_occasion) % size;
  for (size_t antenna = 0; antenna < samples.size(); ++antenna) {
    GSTACK_ASSERT(samples[antenna].size() == slot_samples(size));
    take_spectrum(tables, symbol, first_bin, samples[antenna], spectra_[antenna]);
  }

  // A preamble raises the profiles of all other roots evenly, like noise, and so does an
  // interferer: one estimate over all roots. A mean of medians, because one of two roots may lie
  // far below the other.
  float sum_of_medians = 0;
  for (size_t root = 0; root < tables.n_roots; ++root) {
    make_profile(tables, root);
    sum_of_medians += median(profiles_[root], tables.noise_stride);
  }
  const float noise = sum_of_medians / (tables.noise_median * static_cast<float>(tables.n_roots));

  const RachEntry entry{.start_symbol = static_cast<uint8_t>(symbol),
                        .fd_occasion = pdu.fd_occasion,
                        .preamble_index = 0,
                        .timing_advance = 0,
                        .snr_db = 0,
                        .power_dbfs = 0};
  for (size_t root = 0; root < tables.n_roots; ++root) {
    if (highest_[root] > tables.threshold * noise) {
      search(tables, root, noise, entry, found);
    }
  }
}

// The preamble is periodic, prefix included, so any piece of it as long as a repetition will do.
// These are the DFT windows of the PUSCH symbols on the same samples: the other subcarriers of the
// carrier are orthogonal there. In windows that follow the repetitions they would not be, because
// PUSCH symbols, which have a prefix each, change within them; a UE at 30 dB beside the band would
// then hide the preambles of the cell edge.
//
// The DFT is linear, so the windows are added up before it instead of after it.
void PrachDetector::take_spectrum(const PrachTables& tables, size_t symbol, size_t first_bin,
                                  std::span<const cs16> samples, Spectrum& spectrum) noexcept {
  const detail::PrachKernels& kernels = detail::prach_kernels();
  const size_t size = tables.fft_size;
  // 16 kappa more for the occasion at the start of a slot, 0 or 0.5 ms in the subframe:
  // TS 38.211 V17.11.0 5.3.2.
  const size_t prefix =
      (tables.shape.cyclic_prefix + (symbol == 0 ? size_t{16} : 0)) * size / 1'024;
  const size_t first_repetition = symbol_start(size, symbol) + prefix;

  cf32* const sum = window_fft_.in(size);
  std::fill_n(sum, size, cf32{});
  static_assert(prach_format(kPrachFormatA2).repetitions == prach_format(kPrachFormatA2).n_symbols);
  static_assert(prach_format(kPrachFormatB4).repetitions == prach_format(kPrachFormatB4).n_symbols);
  for (size_t l = symbol; l < symbol + tables.shape.n_symbols; ++l) {
    const size_t cp = cp_samples(size, l);
    const size_t window = symbol_start(size, l) + cp - cp / 2;  // as make_rx_tables() by default
    const size_t position = (window + size - first_repetition % size) % size;
    kernels.add_samples(&samples[window], sum + position, size - position);
    kernels.add_samples(&samples[window + size - position], sum, position);
  }
  window_fft_.run(size);
  const std::span<const cf32> bins(window_fft_.out(), size);
  const size_t below_wrap = std::min<size_t>(kPrachLength, size - first_bin);
  std::ranges::copy(bins.subspan(first_bin, below_wrap), spectrum.begin());
  std::ranges::copy(bins.first(kPrachLength - below_wrap), spectrum.begin() + below_wrap);
}

// Power by delay, added up over the antennas.
void PrachDetector::make_profile(const PrachTables& tables, size_t root) noexcept {
  const detail::PrachKernels& kernels = detail::prach_kernels();
  Profile& profile = profiles_[root];
  profile.fill(0);
  for (size_t antenna = 0; antenna < tables.n_rx; ++antenna) {
    // The rest of lines_ stays zero.
    kernels.multiply(spectra_[antenna].data(), tables.reference[root].data(), lines_.data(),
                     kPrachLength);
    profile_fft_.run(lines_.data(), delays_.data());
    highest_[root] = kernels.add_power(delays_.data(), profile.data(), profile.size());
  }
}

void PrachDetector::search(const PrachTables& tables, size_t root, float noise, RachEntry entry,
                           PrachDetections& found) const noexcept {
  // Below a strong preamble the profile of its root is lower than those of the others.
  const float own_noise =
      median(profiles_[root], PrachTables::kMinNoiseStride) / tables.noise_median;
  const float level = tables.threshold * std::min(noise, kOwnNoiseMargin * own_noise);
  StaticVector<Peak, kPrachProfileSize / 2> peaks;
  find_peaks(profiles_[root], level, peaks);

  // Peaks above everything that the stronger ones can have left at their place. Those are the first
  // `known` ones.
  std::array<bool, kPrachPreambles> taken{};
  size_t known = 0;
  for (const Peak peak : peaks) {
    float leakage = known == 0 ? 0 : kSelfNoise * peaks[0].amplitude;
    for (const Peak& stronger : std::span(peaks.data(), known)) {
      leakage +=
          stronger.amplitude *
          tables.leakage[(peak.step + kPrachProfileSize - stronger.step) % kPrachProfileSize];
    }
    if (peak.amplitude <= std::sqrt(level) + leakage) {
      continue;
    }
    peaks[known++] = peak;

    // The strongest path of a preamble comes first, others add nothing.
    const size_t shift = tables.shift[peak.step];
    const size_t preamble = root * tables.shifts_per_root + shift;
    if (shift == PrachTables::kNoShift || preamble >= kPrachPreambles || taken[shift]) {
      continue;
    }
    taken[shift] = true;
    entry.preamble_index = static_cast<uint8_t>(preamble);
    entry.timing_advance = tables.timing_advance[peak.step];

    const float noise_here =
        std::max(std::min(noise, own_noise), std::numeric_limits<float>::min());
    const float power =
        peak.amplitude * peak.amplitude / static_cast<float>(tables.n_rx) - noise_here;
    entry.snr_db = to_db(power / (noise_here * kPrachLength * tables.shape.repetitions));
    entry.power_dbfs = to_db(power * kPrachLength);
    found.push_back(entry);
  }
}

}  // namespace gstack::phy
