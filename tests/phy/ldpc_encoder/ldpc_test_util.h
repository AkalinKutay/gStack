#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <random>
#include <span>
#include <vector>

#include "phy/ldpc/tables/ts38212_ldpc.h"

// Test side of the LDPC chain, one byte per bit and written straight from the formulas of
// TS 38.212 V17.13.0; shares nothing with src/phy/ldpc but the tables of the standard.
namespace gstack::phy::test {

using Bits = std::vector<uint8_t>;  // 0 or 1 each

inline Bits random_bits(std::mt19937_64& random, size_t size) {
  Bits bits(size);
  std::generate(bits.begin(), bits.end(), [&] { return static_cast<uint8_t>(random() & 1); });
  return bits;
}

inline Bits slice(const Bits& bits, size_t begin, size_t size) {
  const auto from = bits.begin() + static_cast<ptrdiff_t>(begin);
  return {from, from + static_cast<ptrdiff_t>(size)};
}

inline void append(Bits& bits, const Bits& more) {
  bits.insert(bits.end(), more.begin(), more.end());
}

inline bool all_zero(const Bits& bits) {
  return std::all_of(bits.begin(), bits.end(), [](uint8_t bit) { return bit == 0; });
}

// First bit most significant; exactly as many bytes as the bits need.
inline std::vector<uint8_t> pack(std::span<const uint8_t> bits) {
  std::vector<uint8_t> bytes((bits.size() + 7) / 8);
  for (size_t i = 0; i < bits.size(); ++i) {
    bytes[i / 8] = static_cast<uint8_t>(bytes[i / 8] | bits[i] << (7 - i % 8));
  }
  return bytes;
}

template <size_t kWords>
void to_words(std::span<const uint8_t> bits, std::array<uint64_t, kWords>& words) {
  words = {};
  for (size_t i = 0; i < bits.size(); ++i) {
    words.at(i / 64) |= uint64_t{bits[i]} << (63 - i % 64);
  }
}

template <size_t kWords>
Bits to_bits(const std::array<uint64_t, kWords>& words) {
  Bits bits(64 * kWords);
  for (size_t i = 0; i < bits.size(); ++i) {
    bits[i] = static_cast<uint8_t>(words[i / 64] >> (63 - i % 64) & 1);
  }
  return bits;
}

struct GraphSize {
  uint32_t rows, columns, info_columns;
};
inline constexpr GraphSize kGraphSizes[2] = {{46, 68, 22}, {42, 52, 10}};

inline std::vector<uint16_t> lifting_sizes() {
  std::vector<uint16_t> sizes;
  for (const auto& set : ts38212::kLiftingSets) {
    std::copy_if(std::begin(set), std::end(set), std::back_inserter(sizes),
                 [](uint16_t z) { return z != 0; });
  }
  std::sort(sizes.begin(), sizes.end());
  return sizes;
}

}  // namespace gstack::phy::test
