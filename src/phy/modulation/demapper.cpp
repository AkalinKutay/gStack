#include "phy/modulation/demapper.h"

#include <array>

#include "common/simd/cpu.h"
#include "phy/modulation/demapper_kernels.h"

namespace gstack::phy {
namespace detail {
namespace {

struct KernelList {
  std::array<const DemapperKernels*, 2> table{};
  size_t size = 0;
};

const KernelList& runnable() noexcept {
  static const KernelList list = [] {
    KernelList kernels;
    kernels.table[kernels.size++] = &scalar::kDemapper;
#if GSTACK_HAVE_AVX2
    if (simd::cpu().avx2) {
      kernels.table[kernels.size++] = &avx2::kDemapper;
    }
#endif
#if GSTACK_HAVE_NEON
    if (simd::cpu().neon) {
      kernels.table[kernels.size++] = &neon::kDemapper;
    }
#endif
    return kernels;
  }();
  return list;
}

// Before main(): the first call on a real-time thread must not read the environment.
[[maybe_unused]] const DemapperKernels& at_startup = demapper_kernels();

}  // namespace

const DemapperKernels& demapper_kernels() noexcept {
  static const DemapperKernels& chosen = *runnable().table[runnable().size - 1];
  return chosen;
}

std::span<const DemapperKernels* const> runnable_demapper_kernels() noexcept {
  return std::span(runnable().table).first(runnable().size);
}

void demap(const DemapperKernels& kernels, uint8_t qam_order, std::span<const cf32> symbols,
           std::span<const float> noise_var, float llr_scale, std::span<int8_t> llr) noexcept {
  GSTACK_ASSERT(is_qam_order(qam_order));
  GSTACK_ASSERT(noise_var.size() == symbols.size() && llr.size() == qam_order * symbols.size());
  kernels.demap(qam_order, symbols.data(), noise_var.data(), symbols.size(), llr_scale, llr.data());
}

}  // namespace detail

void demap(uint8_t qam_order, std::span<const cf32> symbols, std::span<const float> noise_var,
           float llr_scale, std::span<int8_t> llr) noexcept {
  detail::demap(detail::demapper_kernels(), qam_order, symbols, noise_var, llr_scale, llr);
}

void descramble(const uint8_t* sequence, std::span<int8_t> llr) noexcept {
  detail::demapper_kernels().descramble(sequence, llr.data(), llr.size());
}

}  // namespace gstack::phy
