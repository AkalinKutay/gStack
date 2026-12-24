#pragma once

#include <array>
#include <complex>
#include <cstddef>
#include <cstdint>

#include "common/types.h"
#include "phy/ofdm/symbol_timing.h"

namespace gstack::phy {

struct OfdmConfig {
  uint16_t n_rb;
  uint16_t fft_size;   // one of kOfdmFftSizes
  int64_t carrier_hz;  // f0: subcarrier 6 * n_rb of the grid; the SDR is tuned to it (phy.md 1.3)
};

constexpr bool is_valid(const OfdmConfig& config) noexcept {
  return is_ofdm_fft_size(config.fft_size) && config.n_rb > 0 &&
         kSubcarriersPerRb * config.n_rb <= config.fft_size && config.carrier_hz >= 0;
}

// exp(-j * 2 * pi * f0 * (t_start,l + N_CP,l * Tc)), TS 38.211 V17.11.0 5.4, for the transmitter;
// the receiver uses the conjugate (phy.md 1.4). symbol: 0 to kSymbolsPerSubframe - 1.
std::complex<double> phase_compensation(int64_t carrier_hz, size_t symbol) noexcept;

// What the modulator and the demodulator take from a cell configuration: one factor for every
// symbol of a subframe, phase compensation and level in one. Plain values, built when the cell is
// configured, without allocation.

struct OfdmTxTables {
  uint16_t n_subcarriers = 0, fft_size = 0;
  std::array<cf32, kSymbolsPerSubframe> factor{};
};

struct OfdmRxTables {
  uint16_t n_subcarriers = 0, fft_size = 0;
  // Samples from the start of the DFT window to the end of the CP, for symbol 0 of the slot and for
  // the others.
  uint16_t first_advance = 0, advance = 0;
  std::array<cf32, kSymbolsPerSubframe> factor{};
};

// rms_dbfs: level of a symbol with unit power in every subcarrier. 0 dBFS is a mean |x|^2 of
// 32768^2, as in radio/loopback.
OfdmTxTables make_tx_tables(const OfdmConfig& config, float rms_dbfs) noexcept;

// window_advance: how early the DFT window opens, as a fraction of the CP, 0 to 1. Echoes up to
// (1 - window_advance) CPs late and window_advance CPs early do not disturb the symbol.
//
// The grid counts in full scale: |x|^2 of an element in dB is its power in dBFS, and the sum over
// the elements of a symbol is the mean power of the samples.
OfdmRxTables make_rx_tables(const OfdmConfig& config, float window_advance = 0.5F) noexcept;

}  // namespace gstack::phy
