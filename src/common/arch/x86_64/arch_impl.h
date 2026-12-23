#pragma once

// Included by common/arch/arch.h only.

#include <cpuid.h>
#include <immintrin.h>

#include <cstdint>
#include <ctime>

namespace gstack::arch {

inline void cpu_relax() noexcept { _mm_pause(); }

inline uint64_t ticks() noexcept { return __rdtsc(); }

namespace detail {

inline int64_t monotonic_raw_ns() noexcept {
  timespec now{};
  clock_gettime(CLOCK_MONOTONIC_RAW, &now);
  return int64_t{now.tv_sec} * 1'000'000'000 + now.tv_nsec;
}

// Reads clock and TSC together; keeps the pair with the shortest clock-to-clock distance, so a
// preemption between the reads does not shift the pair.
inline void read_clock_pair(int64_t& ns, uint64_t& tsc) noexcept {
  int64_t best = INT64_MAX;
  for (int i = 0; i < 16; ++i) {
    const int64_t before = monotonic_raw_ns();
    const uint64_t now = ticks();
    const int64_t distance = monotonic_raw_ns() - before;
    if (distance < best) {
      best = distance;
      ns = before + distance / 2;
      tsc = now;
    }
  }
}

// Measures for 20 ms.
inline uint64_t measure_tsc_hz() noexcept {
  int64_t ns0 = 0;
  int64_t ns1 = 0;
  uint64_t tsc0 = 0;
  uint64_t tsc1 = 0;
  read_clock_pair(ns0, tsc0);
  while (monotonic_raw_ns() - ns0 < 20'000'000) {
    cpu_relax();
  }
  read_clock_pair(ns1, tsc1);
  return static_cast<uint64_t>(uint128{tsc1 - tsc0} * 1'000'000'000 /
                               static_cast<uint64_t>(ns1 - ns0));
}

// CPUID leaf 15H (Intel SDM Vol. 2A): TSC frequency = ECX * EBX / EAX. AMD processors and virtual
// machines leave it empty.
inline uint64_t tsc_hz(unsigned eax, unsigned ebx, unsigned ecx) noexcept {
  if (eax != 0 && ebx != 0 && ecx != 0) {
    return uint64_t{ecx} * ebx / eax;
  }
  return measure_tsc_hz();
}

inline uint64_t tsc_hz() noexcept {
  unsigned eax = 0;
  unsigned ebx = 0;
  unsigned ecx = 0;
  unsigned edx = 0;
  __get_cpuid_count(0x15, 0, &eax, &ebx, &ecx, &edx);  // leaves zeros if there is no such leaf
  return tsc_hz(eax, ebx, ecx);
}

// The registers that decide the features; zero where the CPU has no such leaf.
struct CpuidRegisters {
  unsigned leaf1_ecx = 0;
  unsigned leaf7_ebx = 0;
  unsigned leaf7_ecx = 0;
  unsigned leaf7_1_eax = 0;
  unsigned ext1_ecx = 0;  // leaf 80000001H
  unsigned xcr0 = 0;      // register state the kernel saves
};

inline CpuidRegisters read_cpuid() noexcept {
  CpuidRegisters r;
  unsigned eax = 0;
  unsigned ebx = 0;
  unsigned ecx = 0;
  unsigned edx = 0;
  __get_cpuid(1, &eax, &ebx, &r.leaf1_ecx, &edx);
  if ((r.leaf1_ecx & bit_OSXSAVE) != 0) {
    __asm__("xgetbv" : "=a"(r.xcr0), "=d"(edx) : "c"(0));
  }
  if (__get_cpuid_count(7, 0, &eax, &r.leaf7_ebx, &r.leaf7_ecx, &edx) != 0 && eax >= 1) {
    __get_cpuid_count(7, 1, &r.leaf7_1_eax, &ebx, &ecx, &edx);
  }
  __get_cpuid(0x80000001, &eax, &ebx, &r.ext1_ecx, &edx);
  return r;
}

constexpr CpuFeatures decode_cpuid(const CpuidRegisters& r) noexcept {
  const auto all = [](unsigned reg, unsigned mask) noexcept { return (reg & mask) == mask; };
  // x86-64-v3 as defined by the x86-64 psABI, on top of v2 (implied by AVX2).
  constexpr unsigned kLeaf1 = bit_AVX | bit_FMA | bit_F16C | bit_MOVBE;
  constexpr unsigned kLeaf7 = bit_AVX2 | bit_BMI | bit_BMI2;
  constexpr unsigned kXmmYmmState = 0x6;
  CpuFeatures f;
  f.avx2 = all(r.leaf1_ecx, kLeaf1) && all(r.leaf7_ebx, kLeaf7) && all(r.ext1_ecx, bit_LZCNT) &&
           all(r.xcr0, kXmmYmmState);
  f.baseline = f.avx2;
  f.vnni = f.avx2 && all(r.leaf7_1_eax, bit_AVXVNNI);
  f.gfni = f.avx2 && all(r.leaf7_ecx, bit_GFNI);
  f.aesni = f.avx2 && all(r.leaf1_ecx, bit_AES | bit_PCLMUL);
  f.vaes = f.aesni && all(r.leaf7_ecx, bit_VAES);
  f.vpclmul = f.aesni && all(r.leaf7_ecx, bit_VPCLMULQDQ);
  return f;
}

}  // namespace detail

inline int64_t ticks_to_ns(uint64_t t) noexcept {
  static const uint64_t factor = detail::ns_per_tick_q32(detail::tsc_hz());
  return detail::scale_q32(t, factor);
}

inline const CpuFeatures& cpu_features() noexcept {
  static const CpuFeatures features = detail::decode_cpuid(detail::read_cpuid());
  return features;
}

}  // namespace gstack::arch
