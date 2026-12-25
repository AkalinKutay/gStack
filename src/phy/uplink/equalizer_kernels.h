#pragma once

// Kernels behind equalize(). Internal to uplink/ and its tests. The paths agree within the bound of
// kernels_test.cpp.

#include <array>
#include <cstddef>
#include <span>

#include "common/types.h"

namespace gstack::phy::detail {

inline constexpr size_t kMaxRxAntennas = 2;   // ConfigRequest.n_rx (phy.md 6.3)
inline constexpr size_t kMaxTimeWeights = 4;  // DM-RS symbols that one channel value is made of

// A resource element with a smaller channel power is erased: symbol 0 with an infinite noise
// variance, of which demap() makes LLRs of 0. The quotients would be 0 / 0 or overflow, and that
// ends up as certain, wrong bits.
inline constexpr float kMinChannelPower = 1e-30F;

struct EqualizerInput {
  size_t n_antennas = 0, n_weights = 0;
  std::array<const cf32*, kMaxRxAntennas> received{};
  std::array<std::array<const cf32*, kMaxTimeWeights>, kMaxRxAntennas> channel{};
  std::array<float, kMaxTimeWeights> weight{};
  cf32 rotation{1, 0};  // of absolute value 1
  float noise_var = 0;  // before the division by the channel power
};

struct EqualizerKernels {
  const char* name;
  // With h[a][k] = sum over w of weight[w] channel[a][w][k] and p[k] = sum over a of |h[a][k]|^2:
  //   symbols[k] = rotation (sum over a of received[a][k] conj(h[a][k])) / p[k]
  //   noise_var[k] = in.noise_var / p[k]
  // or 0 and infinity for p[k] < kMinChannelPower.
  void (*equalize)(const EqualizerInput& in, cf32* symbols, float* noise_var, size_t n) noexcept;
};

namespace scalar {
extern const EqualizerKernels kEqualizer;
}  // namespace scalar
namespace avx2 {
extern const EqualizerKernels kEqualizer;
}  // namespace avx2

// Every path that this build contains and this process may use, scalar first.
std::span<const EqualizerKernels* const> runnable_equalizer_kernels() noexcept;
// The path of equalize(): the last one.
const EqualizerKernels& equalizer_kernels() noexcept;

}  // namespace gstack::phy::detail
