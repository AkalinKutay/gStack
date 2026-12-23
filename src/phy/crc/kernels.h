#pragma once

// Kernels behind crc(). Internal to crc/ and its tests.

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "common/rt/rt_path.h"
#include "common/types.h"
#include "phy/crc/polynomial.h"

namespace gstack::phy::detail {

// All six polynomials run through the same code as P(D) = generator * D^(32 - length), of degree
// 32: the remainder sits in the upper bits of a 32-bit word.
struct alignas(kCacheLine) CrcConstants {
  // Folding: a 128-bit block A = H * D^64 + L that n bits follow is congruent to
  // H * (D^(n + 64) mod P) + L * (D^n mod P). Index 0 multiplies L, index 1 multiplies H.
  uint64_t fold_1024[2];
  uint64_t fold_256[2];
  uint64_t fold_128[2];
  // Reduction of 128 bits times D^32: D^64 mod P and D^96 mod P, then Barrett.
  uint64_t reduce[2];
  uint64_t barrett[2];  // P, floor(D^64 / P)
  uint32_t table[256];  // i * D^32 mod P
};

// Of the CRC type, built at compile time.
const CrcConstants& crc_constants(CrcType type) noexcept;

struct CrcKernels {
  const char* name;
  // data * D^32 mod P for size bytes, first bit most significant.
  uint32_t (*remainder)(const CrcConstants& constants, const uint8_t* data, size_t size) noexcept;
};

namespace scalar {
GSTACK_RT uint32_t remainder(const CrcConstants& constants, const uint8_t* data,
                             size_t size) noexcept;
}  // namespace scalar
namespace vpclmul {
GSTACK_RT uint32_t remainder(const CrcConstants& constants, const uint8_t* data,
                             size_t size) noexcept;
}  // namespace vpclmul
namespace armce {
GSTACK_RT uint32_t remainder(const CrcConstants& constants, const uint8_t* data,
                             size_t size) noexcept;
}  // namespace armce

GSTACK_RT uint32_t crc(const CrcKernels& kernels, CrcType type, const uint8_t* bits,
                       size_t n_bits) noexcept;

// The path of this process, which crc() takes; fixed before main().
GSTACK_RT const CrcKernels& crc_kernels() noexcept;

// Every path that this build contains and this process may use, scalar first and the fastest last.
// For tests and benchmarks.
std::span<const CrcKernels* const> runnable_crc_kernels() noexcept;

}  // namespace gstack::phy::detail
