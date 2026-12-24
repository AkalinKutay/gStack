#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

#include "phy/common/resource_grid.h"

// Samples of a slot with 30 kHz subcarrier spacing and normal CP at a sample rate of
// fft_size * 30 kHz, TS 38.211 V17.11.0 5.3.1. l: symbol of the slot.
namespace gstack::phy {

// phy.md 1.2: 768 for 20 MHz and 1536 for 40 MHz. All of them hold the CP in whole samples.
inline constexpr std::array<uint16_t, 4> kOfdmFftSizes = {768, 1024, 1536, 2048};

inline constexpr size_t kSlotsPerSubframe = 2;  // TS 38.211 V17.11.0 Table 4.3.2-1
inline constexpr size_t kSymbolsPerSubframe = kSlotsPerSubframe * kSymbolsPerSlot;

constexpr bool is_ofdm_fft_size(size_t fft_size) noexcept {
  return std::ranges::find(kOfdmFftSizes, fft_size) != kOfdmFftSizes.end();
}

constexpr size_t slot_samples(size_t fft_size) noexcept { return 15 * fft_size; }

// 144 * kappa * Tc / 2 is 9/128 of the useful part; symbols 0 and 14 of the subframe, the first
// ones of both slots, have 16 * kappa * Tc more, 1/64.
constexpr size_t cp_samples(size_t fft_size, size_t l) noexcept {
  return 9 * fft_size / 128 + (l == 0 ? fft_size / 64 : 0);
}

// First sample of the CP.
constexpr size_t symbol_start(size_t fft_size, size_t l) noexcept {
  return l == 0 ? 0 : fft_size / 64 + l * (fft_size + 9 * fft_size / 128);
}

}  // namespace gstack::phy
