#pragma once

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>

#include "common/rt/rt_path.h"

namespace gstack::phy {

static_assert(std::endian::native == std::endian::little);

inline constexpr size_t kMaxPolarN = 1024;
inline constexpr size_t kMaxPolarE = 8192;  // TS 38.212 V17.13.0 5.4.1.3

// Inputs of TS 38.212 V17.13.0 5.3.1 and 5.4.1 for one code block, named as there.
struct PolarParams {
  uint16_t k;  // with the CRC bits
  uint16_t e;
  uint8_t n_max;
  bool i_il, i_bil;
  uint8_t n_pc, n_pc_wm;
};

// PBCH and PDCCH: TS 38.212 V17.13.0 7.1.4, 7.1.5, 7.3.3, 7.3.4.
[[nodiscard]] constexpr PolarParams polar_dl_params(size_t k, size_t e) noexcept {
  return {.k = static_cast<uint16_t>(k),
          .e = static_cast<uint16_t>(e),
          .n_max = 9,
          .i_il = true,
          .i_bil = false,
          .n_pc = 0,
          .n_pc_wm = 0};
}

// One code block of UCI: TS 38.212 V17.13.0 6.3.1.3.1, 6.3.1.4.1.
[[nodiscard]] constexpr PolarParams polar_uci_params(size_t k, size_t e) noexcept {
  const bool parity = k <= 25;
  return {.k = static_cast<uint16_t>(k),
          .e = static_cast<uint16_t>(e),
          .n_max = 10,
          .i_il = false,
          .i_bil = true,
          .n_pc = static_cast<uint8_t>(parity ? 3 : 0),
          .n_pc_wm = static_cast<uint8_t>(parity && e + 3 > k + 192 ? 1 : 0)};
}

// One bit per index of u or d: index j is bit j % 64 of word j / 64.
using PolarBits = std::array<uint64_t, kMaxPolarN / 64>;

// First bit in the least significant position of the word to first bit in the most significant
// position of its first byte in memory.
[[nodiscard]] constexpr uint64_t reverse_in_bytes(uint64_t bits) noexcept {
  bits = (bits >> 1 & 0x5555555555555555) | (bits & 0x5555555555555555) << 1;
  bits = (bits >> 2 & 0x3333333333333333) | (bits & 0x3333333333333333) << 2;
  return (bits >> 4 & 0x0F0F0F0F0F0F0F0F) | (bits & 0x0F0F0F0F0F0F0F0F) << 4;
}

enum class PolarRateMatching : uint8_t { Repetition, Puncturing, Shortening };

struct PolarCode {
  PolarParams params{};
  uint16_t n = 0;
  PolarRateMatching rate_matching = PolarRateMatching::Repetition;
  PolarBits info{};    // Q_I, the parity check positions included
  PolarBits parity{};  // Q_PC
};

// Code length, rate matching mode and bit positions of TS 38.212 V17.13.0 5.3.1, 5.3.1.2 and
// 5.4.1.1. Returns false if the standard defines no code for the parameters: K + n_PC above E or N,
// E above 8192, K above 164 with input interleaving.
[[nodiscard]] GSTACK_RT bool make_polar_code(const PolarParams& params, PolarCode& code) noexcept;

// x * G_N; G_N is its own inverse.
GSTACK_RT void polar_transform(PolarBits& x, size_t n) noexcept;

// Input interleaving, parity check bits and u * G_N of TS 38.212 V17.13.0 5.3.1. c: K bits, first
// bit most significant.
GSTACK_RT void polar_encode(const PolarCode& code, const uint8_t* c, PolarBits& d) noexcept;

// c'_k = c_(pattern[k]), TS 38.212 V17.13.0 5.3.1.1 with I_IL = 1; K entries.
GSTACK_RT void polar_input_interleaver(size_t k, std::array<uint8_t, 164>& pattern) noexcept;

}  // namespace gstack::phy
