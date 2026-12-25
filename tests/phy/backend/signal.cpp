#include "tests/phy/backend/signal.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <numbers>
#include <stdexcept>

namespace gstack::phy::backend {
namespace {

// exp(j * 2 * pi * i / size), i = 0 ... size - 1. The tests use two sizes, from one thread.
const std::vector<cf64>& unit_roots(size_t size) {
  static std::map<size_t, std::vector<cf64>> known;
  std::vector<cf64>& roots = known[size];
  while (roots.size() < size) {
    const double part = static_cast<double>(roots.size()) / static_cast<double>(size);
    roots.push_back(std::polar(1.0, 2 * std::numbers::pi * part));
  }
  return roots;
}

// out[k] = sum_n in[n * stride] * exp(j * 2 * pi * k * n / size), by its smallest prime factors.
void transform(const cf64* in, size_t stride, size_t size, const std::vector<cf64>& roots,
               cf64* out) {
  if (size == 1) {
    out[0] = in[0];
    return;
  }
  size_t radix = 2;
  while (size % radix != 0) {
    ++radix;
  }
  const size_t part = size / radix;
  for (size_t r = 0; r < radix; ++r) {
    transform(in + r * stride, stride * radix, part, roots, out + r * part);
  }
  const size_t step = roots.size() / size;
  std::vector<cf64> terms(radix);
  for (size_t k = 0; k < part; ++k) {
    for (size_t r = 0; r < radix; ++r) {
      terms[r] = out[r * part + k];
    }
    for (size_t q = 0; q < radix; ++q) {
      cf64 sum = 0;
      for (size_t r = 0; r < radix; ++r) {
        sum += terms[r] * roots[r * (q * part + k) * step % roots.size()];
      }
      out[q * part + k] = sum;
    }
  }
}

std::vector<cf64> transform(const std::vector<cf64>& in) {
  std::vector<cf64> out(in.size());
  transform(in.data(), 1, in.size(), unit_roots(in.size()), out.data());
  return out;
}

// exp(-j * 2 * pi * f0 * t) at the end of the CP of symbol l.
cf64 compensation(const Carrier& carrier, uint32_t slot, size_t l) {
  const auto rate = static_cast<int64_t>(carrier.sample_rate_hz());
  const auto at =
      static_cast<int64_t>(slot % 2 * carrier.slot_samples() + symbol_start(carrier.fft_size, l) +
                           cp_length(carrier.fft_size, l));
  const int64_t rest = carrier.center_hz % rate * at % rate;
  return std::polar(1.0,
                    -2 * std::numbers::pi * static_cast<double>(rest) / static_cast<double>(rate));
}

// Bin of subcarrier k of a grid.
size_t bin_of(const Carrier& carrier, size_t k) {
  return (k + carrier.fft_size - size_t{6} * carrier.n_rb) % carrier.fft_size;
}

}  // namespace

Grid& Grid::operator+=(const Grid& other) {
  if (other.width_ != width_) {
    throw std::invalid_argument("grids of different carriers");
  }
  for (size_t i = 0; i < values_.size(); ++i) {
    values_[i] += other.values_[i];
  }
  return *this;
}

void Grid::add(const vectors::Field& field, size_t first_symbol, double amplitude) {
  const std::span<const cf32> source = field.array<cf32>();
  if (field.shape().size() != 2 || field.shape()[1] != width_) {
    throw std::invalid_argument("the field is no grid of this carrier");
  }
  for (size_t i = 0; i < source.size(); ++i) {
    values_.at(first_symbol * width_ + i) += amplitude * cf64(source[i]);
  }
}

bool Grid::is_silent(size_t l) const {
  const std::span<const cf64> values = symbol(l);
  return std::all_of(values.begin(), values.end(), [](cf64 x) { return x == cf64{}; });
}

size_t cp_length(size_t fft_size, size_t l) noexcept {
  return 9 * fft_size / 128 + (l == 0 ? fft_size / 64 : 0);
}

size_t symbol_start(size_t fft_size, size_t l) noexcept {
  return l == 0 ? 0 : fft_size / 64 + l * (fft_size + 9 * fft_size / 128);
}

std::vector<cf64> modulate(const Carrier& carrier, uint32_t slot, const Grid& grid) {
  const size_t size = carrier.fft_size;
  std::vector<cf64> samples(carrier.slot_samples());
  for (size_t l = 0; l < kSymbols; ++l) {
    if (grid.is_silent(l)) {
      continue;
    }
    std::vector<cf64> bins(size);
    for (size_t k = 0; k < grid.width(); ++k) {
      bins[bin_of(carrier, k)] = grid.at(l, k);
    }
    const std::vector<cf64> useful = transform(bins);
    const cf64 factor = compensation(carrier, slot, l);
    const size_t cp = cp_length(size, l);
    for (size_t n = 0; n < cp + size; ++n) {
      samples[symbol_start(size, l) + n] = factor * useful[(n + size - cp) % size];
    }
  }
  return samples;
}

Grid demodulate(const Carrier& carrier, uint32_t slot, std::span<const cs16> samples) {
  const size_t size = carrier.fft_size;
  Grid grid(carrier.n_rb);
  for (size_t l = 0; l < kSymbols; ++l) {
    const size_t begin = symbol_start(size, l) + cp_length(size, l);
    std::vector<cf64> window(size);
    for (size_t n = 0; n < size; ++n) {
      // The conjugate turns the inverse transform into the forward one.
      window[n] = cf64{static_cast<double>(samples[begin + n].i),
                       -static_cast<double>(samples[begin + n].q)};
    }
    const std::vector<cf64> bins = transform(window);
    const cf64 factor = std::conj(compensation(carrier, slot, l)) / static_cast<double>(size);
    for (size_t k = 0; k < grid.width(); ++k) {
      grid.at(l, k) = factor * std::conj(bins[bin_of(carrier, k)]);
    }
  }
  return grid;
}

std::vector<cf64> map_bits(std::span<const uint8_t> bits, size_t qm) {
  const double scale = 1 / std::sqrt(2.0 * (std::pow(2.0, static_cast<double>(qm)) - 1) / 3);
  const size_t n_levels = qm / 2;
  const auto axis = [&](const uint8_t* bit) {
    const auto sign = [&](size_t level) { return bit[2 * level] != 0 ? -1.0 : 1.0; };
    double value = 1;
    for (size_t level = n_levels - 1; level > 0; --level) {
      value = std::pow(2.0, static_cast<double>(n_levels - level)) - sign(level) * value;
    }
    return scale * sign(0) * value;
  };
  std::vector<cf64> symbols(bits.size() / qm);
  for (size_t i = 0; i < symbols.size(); ++i) {
    symbols[i] = {axis(&bits[i * qm]), axis(&bits[i * qm + 1])};
  }
  return symbols;
}

double decision_distance(size_t qm) {
  return 1 / std::sqrt(2.0 * (std::pow(2.0, static_cast<double>(qm)) - 1) / 3);
}

double amplitude_of_db(double db) { return std::pow(10.0, db / 20); }
double power_of_db(double db) { return std::pow(10.0, db / 10); }

}  // namespace gstack::phy::backend
