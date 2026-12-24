#pragma once

// Kernels behind map(). Internal to modulation/ and its tests.

#include <cstddef>
#include <cstdint>
#include <span>

#include "common/rt/rt_path.h"
#include "common/types.h"
#include "phy/modulation/constellation.h"

namespace gstack::phy::detail {

struct MapperKernels {
  const char* name;
  // map() with the amplitude already in the levels. All paths give the same bits.
  void (*map)(uint8_t qam_order, const LevelTable& levels, const uint8_t* bits, size_t first,
              cf32* symbols, size_t n) noexcept;
};

namespace scalar {
extern const MapperKernels kMapper;
}  // namespace scalar
namespace avx2 {
extern const MapperKernels kMapper;
}  // namespace avx2

// Every path that this build contains and this process may use, scalar first.
std::span<const MapperKernels* const> runnable_mapper_kernels() noexcept;
// The path of map(): the last one.
const MapperKernels& mapper_kernels() noexcept;

// map() on a given path.
GSTACK_RT void map(const MapperKernels& kernels, uint8_t qam_order, const uint8_t* bits,
                   size_t first, float amplitude, std::span<cf32> symbols) noexcept;

}  // namespace gstack::phy::detail
