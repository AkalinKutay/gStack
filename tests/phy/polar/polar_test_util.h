#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <random>
#include <span>
#include <vector>

#include "phy/crc/polynomial.h"
#include "phy/polar/encoder.h"
#include "tests/vectors/io/vector_file.h"

namespace gstack::phy::test {

using Bits = std::vector<uint8_t>;  // one bit per element

// Exactly as many bytes as the bits need, so that ASan sees every access beyond them.
inline std::vector<uint8_t> pack(std::span<const uint8_t> bits) {
  std::vector<uint8_t> bytes((bits.size() + 7) / 8);
  for (size_t i = 0; i < bits.size(); ++i) {
    bytes[i / 8] = static_cast<uint8_t>(bytes[i / 8] | bits[i] << (7 - i % 8));
  }
  return bytes;
}

inline Bits random_bits(std::mt19937_64& random, size_t size) {
  Bits bits(size);
  std::generate(bits.begin(), bits.end(), [&] { return static_cast<uint8_t>(random() & 1); });
  return bits;
}

inline Bits unpack(const PolarBits& bits, size_t size) {
  Bits result(size);
  for (size_t i = 0; i < size; ++i) {
    result[i] = static_cast<uint8_t>(bits[i / 64] >> (i % 64) & 1);
  }
  return result;
}

inline std::vector<uint32_t> indices(const PolarBits& bits) {
  std::vector<uint32_t> result;
  for (uint32_t i = 0; i < kMaxPolarN; ++i) {
    if ((bits[i / 64] >> (i % 64) & 1) != 0) {
      result.push_back(i);
    }
  }
  return result;
}

inline PolarParams params_of(const vectors::Case& c) {
  const auto value = [&c](const char* name) { return c[name].integer(); };
  return {.k = static_cast<uint16_t>(value("k")),
          .e = static_cast<uint16_t>(value("e")),
          .n_max = static_cast<uint8_t>(value("n_max")),
          .i_il = value("i_il") != 0,
          .i_bil = value("i_bil") != 0,
          .n_pc = static_cast<uint8_t>(value("n_pc")),
          .n_pc_wm = static_cast<uint8_t>(value("n_pc_wm"))};
}

inline CrcType crc_of_length(int64_t length) {
  return length == 24 ? CrcType::Crc24C : length == 11 ? CrcType::Crc11 : CrcType::Crc6;
}

// LLRs of bits sent with one bit per axis of a QPSK symbol at E_s/N_0 = snr_db, times scale.
inline std::vector<int8_t> receive(std::mt19937_64& random, std::span<const uint8_t> bits,
                                   double snr_db, double scale) {
  const double snr = std::pow(10.0, snr_db / 10);
  std::normal_distribution<double> noise(0, 1 / std::sqrt(snr));
  std::vector<int8_t> llr(bits.size());
  for (size_t i = 0; i < bits.size(); ++i) {
    const double y = (bits[i] != 0 ? -1.0 : 1.0) + noise(random);
    llr[i] = static_cast<int8_t>(std::lrint(std::clamp(2 * snr * y * scale, -127.0, 127.0)));
  }
  return llr;
}

}  // namespace gstack::phy::test
