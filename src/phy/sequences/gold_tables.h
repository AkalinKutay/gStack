#pragma once

#include <cstddef>
#include <cstdint>

// Constants of the Gold sequence, TS 38.211 V17.11.0 5.2.1. Plain arrays, for the CPU and the GPU.
namespace gstack::phy {

// x(n + 31) is the sum of x(n + i) over the set bits i.
inline constexpr uint32_t kGoldX1Taps = 0b1001;
inline constexpr uint32_t kGoldX2Taps = 0b1111;

inline constexpr uint32_t kGoldWarmUp = 1600;  // N_C

namespace detail {

constexpr uint32_t gold_multiply(uint32_t a, uint32_t b, uint32_t taps) noexcept {
  uint32_t product = 0;
  for (uint32_t bit = uint32_t{1} << 30; bit != 0; bit >>= 1) {
    product <<= 1;
    if (product >> 31 != 0) {
      product ^= uint32_t{1} << 31 | taps;
    }
    if ((b & bit) != 0) {
      product ^= a;
    }
  }
  return product;
}

}  // namespace detail

// Jumps by n = sum of digit[level] * 256^level: one step per level, in any order. In a step,
// x(k + distance) is the sum of x(k + i) over the set bits i of power[level][digit[level]], which
// is D^distance modulo the polynomial of the recurrence.
struct GoldJumps {
  static constexpr uint32_t kDigitBits = 8;
  uint32_t power[5][size_t{1} << kDigitBits];

  // The distances of level 0 are offset + digit, offset < 2^16.
  constexpr GoldJumps(uint32_t taps, uint32_t offset) noexcept : power{} {
    uint32_t step = 0b10;  // D
    for (auto& level : power) {
      uint32_t entry_power = 1;
      for (uint32_t& entry : level) {
        entry = entry_power;
        entry_power = detail::gold_multiply(entry_power, step, taps);
      }
      step = entry_power;
    }
    const uint32_t first =
        detail::gold_multiply(power[1][offset / 256], power[0][offset % 256], taps);
    for (uint32_t& entry : power[0]) {
      entry = detail::gold_multiply(entry, first, taps);
    }
  }
};

// For x1 from kGoldX1Start on, for x2 from c_init on: both reach c(n) with the digits of n.
inline constexpr GoldJumps kGoldX1Jumps(kGoldX1Taps, 0);
inline constexpr GoldJumps kGoldX2Jumps(kGoldX2Taps, kGoldWarmUp);

// x1(N_C + i) in bit i, i = 0, ..., 30: the same for every sequence.
inline constexpr uint32_t kGoldX1Start = [] {
  uint32_t state = 1;  // x1(0) = 1, x1(n) = 0 for n = 1, ..., 30
  for (uint32_t n = 0; n < kGoldWarmUp; ++n) {
    state = state >> 1 | ((state ^ state >> 3) & 1) << 30;
  }
  return state;
}();

}  // namespace gstack::phy
