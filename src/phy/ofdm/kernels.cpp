#include "phy/ofdm/kernels.h"

#include <array>

#include "common/simd/cpu.h"

namespace gstack::phy::detail {
namespace {

struct KernelList {
  std::array<const OfdmKernels*, 2> table{};
  size_t size = 0;
};

const KernelList& runnable() noexcept {
  static const KernelList list = [] {
    KernelList kernels;
    kernels.table[kernels.size++] = &scalar::kOfdm;
#if GSTACK_HAVE_AVX2
    if (simd::cpu().avx2) {
      kernels.table[kernels.size++] = &avx2::kOfdm;
    }
#endif
#if GSTACK_HAVE_NEON
    if (simd::cpu().neon) {
      kernels.table[kernels.size++] = &neon::kOfdm;
    }
#endif
    return kernels;
  }();
  return list;
}

// Chosen before main(): the first call on a real-time thread must not read the environment.
[[maybe_unused]] const OfdmKernels& at_startup = ofdm_kernels();

}  // namespace

std::span<const OfdmKernels* const> runnable_ofdm_kernels() noexcept {
  return std::span(runnable().table).first(runnable().size);
}

const OfdmKernels& ofdm_kernels() noexcept {
  static const OfdmKernels& chosen = *runnable().table[runnable().size - 1];
  return chosen;
}

}  // namespace gstack::phy::detail
