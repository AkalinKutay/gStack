#include "phy/uplink/pucch_kernels.h"

#include <array>
#include <numbers>

#include "common/simd/cpu.h"

namespace gstack::phy::detail {
namespace {

constexpr float cosine_of_twelfths(size_t n) noexcept {
  constexpr float kHalfSqrt3 = std::numbers::sqrt3_v<float> / 2;
  constexpr std::array<float, 12> kCosine = {1,  kHalfSqrt3,  0.5F,  0, -0.5F, -kHalfSqrt3,
                                             -1, -kHalfSqrt3, -0.5F, 0, 0.5F,  kHalfSqrt3};
  return kCosine[n % 12];
}

struct KernelList {
  std::array<const PucchKernels*, 2> table{};
  size_t size = 0;
};

const KernelList& runnable() noexcept {
  static const KernelList list = [] {
    KernelList kernels;
    kernels.table[kernels.size++] = &scalar::kPucch;
#if GSTACK_HAVE_AVX2
    if (simd::cpu().avx2) {
      kernels.table[kernels.size++] = &avx2::kPucch;
    }
#endif
    return kernels;
  }();
  return list;
}

// Chosen before main(): the first call on a real-time thread must not read the environment.
[[maybe_unused]] const PucchKernels& at_startup = pucch_kernels();

}  // namespace

constexpr ShiftPhases kShiftPhases = [] {
  ShiftPhases phases{};
  for (size_t k = 0; k < 12; ++k) {
    for (size_t m = 0; m < 12; ++m) {
      // cos(x) and -sin(x) = cos(x + 1/4 turn).
      const cf32 value{cosine_of_twelfths(k * m), cosine_of_twelfths(k * m + 3)};
      phases.value[k][m] = value;
      phases.times_j[k][m] = {-value.imag(), value.real()};
    }
  }
  return phases;
}();

std::span<const PucchKernels* const> runnable_pucch_kernels() noexcept {
  return std::span(runnable().table).first(runnable().size);
}

const PucchKernels& pucch_kernels() noexcept {
  static const PucchKernels& chosen = *runnable().table[runnable().size - 1];
  return chosen;
}

}  // namespace gstack::phy::detail
