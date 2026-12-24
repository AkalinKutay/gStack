#pragma once

// Inner loops of the channel. Integers only: every implementation gives the same bytes.

#include <array>
#include <cstddef>
#include <cstdint>

#include "common/rt/rt_path.h"
#include "common/types.h"

namespace gstack::radio {

inline constexpr uint32_t kBlockSamples = 64;  // unit of the channel arithmetic

// Received signal before rounding, in 1/256 of the least significant bit.
struct BlockSum {
  alignas(kCacheLine) std::array<int32_t, kBlockSamples> i;
  alignas(kCacheLine) std::array<int32_t, kBlockSamples> q;
};
using Block = std::array<cs16, kBlockSamples>;

// A complex factor for 16-bit samples: (re + j im) * 2^-shift gives 1/256 of a bit.
// |re|, |im| <= 2^14, so that the two products of a component fit into 32 bits.
struct Factor {
  int32_t re, im;
  int shift;  // 0 ... 24
};

inline constexpr int kTurnBits = 14;  // fraction of a cs16 on the unit circle

// xoshiro128++ 1.0 (Blackman, Vigna), eight independent generators side by side: [word of the
// state][generator].
inline constexpr size_t kLanes = 8;
using RandomState = std::array<std::array<uint32_t, kLanes>, 4>;

// Box-Muller with tables: one random word per sample, 10 bits for the angle and 22 for the radius.
// The radius table is indexed by the leading bits of a float, so its steps get finer towards the
// tail; that ends at 5.6 sigma.
inline constexpr uint32_t kAngleSteps = 1024;
inline constexpr uint32_t kRadiusBits = 22;
inline constexpr uint32_t kRadiusSteps = (kRadiusBits + 1) * 256;
struct NoiseTables {
  alignas(kCacheLine) std::array<cs16, kAngleSteps> angle;       // kTurnBits
  alignas(kCacheLine) std::array<int16_t, kRadiusSteps> radius;  // at most 2^14
};

struct ChannelKernels {
  // sum += x * f for kBlockSamples samples x, which need no alignment
  void (*add_scaled)(const cs16* x, const Factor& f, BlockSum& sum) noexcept;
  // sum += x * (f * turn), each product rounded
  void (*add_turning)(const cs16* x, const Factor& f, const Block& turn, BlockSum& sum) noexcept;
  // sum += (radius * angle) * 2^-shift for the next kBlockSamples random numbers
  void (*add_noise)(const RandomState& random, const NoiseTables& tables, int shift,
                    BlockSum& sum) noexcept;
  // out = sum in whole bits, clipped to 16
  void (*round)(const BlockSum& sum, cs16* out) noexcept;
};

extern const ChannelKernels channel_kernels_scalar;
extern const ChannelKernels channel_kernels_avx2;

GSTACK_RT const ChannelKernels& channel_kernels() noexcept;  // by simd::cpu()

}  // namespace gstack::radio
