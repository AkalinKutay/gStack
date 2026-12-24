#include "phy/modulation/mapper.h"

#include <array>

#include "common/simd/cpu.h"
#include "phy/modulation/mapper_kernels.h"

namespace gstack::phy {
namespace detail {
namespace {

struct KernelList {
  std::array<const MapperKernels*, 2> table{};
  size_t size = 0;
};

const KernelList& runnable() noexcept {
  static const KernelList list = [] {
    KernelList kernels;
    kernels.table[kernels.size++] = &scalar::kMapper;
#if GSTACK_HAVE_AVX2
    if (simd::cpu().avx2) {
      kernels.table[kernels.size++] = &avx2::kMapper;
    }
#endif
    return kernels;
  }();
  return list;
}

// Before main(): the first call on a real-time thread must not read the environment.
[[maybe_unused]] const MapperKernels& at_startup = mapper_kernels();

}  // namespace

const MapperKernels& mapper_kernels() noexcept {
  static const MapperKernels& chosen = *runnable().table[runnable().size - 1];
  return chosen;
}

std::span<const MapperKernels* const> runnable_mapper_kernels() noexcept {
  return std::span(runnable().table).first(runnable().size);
}

void map(const MapperKernels& kernels, uint8_t qam_order, const uint8_t* bits, size_t first,
         float amplitude, std::span<cf32> symbols) noexcept {
  GSTACK_ASSERT(is_qam_order(qam_order));
  LevelTable levels = kLevels[qam_order / 2U - 1U];
  for (float& level : levels) {
    level *= amplitude;
  }
  kernels.map(qam_order, levels, bits, first, symbols.data(), symbols.size());
}

}  // namespace detail

void map(uint8_t qam_order, const uint8_t* bits, size_t first, float amplitude,
         std::span<cf32> symbols) noexcept {
  detail::map(detail::mapper_kernels(), qam_order, bits, first, amplitude, symbols);
}

}  // namespace gstack::phy
