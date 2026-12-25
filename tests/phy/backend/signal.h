#pragma once

// Signals for the tests of the L1 back ends, in double precision and straight from the formulas of
// the standard: nothing here comes from src/phy.

#include <complex>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "common/types.h"
#include "tests/vectors/io/vector_file.h"

namespace gstack::phy::backend {

using cf64 = std::complex<double>;

inline constexpr size_t kSymbols = 14;
inline constexpr double kFullScale = 32'768;

// Resource elements of one slot, subcarrier 0 being the lowest one of the carrier.
class Grid {
 public:
  explicit Grid(size_t n_rb) : width_(12 * n_rb), values_(kSymbols * width_) {}

  size_t width() const noexcept { return width_; }
  cf64& at(size_t l, size_t k) { return values_.at(l * width_ + k); }
  const cf64& at(size_t l, size_t k) const { return values_.at(l * width_ + k); }
  std::span<const cf64> symbol(size_t l) const {
    return std::span(values_).subspan(l * width_, width_);
  }

  Grid& operator+=(const Grid& other);
  // Adds a field [rows][width] of a vector file whose first row belongs to first_symbol.
  void add(const vectors::Field& field, size_t first_symbol, double amplitude = 1);
  bool is_silent(size_t l) const;

 private:
  size_t width_;
  std::vector<cf64> values_;
};

// What a cell needs to turn a grid into samples.
struct Carrier {
  uint16_t n_rb, fft_size;
  int64_t center_hz;  // of subcarrier 6 * n_rb

  size_t slot_samples() const noexcept { return size_t{15} * fft_size; }
  uint32_t sample_rate_hz() const noexcept { return 30'000U * fft_size; }
};

// First sample and length of the CP of symbol l, TS 38.211 V17.11.0 5.3.1 for 30 kHz.
size_t symbol_start(size_t fft_size, size_t l) noexcept;
size_t cp_length(size_t fft_size, size_t l) noexcept;

// The samples of a slot, TS 38.211 V17.11.0 5.3.1 with the phase of 5.4 for a mixer that runs
// through (docs/phy.md 1.4). slot counts within the frame.
std::vector<cf64> modulate(const Carrier& carrier, uint32_t slot, const Grid& grid);
// The way back; the DFT window begins right behind the CP.
Grid demodulate(const Carrier& carrier, uint32_t slot, std::span<const cs16> samples);

// Modulation of TS 38.211 V17.11.0 5.1.3 to 5.1.6; bits: one per byte, a multiple of qm.
std::vector<cf64> map_bits(std::span<const uint8_t> bits, size_t qm);
// Half the distance between neighboring points.
double decision_distance(size_t qm);

double amplitude_of_db(double db);
double power_of_db(double db);

}  // namespace gstack::phy::backend
