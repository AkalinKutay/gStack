#pragma once

// Processor-specific calls (platform.md 5.1, rule 2). Each architecture directory implements:
//   void cpu_relax() noexcept;                   spin-wait hint
//   uint64_t ticks() noexcept;                   constant-rate counter, equal on all CPUs
//   int64_t ticks_to_ns(uint64_t) noexcept;      for a difference of ticks() values
//   const CpuFeatures& cpu_features() noexcept;  what CPU and kernel support

#include <cstdint>

namespace gstack::arch {

// One field per kernel suffix: true if every instruction the suffix's flags allow is available.
struct CpuFeatures {
  bool baseline = false;  // everything the base flags of cmake/arch_*.cmake assume

  bool avx2 = false;
  bool vnni = false;
  bool gfni = false;
  bool aesni = false;  // with PCLMULQDQ
  bool vaes = false;
  bool vpclmul = false;

  bool neon = false;
  bool armce = false;  // AES and PMULL

  friend bool operator==(const CpuFeatures&, const CpuFeatures&) = default;
};

namespace detail {

// Q32 nanoseconds per tick: the product with a 64-bit tick count needs 128 bits, no division.
__extension__ using uint128 = unsigned __int128;

constexpr uint64_t ns_per_tick_q32(uint64_t hz) noexcept {
  return static_cast<uint64_t>((uint128{1'000'000'000} << 32) / hz);
}

constexpr int64_t scale_q32(uint64_t ticks, uint64_t factor) noexcept {
  return static_cast<int64_t>((uint128{ticks} * factor) >> 32);
}

}  // namespace detail
}  // namespace gstack::arch

#if defined(__x86_64__)
#include "common/arch/x86_64/arch_impl.h"
#elif defined(__aarch64__)
#include "common/arch/aarch64/arch_impl.h"
#else
#error "unsupported architecture"
#endif
