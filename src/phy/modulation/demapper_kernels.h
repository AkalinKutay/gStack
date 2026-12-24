#pragma once

// Kernels behind demap() and descramble(). Internal to modulation/ and its tests.
//
// One axis of a constellation has the levels A, 3A, ... on both sides of 0, and the sign of
//   t_0 = x,  t_1 = 2^(M-1) A - |t_0|,  ...,  t_(M-1) = 2A - |t_(M-2)|      (M = Q_m / 2)
// is the hard decision for its bits, positive for 0: the brackets of TS 38.211 5.1.4 to 5.1.6 from
// the outside inwards. |t_k| is the distance to the nearest point where bit k changes. The nearest
// level with the other value of bit k lies A behind that point, the nearest level of all in the
// distance | |t_(M-1)| - A |. The difference of the squares needs no search and no table:
//   |t_k| (|t_k| + 2A) + |t_(M-1)| (2A - |t_(M-1)|)      and  4A |t_(M-1)|  for the last bit.
//
// All paths do these operations in the same order, with the same rounding and fused only where fma
// is written out: their results are equal bit by bit.

#include <cstddef>
#include <cstdint>
#include <span>

#include "common/rt/rt_path.h"
#include "common/types.h"
#include "phy/modulation/constellation.h"

namespace gstack::phy::detail {

// Smaller noise variances count as this one, which keeps the weight of a symbol finite.
inline constexpr float kMinNoiseVar = 1e-30F;

struct DemapperKernels {
  const char* name;
  void (*demap)(uint8_t qam_order, const cf32* symbols, const float* noise_var, size_t n,
                float llr_scale, int8_t* llr) noexcept;
  void (*descramble)(const uint8_t* sequence, int8_t* llr, size_t n) noexcept;
};

namespace scalar {
extern const DemapperKernels kDemapper;
}  // namespace scalar
namespace avx2 {
extern const DemapperKernels kDemapper;
}  // namespace avx2
namespace neon {  // demapper_neon.cpp: work package J8
extern const DemapperKernels kDemapper;
}  // namespace neon

// Every path that this build contains and this process may use, scalar first.
std::span<const DemapperKernels* const> runnable_demapper_kernels() noexcept;
// The path of demap() and descramble(): the last one.
const DemapperKernels& demapper_kernels() noexcept;

// demap() on a given path.
GSTACK_RT void demap(const DemapperKernels& kernels, uint8_t qam_order,
                     std::span<const cf32> symbols, std::span<const float> noise_var,
                     float llr_scale, std::span<int8_t> llr) noexcept;

}  // namespace gstack::phy::detail
