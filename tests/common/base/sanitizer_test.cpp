// Proves that the preset's sanitizers are compiled in, linked and fatal.

#include <gtest/gtest.h>

#include <climits>
#include <cstdint>
#include <cstdlib>
#include <thread>
#include <type_traits>

#include "common/types.h"

namespace gstack {
namespace {

#if GSTACK_TEST_ADDRESS
TEST(SanitizerDeathTest, HeapOverflow) {
  const auto overflow = [] {
    const AlignedVector<int> v(4);
    volatile size_t at = 4;
    volatile int read = v.data()[at];
    static_cast<void>(read);
  };
  EXPECT_DEATH(overflow(), "AddressSanitizer: heap-buffer-overflow");
}

// Fails if ASAN_OPTIONS turns on the fake stack of g++ 11, which knows no 64-byte alignment.
TEST(Sanitizer, KeepsOverAlignedLocals) {
  const auto misalignment = [](const volatile void* p) {
    const volatile auto address = reinterpret_cast<uintptr_t>(p);  // volatile: not folded to 0
    return address % kCacheLine;
  };
  const auto check = [&]<size_t N>(std::integral_constant<size_t, N>) {
    alignas(kCacheLine) volatile char local[N] = {};
    EXPECT_EQ(misalignment(local), 0U) << N;
  };
  check(std::integral_constant<size_t, 64>{});
  check(std::integral_constant<size_t, 192>{});
  check(std::integral_constant<size_t, 1024>{});
  check(std::integral_constant<size_t, 4096>{});
}

#if defined(__clang__)
// Needs detect_stack_use_after_return=1, which ctest sets.
TEST(SanitizerDeathTest, StackUseAfterReturn) {
  const auto use = [] {
    static volatile int* volatile escaped = nullptr;
    const auto leave = []() __attribute__((noinline)) {
      volatile int local = 1;
      escaped = &local;
    };
    leave();
    *escaped = 2;
  };
  EXPECT_DEATH(use(), "AddressSanitizer: stack-use-after-return");
}
#endif
#endif

#if GSTACK_TEST_UNDEFINED
TEST(SanitizerDeathTest, SignedOverflow) {
  const auto overflow = [] {
    volatile int v = INT_MAX;
    v = v + 1;
  };
  EXPECT_DEATH(overflow(), "runtime error: signed integer overflow");
}
#endif

#if GSTACK_TEST_THREAD
TEST(SanitizerDeathTest, DataRace) {
  testing::FLAGS_gtest_death_test_style = "threadsafe";
  const auto race = [] {
    volatile int shared = 0;
    const auto write = [&shared] {
      for (int i = 0; i < 100'000; ++i) {
        shared = i;
      }
    };
    std::thread a(write);
    std::thread b(write);
    a.join();
    b.join();
    std::_Exit(0);
  };
  EXPECT_DEATH(race(), "ThreadSanitizer: data race");
}
#endif

}  // namespace
}  // namespace gstack
