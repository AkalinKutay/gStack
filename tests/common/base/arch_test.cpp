#include "common/arch/arch.h"

#include <gtest/gtest.h>

#include <cstdlib>
#include <ctime>
#include <string>

#include "common/simd/cpu.h"

namespace gstack {
namespace {

int64_t monotonic_ns() {
  timespec now{};
  clock_gettime(CLOCK_MONOTONIC, &now);
  return int64_t{now.tv_sec} * 1'000'000'000 + now.tv_nsec;
}

// Clock and counter read within 20 us of each other.
void read_pair(int64_t& ns, uint64_t& ticks) {
  int64_t before = 0;
  do {
    before = monotonic_ns();
    ticks = arch::ticks();
    ns = monotonic_ns();
  } while (ns - before > 20'000);
}

TEST(Arch, TicksFollowMonotonicClock) {
  int64_t ns0 = 0;
  int64_t ns1 = 0;
  uint64_t t0 = 0;
  uint64_t t1 = 0;
  static_cast<void>(arch::ticks_to_ns(0));  // the first call may calibrate
  read_pair(ns0, t0);
  while (monotonic_ns() - ns0 < 200'000'000) {
    arch::cpu_relax();
  }
  read_pair(ns1, t1);
  const auto elapsed = static_cast<double>(ns1 - ns0);
  EXPECT_NEAR(static_cast<double>(arch::ticks_to_ns(t1 - t0)), elapsed, elapsed * 1e-3);
}

TEST(Arch, TickScaleDoesNotOverflow) {
  // 1 GHz: one tick is one nanosecond, also after 100 years.
  constexpr uint64_t kOneGhz = arch::detail::ns_per_tick_q32(1'000'000'000);
  constexpr uint64_t kCentury = 3'155'760'000ULL * 1'000'000'000;
  static_assert(arch::detail::scale_q32(kCentury, kOneGhz) == int64_t{kCentury});
}

TEST(Simd, EnvironmentLimitsKernels) {
  const arch::CpuFeatures& hardware = arch::cpu_features();
  ASSERT_TRUE(hardware.baseline);
  EXPECT_NE(hardware.avx2, hardware.neon);  // exactly one base kernel per architecture

  const char* env = std::getenv("GSTACK_SIMD");  // NOLINT(concurrency-mt-unsafe)
  const std::string mode = env != nullptr ? env : "auto";
  arch::CpuFeatures expected;
  expected.baseline = true;
  if (mode == "auto") {
    expected = hardware;
  } else if (mode == "native") {
    expected.avx2 = hardware.avx2;
    expected.neon = hardware.neon;
  }
  EXPECT_EQ(simd::cpu(), expected);
}

TEST(SimdDeathTest, RejectsUnknownMode) {
  testing::FLAGS_gtest_death_test_style = "threadsafe";  // a new process: cpu() is not cached there
  const auto call = [] {
    setenv("GSTACK_SIMD", "avx512", 1);  // NOLINT(concurrency-mt-unsafe)
    static_cast<void>(simd::cpu());
  };
  EXPECT_DEATH(call(), "GSTACK_SIMD is scalar, native or auto");
}

}  // namespace
}  // namespace gstack
