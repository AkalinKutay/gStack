#pragma once

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <random>
#include <span>
#include <stdexcept>
#include <vector>

#include "common/types.h"

namespace gstack::phy::test {

inline constexpr uint8_t kOrders[] = {2, 4, 6, 8};

using Bits = std::vector<uint8_t>;  // one bit per element

inline Bits random_bits(std::mt19937_64& random, size_t size) {
  Bits bits(size);
  std::generate(bits.begin(), bits.end(), [&] { return static_cast<uint8_t>(random() & 1); });
  return bits;
}

// Exactly as many bytes as the bits need, so that ASan sees every access beyond them.
inline std::vector<uint8_t> pack(std::span<const uint8_t> bits) {
  std::vector<uint8_t> bytes((bits.size() + 7) / 8);
  for (size_t i = 0; i < bits.size(); ++i) {
    bytes[i / 8] = static_cast<uint8_t>(bytes[i / 8] | bits[i] << (7 - i % 8));
  }
  return bytes;
}

// d(0) for b(0) ... b(Q_m - 1), typed in from the formulas of TS 38.211 V17.11.0 5.1.3 to 5.1.6.
inline std::complex<double> modulate(std::span<const uint8_t> b) {
  const auto s = [&b](size_t i) { return 1.0 - 2.0 * b[i]; };
  switch (b.size()) {
    case 2:
      return std::complex<double>(s(0), s(1)) / std::sqrt(2.0);
    case 4:
      return std::complex<double>(s(0) * (2 - s(2)), s(1) * (2 - s(3))) / std::sqrt(10.0);
    case 6:
      return std::complex<double>(s(0) * (4 - s(2) * (2 - s(4))), s(1) * (4 - s(3) * (2 - s(5)))) /
             std::sqrt(42.0);
    case 8:
      return std::complex<double>(s(0) * (8 - s(2) * (4 - s(4) * (2 - s(6)))),
                                  s(1) * (8 - s(3) * (4 - s(5) * (2 - s(7))))) /
             std::sqrt(170.0);
    default:
      throw std::invalid_argument("modulation order");
  }
}

// constellation[label], b(0) the most significant bit of the label.
inline std::vector<std::complex<double>> constellation(uint8_t qam_order) {
  std::vector<std::complex<double>> points;
  for (size_t label = 0; label < size_t{1} << qam_order; ++label) {
    Bits bits(qam_order);
    for (size_t k = 0; k < qam_order; ++k) {
      bits[k] = static_cast<uint8_t>(label >> (qam_order - 1 - k) & 1);
    }
    points.push_back(modulate(bits));
  }
  return points;
}

}  // namespace gstack::phy::test
