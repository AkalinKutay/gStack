#pragma once

// Included by common/arch/arch.h only.

#include <asm/hwcap.h>
#include <sys/auxv.h>

#include <cstdint>

namespace gstack::arch {

inline void cpu_relax() noexcept { __asm__ __volatile__("yield"); }

// Arm generic timer: constant rate, one system counter for all CPUs.
inline uint64_t ticks() noexcept {
  uint64_t value = 0;
  __asm__ __volatile__("mrs %0, cntvct_el0" : "=r"(value));
  return value;
}

inline int64_t ticks_to_ns(uint64_t t) noexcept {
  static const uint64_t factor = [] {
    uint64_t hz = 0;
    __asm__("mrs %0, cntfrq_el0" : "=r"(hz));
    return detail::ns_per_tick_q32(hz);
  }();
  return detail::scale_q32(t, factor);
}

inline const CpuFeatures& cpu_features() noexcept {
  static const CpuFeatures features = [] {
    const unsigned long hwcap = getauxval(AT_HWCAP);
    const auto all = [hwcap](unsigned long mask) noexcept { return (hwcap & mask) == mask; };
    CpuFeatures f;
    // The instructions g++ may emit for -march=armv8.2-a beyond Armv8.0.
    f.baseline = all(HWCAP_ASIMD | HWCAP_CRC32 | HWCAP_ATOMICS | HWCAP_ASIMDRDM);
    f.neon = f.baseline;
    f.armce = f.baseline && all(HWCAP_AES | HWCAP_PMULL | HWCAP_SHA1 | HWCAP_SHA2);
    return f;
  }();
  return features;
}

}  // namespace gstack::arch
