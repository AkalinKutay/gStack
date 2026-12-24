#include "phy/ofdm/ofdm_tables.h"

#include <cmath>
#include <numbers>

namespace gstack::phy {
namespace {

constexpr double kFullScale = 32'768;

cf32 to_cf32(std::complex<double> value) noexcept {
  return {static_cast<float>(value.real()), static_cast<float>(value.imag())};
}

}  // namespace

std::complex<double> phase_compensation(int64_t carrier_hz, size_t symbol) noexcept {
  GSTACK_ASSERT(carrier_hz >= 0 && symbol < kSymbolsPerSubframe);
  // Every symbol starts at a multiple of kappa * Tc = 1 / 30.72 MHz, the sample time of 1024
  // points, so whole turns drop out in integers: f0 * t is some 3.5 million of them.
  constexpr size_t kPoints = 1'024;
  constexpr int64_t kSampleRateHz = 30'000 * int64_t{kPoints};
  const size_t l = symbol % kSymbolsPerSlot;
  const size_t useful_start = symbol / kSymbolsPerSlot * slot_samples(kPoints) +
                              symbol_start(kPoints, l) + cp_samples(kPoints, l);
  const int64_t rest =
      carrier_hz % kSampleRateHz * static_cast<int64_t>(useful_start) % kSampleRateHz;
  return std::polar(
      1.0, -2 * std::numbers::pi * static_cast<double>(rest) / static_cast<double>(kSampleRateHz));
}

OfdmTxTables make_tx_tables(const OfdmConfig& config, float rms_dbfs) noexcept {
  GSTACK_ASSERT(is_valid(config) && std::isfinite(rms_dbfs));
  OfdmTxTables tables{.n_subcarriers = static_cast<uint16_t>(kSubcarriersPerRb * config.n_rb),
                      .fft_size = config.fft_size,
                      .factor = {}};
  const double rms = kFullScale * std::pow(10.0, static_cast<double>(rms_dbfs) / 20);
  const double amplitude = rms / std::sqrt(tables.n_subcarriers);
  for (size_t symbol = 0; symbol < kSymbolsPerSubframe; ++symbol) {
    tables.factor[symbol] = to_cf32(amplitude * phase_compensation(config.carrier_hz, symbol));
  }
  return tables;
}

OfdmRxTables make_rx_tables(const OfdmConfig& config, float window_advance) noexcept {
  GSTACK_ASSERT(is_valid(config) && window_advance >= 0 && window_advance <= 1);
  const auto advance = [&](size_t l) noexcept {
    const auto cp = static_cast<float>(cp_samples(config.fft_size, l));
    return static_cast<uint16_t>(std::lround(window_advance * cp));
  };
  OfdmRxTables tables{.n_subcarriers = static_cast<uint16_t>(kSubcarriersPerRb * config.n_rb),
                      .fft_size = config.fft_size,
                      .first_advance = advance(0),
                      .advance = advance(1),
                      .factor = {}};
  const double scale = 1 / (kFullScale * config.fft_size);
  for (size_t symbol = 0; symbol < kSymbolsPerSubframe; ++symbol) {
    tables.factor[symbol] =
        to_cf32(scale * std::conj(phase_compensation(config.carrier_hz, symbol)));
  }
  return tables;
}

}  // namespace gstack::phy
