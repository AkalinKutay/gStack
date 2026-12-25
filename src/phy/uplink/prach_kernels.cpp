#include "phy/uplink/prach_kernels.h"

#include <array>

#include "common/simd/cpu.h"

namespace gstack::phy::detail {
namespace {

struct KernelList {
  std::array<const PrachKernels*, 2> table{};
  size_t size = 0;
};

const KernelList& runnable() noexcept {
  static const KernelList list = [] {
    KernelList kernels;
    kernels.table[kernels.size++] = &scalar::kPrach;
#if GSTACK_HAVE_AVX2
    if (simd::cpu().avx2) {
      kernels.table[kernels.size++] = &avx2::kPrach;
    }
#endif
    return kernels;
  }();
  return list;
}

// Chosen before main(): the first call on a real-time thread must not read the environment.
[[maybe_unused]] const PrachKernels& at_startup = prach_kernels();

}  // namespace

std::span<const PrachKernels* const> runnable_prach_kernels() noexcept {
  return std::span(runnable().table).first(runnable().size);
}

const PrachKernels& prach_kernels() noexcept {
  static const PrachKernels& chosen = *runnable().table[runnable().size - 1];
  return chosen;
}

}  // namespace gstack::phy::detail
