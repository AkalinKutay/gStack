#include "common/types.h"

#include <gtest/gtest.h>
#include <sys/resource.h>
#include <sys/wait.h>

#include <csignal>
#include <cstdio>
#include <cstring>
#include <ranges>
#include <span>
#include <utility>

namespace gstack {
namespace {

static_assert(std::is_trivially_copyable_v<cs16> && sizeof(cs16) == 4 && alignof(cs16) == 2);
static_assert(offsetof(cs16, q) == 2);
static_assert(sizeof(cf32) == 8);

struct WithDefault {
  int a = 7;
  bool operator==(const WithDefault&) const = default;
};
using Vec = StaticVector<WithDefault, 4>;
static_assert(std::is_trivially_copyable_v<Vec>);
static_assert(std::ranges::contiguous_range<Vec> && std::ranges::sized_range<Vec>);
static_assert(std::is_convertible_v<Vec&, std::span<WithDefault>>);
static_assert(std::is_convertible_v<const Vec&, std::span<const WithDefault>>);
static_assert(!std::is_convertible_v<const Vec&, std::span<WithDefault>>);
static_assert(alignof(StaticVector<double, 3>) == alignof(double));

TEST(Types, ComplexProducts) {
  // (1 + 2i)(3 + 4i) = -5 + 10i; (1 + 2i)(3 - 4i) = 11 + 2i.
  static_assert(cmul({1, 2}, {3, 4}) == cf32{-5, 10});
  static_assert(cmul_conj({1, 2}, {3, 4}) == cf32{11, 2});
  EXPECT_EQ(cmul({0, 1}, {0, 1}), (cf32{-1, 0}));
}

TEST(Types, AlignedVector) {
  for (size_t n : {1U, 3U, 100U}) {
    AlignedVector<cs16> v(n);
    EXPECT_EQ(reinterpret_cast<uintptr_t>(v.data()) % kCacheLine, 0U);
    AlignedVector<cs16> copy = v;
    EXPECT_EQ(copy, v);
  }
  AlignedAllocator<uint64_t> alloc;
  EXPECT_THROW(static_cast<void>(alloc.allocate(SIZE_MAX / 8 + 1)), std::bad_array_new_length);
}

TEST(StaticVector, PushPopErase) {
  Vec v;
  EXPECT_TRUE(v.empty());
  for (int i = 0; i < 4; ++i) {
    EXPECT_TRUE(v.try_push_back({i}));
  }
  EXPECT_TRUE(v.full());
  EXPECT_FALSE(v.try_push_back({9}));
  EXPECT_EQ(v.size(), 4U);
  v.erase_unordered(1);  // 0 3 2
  ASSERT_EQ(v.size(), 3U);
  EXPECT_EQ(v[1].a, 3);
  v.erase_unordered(2);  // the last element itself
  v.pop_back();
  ASSERT_EQ(v.size(), 1U);
  EXPECT_EQ(v[0].a, 0);
}

TEST(StaticVector, ResizeConstructsNewElements) {
  Vec v;
  v.push_back({1});
  v.push_back({2});
  v.clear();
  v.resize(3);
  for (const WithDefault& x : v) {
    EXPECT_EQ(x.a, 7);
  }
  v.resize(1);
  EXPECT_EQ(v.size(), 1U);
}

TEST(StaticVector, SurvivesByteCopy) {
  Vec v;
  v.push_back({5});
  Vec copy;
  std::memcpy(&copy, &v, sizeof v);
  ASSERT_EQ(copy.size(), 1U);
  EXPECT_EQ(copy[0], v[0]);
}

TEST(StaticVectorDeathTest, ChecksBoundsInEveryBuild) {
  Vec v;
  v.push_back({1});
  EXPECT_DEATH(static_cast<void>(v[1]), "types.h:[0-9]+: fatal: i < size_");
  EXPECT_DEATH(static_cast<void>(std::as_const(v)[1]), "types.h:[0-9]+: fatal: i < size_");
  EXPECT_DEATH(v.resize(5), "fatal: n <= N");
  EXPECT_DEATH(v.erase_unordered(1), "fatal: i < size_");
  v.resize(4);
  EXPECT_DEATH(v.push_back({2}), "fatal: try_push_back");
  v.clear();
  EXPECT_DEATH(v.pop_back(), "fatal: !empty");
}

TEST(AssertDeathTest, HandlerRunsOnceThenAborts) {
  const auto fail_in_handler = [] {
    set_fatal_handler([](const char*, int, const char* what) noexcept {
      std::fprintf(stderr, "handler(%s) ", what);
      GSTACK_ASSERT(1 > 2);
    });
    GSTACK_ASSERT(2 < 1);
  };
  EXPECT_EXIT(fail_in_handler(), testing::KilledBySignal(SIGABRT),
              "handler\\(2 < 1\\) .*fatal: 1 > 2");
}

// Every test program starts with a core limit of 1 byte (cmake/test_core_limit.cpp).
TEST(AssertDeathTest, StartsNoCrashReporter) {
  const auto fail = [] {
    rlimit limit{};
    getrlimit(RLIMIT_CORE, &limit);
    std::fprintf(stderr, "core limit %lu, ", limit.rlim_cur);
    GSTACK_ASSERT(2 < 1);
  };
  const auto aborted_without_dump = [](int status) {
    return WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT && !WCOREDUMP(status);
  };
  EXPECT_EXIT(fail(), aborted_without_dump, "core limit 1, .*fatal: 2 < 1");
}

}  // namespace
}  // namespace gstack
