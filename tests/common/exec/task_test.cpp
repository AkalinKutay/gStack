#include "common/exec/task.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <type_traits>

#include "common/buffer/spsc_ring.h"

namespace gstack {
namespace {

template <size_t N>
struct Sized {
  std::array<std::byte, N> data{};
  void operator()(uint32_t) noexcept {}
};
struct alignas(32) Overaligned {
  void operator()(uint32_t) noexcept {}
};
struct Throwing {
  void operator()(uint32_t) {}
};
struct NotTriviallyCopyable {
  std::string text;
  void operator()(uint32_t) noexcept {}
};
struct NoArgument {
  void operator()() noexcept {}
};

static_assert(sizeof(Task) == 64 && alignof(Task) == 16);
static_assert(std::is_trivially_copyable_v<Task>);
static_assert(std::is_nothrow_default_constructible_v<Task>);
static_assert(std::is_nothrow_constructible_v<Task, Sized<48>>);
static_assert(std::is_convertible_v<Sized<1>, Task>, "a callable converts implicitly");
static_assert(!std::is_constructible_v<Task, Sized<49>>, "too large");
static_assert(!std::is_constructible_v<Task, Overaligned>, "too strictly aligned");
static_assert(!std::is_constructible_v<Task, Throwing>, "may throw");
static_assert(!std::is_constructible_v<Task, NotTriviallyCopyable>, "needs a destructor");
static_assert(!std::is_constructible_v<Task, NoArgument>, "does not take the worker number");
static_assert(!std::is_convertible_v<Task, bool>, "only an explicit test");

TEST(InplaceTask, PassesTheWorkerNumber) {
  uint32_t got = 0;
  Task task = [&got](uint32_t worker) noexcept { got = worker; };
  ASSERT_TRUE(static_cast<bool>(task));
  task(7);
  EXPECT_EQ(got, 7U);
}

TEST(InplaceTask, KeepsAllItsBytesAndItsState) {
  struct Counting {
    std::array<uint64_t, 5> values;
    uint64_t* out;
    void operator()(uint32_t worker) noexcept {
      for (uint64_t& value : values) {
        *out += value;
        value += worker;
      }
    }
  };
  static_assert(sizeof(Counting) == 48);
  uint64_t sum = 0;
  Task task = Counting{{1, 20, 300, 4000, 50000}, &sum};
  task(1);
  EXPECT_EQ(sum, 54321U);
  task(0);  // the callable lives in the task and may change
  EXPECT_EQ(sum, 54321U + 54326U);
}

TEST(InplaceTask, TakesAFunction) {
  static uint32_t got = 0;
  struct Local {
    static void set(uint32_t worker) noexcept { got = worker; }
  };
  Task task = &Local::set;
  task(9);
  EXPECT_EQ(got, 9U);
}

TEST(InplaceTask, CopiesAreIndependent) {
  int runs = 0;
  struct Once {
    int* runs;
    bool done = false;
    void operator()(uint32_t) noexcept {
      *runs += done ? 0 : 1;
      done = true;
    }
  };
  Task first = Once{&runs};
  Task second = first;
  first(0);
  first(0);
  second(0);
  EXPECT_EQ(runs, 2);
}

TEST(InplaceTask, SurvivesACopyOfItsBytes) {
  uint32_t got = 0;
  SpscRing<Task, 2> ring;
  ASSERT_TRUE(ring.try_push([&got](uint32_t worker) noexcept { got = worker + 1; }));
  Task out;
  ASSERT_TRUE(ring.try_pop(out));
  out(41);
  EXPECT_EQ(got, 42U);
}

TEST(InplaceTaskDeathTest, EmptyTaskMustNotBeCalled) {
  Task empty;
  EXPECT_FALSE(static_cast<bool>(empty));
  EXPECT_DEATH(empty(0), "empty task");
}

}  // namespace
}  // namespace gstack
