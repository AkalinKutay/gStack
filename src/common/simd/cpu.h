#pragma once

#include "common/arch/arch.h"

namespace gstack::simd {

// Instruction sets the kernel tables may use: arch::cpu_features() limited by the environment
// variable GSTACK_SIMD = scalar | native | auto (platform.md 5). Fixed at the first call. Stops the
// process if the CPU lacks the baseline the code is compiled for or GSTACK_SIMD is invalid.
//
//   const Kernels& chosen() noexcept {
//   #if GSTACK_HAVE_AVX2
//     if (simd::cpu().avx2) return kernels_avx2;
//   #endif
//     return kernels_scalar;
//   }
//   const Kernels& kernels() noexcept {
//     static const Kernels& table = chosen();
//     return table;
//   }
//
// chosen() is no lambda: g++ 13 takes the reference that a lambda returns for a dangling one.
const arch::CpuFeatures& cpu() noexcept;

}  // namespace gstack::simd
