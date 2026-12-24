#pragma once

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <span>
#include <vector>

#include "common/types.h"
#include "phy/ofdm/ofdm_tables.h"
#include "tests/vectors/io/vector_file.h"

namespace gstack::phy {

using cf64 = std::complex<double>;

inline cf64 to_cf64(cs16 x) { return {static_cast<double>(x.i), static_cast<double>(x.q)}; }

inline OfdmConfig config_of(const vectors::Case& c) {
  return {.n_rb = static_cast<uint16_t>(c["n_rb"].integer()),
          .fft_size = static_cast<uint16_t>(c["fft_size"].integer()),
          .carrier_hz = c["f0_hz"].integer()};
}

// Rounded to even and limited, by the definition and in double precision.
inline cs16 quantize(cf64 x) {
  const auto part = [](double value) {
    return static_cast<int16_t>(std::clamp(std::nearbyint(value), -32768.0, 32767.0));
  };
  return {part(x.real()), part(x.imag())};
}

// Subcarriers of a symbol by the sum of TS 38.211 V17.11.0 5.3.1, without a fast transform:
// sum_n x[n] * exp(-j * 2 * pi * (k - n_sc / 2) * n / N) / N over the N samples behind the CP.
inline std::vector<cf64> reference_subcarriers(std::span<const cf64> useful, size_t n_subcarriers) {
  const size_t size = useful.size();
  std::vector<cf64> turns(size);
  for (size_t i = 0; i < size; ++i) {
    turns[i] =
        std::polar(1.0, -2 * std::numbers::pi * static_cast<double>(i) / static_cast<double>(size));
  }
  std::vector<cf64> out(n_subcarriers);
  for (size_t k = 0; k < n_subcarriers; ++k) {
    const size_t bin = (k + size - n_subcarriers / 2) % size;
    double re = 0;
    double im = 0;
    for (size_t n = 0; n < size; ++n) {
      const cf64 turn = turns[bin * n % size];
      re += useful[n].real() * turn.real() - useful[n].imag() * turn.imag();
      im += useful[n].real() * turn.imag() + useful[n].imag() * turn.real();
    }
    out[k] = cf64{re, im} / static_cast<double>(size);
  }
  return out;
}

// Error vector magnitude of measured against ideal, both over the same elements.
struct Evm {
  double error = 0, power = 0;
  void add(cf64 measured, cf64 ideal) {
    error += std::norm(measured - ideal);
    power += std::norm(ideal);
  }
  void add(const Evm& other) {
    error += other.error;
    power += other.power;
  }
  double value() const { return std::sqrt(error / power); }
};

}  // namespace gstack::phy
