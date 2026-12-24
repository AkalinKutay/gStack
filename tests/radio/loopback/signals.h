#pragma once

#include <complex>
#include <cstdint>
#include <random>
#include <span>
#include <vector>

#include "common/types.h"

namespace gstack::radio {

using cf64 = std::complex<double>;

// White samples with components evenly spread over +-amplitude. mt19937_64 gives the same numbers
// with every standard library; its distributions do not.
inline std::vector<cs16> white_samples(size_t count, int32_t amplitude, uint64_t seed) {
  std::mt19937_64 random(seed);
  const auto draw = [&] {
    const uint64_t range = 2 * static_cast<uint64_t>(amplitude) + 1;
    return static_cast<int16_t>(static_cast<int64_t>(random() % range) - amplitude);
  };
  std::vector<cs16> samples(count);
  for (cs16& x : samples) {
    x.i = draw();
    x.q = draw();
  }
  return samples;
}

inline cf64 to_double(cs16 x) { return {static_cast<double>(x.i), static_cast<double>(x.q)}; }

// Sum of received[k] * conj(sent[k]).
inline cf64 correlate(std::span<const cs16> received, std::span<const cs16> sent) {
  cf64 sum = 0;
  for (size_t k = 0; k < sent.size(); ++k)
    sum += to_double(received[k]) * std::conj(to_double(sent[k]));
  return sum;
}

inline double energy(std::span<const cs16> samples) {
  double sum = 0;
  for (const cs16 x : samples) sum += std::norm(to_double(x));
  return sum;
}

}  // namespace gstack::radio
