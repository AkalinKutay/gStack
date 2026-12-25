#pragma once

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

#include "common/rt/guard.h"
#include "common/types.h"
#include "phy/api/messages.h"
#include "phy/ofdm/fftw/fft.h"
#include "phy/ofdm/symbol_timing.h"
#include "phy/sequences/zadoff_chu.h"
#include "phy/uplink/prach_detector.h"
#include "phy/uplink/prach_tables.h"
#include "tests/phy/prach/prach_config.h"

// A transmitter for random access preambles and PUSCH, a fading channel and noise: what an antenna
// of the cell receives in one slot. The preambles are compared with those of the reference vectors
// in prach_detector_test.cpp.
namespace gstack::phy {

using cf64 = std::complex<double>;

inline constexpr double kSubcarrierHz = 30'000;
inline constexpr double kStepNs = 1e9 / (512 * kSubcarrierHz);  // of the profile
inline constexpr double kTaNs = 512e9 / (480e3 * 4'096);        // 512 Tc, TS 38.213 V17.14.0 4.2

inline cf64 turn(double turns) { return std::polar(1.0, 2 * std::numbers::pi * turns); }

// N_u and N_CP of TS 38.211 V17.11.0 Table 6.3.3.1-2 in samples, with the 16 kappa of 5.3.2.
struct PreambleTiming {
  size_t start, prefix, useful;
};
inline PreambleTiming preamble_timing(uint8_t format, size_t symbol, size_t fft_size) {
  const size_t prefix = format == kPrachFormatA2 ? 288 : 468;
  const size_t repetitions = format == kPrachFormatA2 ? 4 : 12;
  return {.start = symbol_start(fft_size, symbol),
          .prefix = (prefix + (symbol == 0 ? 16U : 0U)) * fft_size / 1'024,
          .useful = repetitions * fft_size};
}

// One path from the UE to an antenna; its gain is constant during a sample block.
struct Path {
  double delay_ns = 0;
  std::vector<cf64> gain{cf64{1}};  // by block of fft_size samples from the start of the slot on;
                                    // the last one stays
};

struct Preamble {
  uint8_t index = 0;
  double delay_ns = 0;   // from the UE to the gNB and back
  double amplitude = 1;  // of an element, in units of a sample
  double offset_hz = 0;
  uint8_t fd_occasion = 0;
  size_t symbol = 0;
};

using Random = std::mt19937_64;

inline cf64 complex_normal(Random& random, double power) {
  std::normal_distribution<double> part(0, std::sqrt(power / 2));
  const double re = part(random);
  return {re, part(random)};
}

// 1, turn(turns), turn(2 * turns), ... Exact enough for a slot, and much faster than turn().
class Rotation {
 public:
  Rotation(double start_turns, double turns) : value_(turn(start_turns)), step_(turn(turns)) {}
  cf64 next() { return std::exchange(value_, value_ * step_); }

 private:
  cf64 value_, step_;
};

// Independent draws from a table of normal values. The detector adds up thousands of samples, so
// what it sees is normal to a much higher degree.
class NoiseTable {
 public:
  NoiseTable() {
    Random random(1);
    std::normal_distribution<double> normal;
    double sum = 0;
    double sum_of_squares = 0;
    for (float& value : values_) {
      const double drawn = normal(random);
      value = static_cast<float>(drawn);
      sum += drawn;
      sum_of_squares += drawn * drawn;
    }
    // Mean 0 and variance 1 exactly.
    const auto n = static_cast<double>(values_.size());
    const double mean = sum / n;
    const double deviation = std::sqrt(sum_of_squares / n - mean * mean);
    for (float& value : values_) {
      value = static_cast<float>((static_cast<double>(value) - mean) / deviation);
    }
  }

  // Adds noise of this mean power per sample.
  void add(double power, Random& random, std::span<cf32> samples) const {
    const auto scale = static_cast<float>(std::sqrt(power / 2));
    for (cf32& sample : samples) {
      const uint64_t bits = random();
      sample += cf32{scale * values_[bits % kSize], scale * values_[(bits >> 32) % kSize]};
    }
  }

 private:
  static constexpr size_t kSize = 1U << 14;
  std::array<float, kSize> values_{};
};

// The samples of one slot on every antenna.
class Slot {
 public:
  explicit Slot(const ConfigRequest& config)
      : config_(config),
        size_(config.fft_size),
        ifft_(size_, FftDirection::Inverse, FftPlanning::Estimated),
        bins_(size_),
        period_(size_),
        sum_(config.n_rx, std::vector<cf32>(slot_samples(size_))),
        samples_(config.n_rx, AlignedVector<cs16>(slot_samples(size_))) {}

  void clear() {
    for (std::vector<cf32>& antenna : sum_) {
      std::ranges::fill(antenna, cf32{});
    }
  }

  // s(t) of TS 38.211 V17.11.0 5.3.2 with the elements amplitude * x, |x| = 1, over the paths.
  void add_preamble(const Preamble& preamble, size_t antenna, std::span<const Path> paths) {
    const PrachConfig& prach = config_.prach;
    const PreambleTiming timing = preamble_timing(prach.format, preamble.symbol, size_);
    const std::array<cf32, kPrachLength> y =
        prach_spectrum(prach_preamble(prach.root_sequence_index, prach.zcz_config, preamble.index));
    const auto n_fft = static_cast<double>(size_);
    const double rate = n_fft * kSubcarrierHz;
    // K k_1 + k-bar, from the centre of the carrier.
    const int first =
        12 * (prach.freq_start_crb + 12 * preamble.fd_occasion - config_.offset_to_carrier) + 2 -
        6 * config_.carrier_n_rb;
    const double delay = preamble.delay_ns * 1e-9 * rate;
    const auto begin =
        static_cast<size_t>(std::max(0.0, std::ceil(static_cast<double>(timing.start) + delay)));
    const size_t end = std::min(sum_[antenna].size(), begin + timing.prefix + timing.useful);
    const size_t origin = timing.start + timing.prefix;
    const bool constant =
        std::ranges::all_of(paths, [](const Path& p) { return p.gain.size() == 1; });

    Rotation offset(preamble.offset_hz * static_cast<double>(begin) / rate,
                    preamble.offset_hz / rate);
    for (size_t block = begin / size_; block * size_ < end; ++block) {
      if (block == begin / size_ || !constant) {
        std::array<cf64, kPrachLength> h{};
        for (const Path& path : paths) {
          const double cycles = -(delay + path.delay_ns * 1e-9 * rate) / n_fft;
          Rotation by_subcarrier(first * cycles, cycles);
          const cf64 gain = path.gain[std::min(block, path.gain.size() - 1)];
          for (cf64& sum : h) {
            sum += gain * by_subcarrier.next();
          }
        }
        std::ranges::fill(bins_, cf32{});
        for (size_t k = 0; k < kPrachLength; ++k) {
          const int bin = first + static_cast<int>(k + size_);
          bins_[static_cast<size_t>(bin) % size_] =
              cf32(preamble.amplitude / std::sqrt(double{kPrachLength}) * h[k] * cf64(y[k]));
        }
        ifft_.run(bins_.data(), period_.data());
      }
      const size_t from = std::max(begin, block * size_);
      const size_t to = std::min(end, (block + 1) * size_);
      for (size_t i = from; i < to; ++i) {
        const cf32 sample = period_[(i + 32 * size_ - origin) % size_];
        sum_[antenna][i] += preamble.offset_hz == 0 ? sample : cmul(sample, cf32(offset.next()));
      }
    }
  }

  // Without a channel, on every antenna with another phase.
  void add_preamble(const Preamble& preamble, Random& random) {
    std::uniform_real_distribution<double> phase;
    for (size_t antenna = 0; antenna < sum_.size(); ++antenna) {
      add_preamble(preamble, antenna,
                   std::array{Path{.delay_ns = 0, .gain = {turn(phase(random))}}});
    }
  }

  // These samples from `start` on, on every antenna.
  void add_samples(std::span<const cf32> samples, size_t start, double amplitude) {
    for (std::vector<cf32>& antenna : sum_) {
      for (size_t i = 0; i < samples.size(); ++i) {
        antenna[start + i] += static_cast<float>(amplitude) * samples[i];
      }
    }
  }

  // Random QPSK in these RBs of the carrier and all symbols of the slot, amplitude per element.
  void add_pusch(size_t first_rb, size_t n_rb, double amplitude, double delay_ns, Random& random) {
    const ptrdiff_t shift =
        std::lround(delay_ns * 1e-9 * static_cast<double>(size_) * kSubcarrierHz);
    std::vector<cf64> channel(sum_.size());
    std::uniform_real_distribution<double> phase;
    std::ranges::generate(channel, [&] { return turn(phase(random)); });
    const std::array<cf32, 4> qpsk{cf32(amplitude * turn(0.125)), cf32(amplitude * turn(0.375)),
                                   cf32(amplitude * turn(0.625)), cf32(amplitude * turn(0.875))};
    for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
      std::ranges::fill(bins_, cf32{});
      const size_t first = 12 * first_rb + size_ - 6 * size_t{config_.carrier_n_rb};
      for (size_t k = 0; k < 12 * n_rb; ++k) {
        bins_[(first + k) % size_] = qpsk[random() % 4];
      }
      ifft_.run(bins_.data(), period_.data());
      const size_t prefix = cp_samples(size_, l);
      for (size_t i = 0; i < prefix + size_; ++i) {
        const ptrdiff_t at = static_cast<ptrdiff_t>(symbol_start(size_, l) + i) + shift;
        if (at < 0 || at >= static_cast<ptrdiff_t>(slot_samples(size_))) {
          continue;
        }
        for (size_t antenna = 0; antenna < sum_.size(); ++antenna) {
          sum_[antenna][static_cast<size_t>(at)] +=
              cmul(period_[(i + size_ - prefix) % size_], cf32(channel[antenna]));
        }
      }
    }
  }

  // White noise of this mean power per sample in the whole slot.
  void add_noise(double power, Random& random) { add_noise(power, random, 0, sum_[0].size()); }

  // Only in `count` samples from `begin` on, where the receiver looks.
  void add_noise(double power, Random& random, size_t begin, size_t count) {
    for (std::vector<cf32>& antenna : sum_) {
      noise_.add(power, random, std::span(antenna).subspan(begin, count));
    }
  }

  std::span<const cf32> received(size_t antenna) const { return sum_[antenna]; }

  // What the radio delivers.
  std::vector<std::span<const cs16>> samples() {
    std::vector<std::span<const cs16>> spans;
    for (size_t antenna = 0; antenna < sum_.size(); ++antenna) {
      std::ranges::transform(sum_[antenna], samples_[antenna].begin(), [](cf32 x) {
        const auto part = [](float value) {
          return static_cast<int16_t>(std::lrint(std::clamp(value, -32'768.0F, 32'767.0F)));
        };
        return cs16{part(x.real()), part(x.imag())};
      });
      spans.emplace_back(samples_[antenna]);
    }
    return spans;
  }

 private:
  ConfigRequest config_;
  size_t size_;
  Fft ifft_;
  NoiseTable noise_;
  AlignedVector<cf32> bins_, period_;
  std::vector<std::vector<cf32>> sum_;
  std::vector<AlignedVector<cs16>> samples_;
};

// Tables and detector of one cell.
class Receiver {
 public:
  explicit Receiver(const ConfigRequest& config)
      : tables_(make_prach_tables(config)),
        detector_(config.fft_size, config.n_rx, FftPlanning::Estimated) {}

  const PrachTables& tables() const { return tables_; }

  const PrachDetections& detect(const PrachPdu& pdu, std::span<const std::span<const cs16>> samples,
                                size_t occasion = 0) {
    const rt::RtScope scope;
    detector_.detect(tables_, pdu, occasion, samples, found_);
    return found_;
  }

 private:
  PrachTables tables_;
  PrachDetector detector_;
  PrachDetections found_;
};

// Noise per sample of the simulations, in units of a sample: far above the rounding to cs16.
inline constexpr double kNoisePower = 100 * 100;

// Amplitude of an element at this SNR per subcarrier, TS 38.104 V17.23.0 8.1.1.
inline double amplitude_at(double snr_db, size_t fft_size) {
  return std::sqrt(std::pow(10, snr_db / 10) * kNoisePower / static_cast<double>(fft_size));
}

}  // namespace gstack::phy
