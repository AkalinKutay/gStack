// The guard itself: every function it covers is caught in an RtScope and works outside of it.

#include <gtest/gtest.h>
#include <malloc.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <cerrno>
#include <condition_variable>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <functional>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <thread>
#include <vector>

#include "common/rt/guard.h"
#include "tests/common/rt_guard/require.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::rt {
namespace {

// Long past, so that an unreported call returns instead of blocking the test.
constexpr timespec kPast{1, 0};

void* volatile g_sink = nullptr;  // keeps the compiler from removing an allocation

void* volatile_ptr(void* p) {
  g_sink = p;
  return g_sink;
}

struct Case {
  std::string name;
  std::function<void()> call;  // leaves nothing locked or allocated
};

std::vector<Case> guarded_calls() {
  static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
  static pthread_rwlock_t rwlock = PTHREAD_RWLOCK_INITIALIZER;
  static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
  static pthread_spinlock_t spin = [] {
    pthread_spinlock_t s = 0;
    pthread_spin_init(&s, PTHREAD_PROCESS_PRIVATE);
    return s;
  }();
  static pthread_barrier_t barrier = [] {
    pthread_barrier_t b;
    pthread_barrier_init(&b, nullptr, 1);
    return b;
  }();
  static sem_t semaphore = [] {
    sem_t s;
    sem_init(&s, 0, 0);
    return s;
  }();
  static void* block = nullptr;
  static pthread_t thread{};

  // A setup step that itself is guarded runs in an exemption, so that only the named call is hit.
  const auto exempt = [](auto step) {
    const RtExemption exemption;
    step();
  };
  const auto start_thread = [exempt] {
    exempt([] {
      pthread_create(
          &thread, nullptr, [](void*) -> void* { return nullptr; }, nullptr);
    });
  };
  const auto lock = [exempt] { exempt([] { pthread_mutex_lock(&mutex); }); };
  const auto drop = [exempt](void* p) { exempt([p] { std::free(p); }); };
  const auto unlock = [] { pthread_mutex_unlock(&mutex); };
  const auto unlock_rw = [] { pthread_rwlock_unlock(&rwlock); };
  const auto allocate = [drop](auto call) { return [=] { drop(volatile_ptr(call())); }; };

  return {
      {"malloc", allocate([] { return std::malloc(16); })},
      {"calloc", allocate([] { return std::calloc(2, 8); })},
      {"realloc",
       [exempt, drop] {
         exempt([] { block = volatile_ptr(std::malloc(16)); });
         drop(volatile_ptr(std::realloc(block, 4096)));
       }},
      {"free",
       [exempt] {
         exempt([] { block = volatile_ptr(std::malloc(16)); });
         std::free(block);
       }},
      {"reallocarray", allocate([] { return reallocarray(nullptr, 2, 8); })},
      {"posix_memalign",
       [drop] {
         void* p = nullptr;
         EXPECT_EQ(posix_memalign(&p, 64, 64), 0);
         EXPECT_EQ(reinterpret_cast<uintptr_t>(p) % 64, 0U);
         drop(p);
       }},
      {"aligned_alloc", allocate([] { return std::aligned_alloc(64, 64); })},
      {"memalign", allocate([] { return memalign(64, 64); })},
      {"valloc", allocate([] { return valloc(64); })},    // NOLINT(concurrency-mt-unsafe)
      {"pvalloc", allocate([] { return pvalloc(64); })},  // NOLINT(concurrency-mt-unsafe)
      {"malloc",
       [exempt] {  // operator new
         int* p = new int(1);
         g_sink = p;
         exempt([p] { delete p; });
       }},
      {"pthread_create",
       [exempt] {
         pthread_create(
             &thread, nullptr, [](void*) -> void* { return nullptr; }, nullptr);
         exempt([] { pthread_join(thread, nullptr); });
       }},
      {"pthread_join",
       [start_thread] {
         start_thread();
         EXPECT_EQ(pthread_join(thread, nullptr), 0);
       }},
      {"pthread_timedjoin_np",
       [start_thread] {
         start_thread();
         timespec deadline{};
         clock_gettime(CLOCK_REALTIME, &deadline);
         deadline.tv_sec += 60;
         EXPECT_EQ(pthread_timedjoin_np(thread, nullptr, &deadline), 0);
       }},
      {"pthread_clockjoin_np",
       [start_thread] {
         start_thread();
         timespec deadline{};
         clock_gettime(CLOCK_MONOTONIC, &deadline);
         deadline.tv_sec += 60;
         EXPECT_EQ(pthread_clockjoin_np(thread, nullptr, CLOCK_MONOTONIC, &deadline), 0);
       }},
      {"pthread_mutex_lock",
       [unlock] {
         EXPECT_EQ(pthread_mutex_lock(&mutex), 0);
         unlock();
       }},
      {"pthread_mutex_timedlock",
       [unlock] {
         EXPECT_EQ(pthread_mutex_timedlock(&mutex, &kPast), 0);
         unlock();
       }},
      {"pthread_mutex_clocklock",
       [unlock] {
         EXPECT_EQ(pthread_mutex_clocklock(&mutex, CLOCK_MONOTONIC, &kPast), 0);
         unlock();
       }},
      {"pthread_spin_lock",
       [] {
         EXPECT_EQ(pthread_spin_lock(&spin), 0);
         pthread_spin_unlock(&spin);
       }},
      {"pthread_rwlock_rdlock",
       [unlock_rw] {
         EXPECT_EQ(pthread_rwlock_rdlock(&rwlock), 0);
         unlock_rw();
       }},
      {"pthread_rwlock_wrlock",
       [unlock_rw] {
         EXPECT_EQ(pthread_rwlock_wrlock(&rwlock), 0);
         unlock_rw();
       }},
      {"pthread_rwlock_timedrdlock",
       [unlock_rw] {
         EXPECT_EQ(pthread_rwlock_timedrdlock(&rwlock, &kPast), 0);
         unlock_rw();
       }},
      {"pthread_rwlock_timedwrlock",
       [unlock_rw] {
         EXPECT_EQ(pthread_rwlock_timedwrlock(&rwlock, &kPast), 0);
         unlock_rw();
       }},
      {"pthread_rwlock_clockrdlock",
       [unlock_rw] {
         EXPECT_EQ(pthread_rwlock_clockrdlock(&rwlock, CLOCK_MONOTONIC, &kPast), 0);
         unlock_rw();
       }},
      {"pthread_rwlock_clockwrlock",
       [unlock_rw] {
         EXPECT_EQ(pthread_rwlock_clockwrlock(&rwlock, CLOCK_MONOTONIC, &kPast), 0);
         unlock_rw();
       }},
      {"pthread_cond_timedwait",
       [lock, unlock] {
         lock();
         EXPECT_EQ(pthread_cond_timedwait(&cond, &mutex, &kPast), ETIMEDOUT);
         unlock();
       }},
      {"pthread_cond_clockwait",
       [lock, unlock] {
         lock();
         EXPECT_EQ(pthread_cond_clockwait(&cond, &mutex, CLOCK_MONOTONIC, &kPast), ETIMEDOUT);
         unlock();
       }},
      {"pthread_barrier_wait",
       [] { EXPECT_EQ(pthread_barrier_wait(&barrier), PTHREAD_BARRIER_SERIAL_THREAD); }},
      {"sem_wait",
       [] {
         sem_post(&semaphore);
         EXPECT_EQ(sem_wait(&semaphore), 0);
       }},
      {"sem_timedwait",
       [] {
         sem_post(&semaphore);
         EXPECT_EQ(sem_timedwait(&semaphore, &kPast), 0);
       }},
      {"sem_clockwait",
       [] {
         sem_post(&semaphore);
         EXPECT_EQ(sem_clockwait(&semaphore, CLOCK_MONOTONIC, &kPast), 0);
       }},
  };
}

class RtGuard : public testing::Test {
 protected:
  void SetUp() override {
    // ASSERT_NE would bind a reference, from which the compiler concludes that it is not null.
    ASSERT_TRUE(gstack_rt_guard_check != nullptr) << "rt_guard is not linked";
  }
};
using RtGuardDeathTest = RtGuard;

TEST_F(RtGuard, ForwardsOutsideTheRealTimePath) {
  for (const Case& c : guarded_calls()) {
    SCOPED_TRACE(c.name);
    c.call();
  }
}

TEST_F(RtGuard, ForwardsInAnExemption) {
  const std::vector<Case> cases = guarded_calls();
  const RtScope scope;
  const RtExemption exemption;
  for (const Case& c : cases) {
    c.call();
  }
}

TEST_F(RtGuardDeathTest, ReportsEveryGuardedCall) {
  for (const Case& c : guarded_calls()) {
    SCOPED_TRACE(c.name);
    EXPECT_EXIT(
        {
          const RtScope scope;
          c.call();
        },
        testing::KilledBySignal(SIGABRT), "rt_guard: " + c.name + "\\(\\) on the real-time path");
  }
}

// It cannot be forwarded with a deadline; the alarm ends an unreported call.
TEST_F(RtGuardDeathTest, ReportsCondWait) {
  EXPECT_EXIT(
      {
        std::mutex mutex;
        std::condition_variable cond;
        std::unique_lock lock(mutex);
        alarm(10);
        const RtScope scope;
        cond.wait(lock);  // NOLINT(bugprone-spuriously-wake-up-functions): never returns
      },
      testing::KilledBySignal(SIGABRT), "rt_guard: pthread_cond_wait\\(\\)");
}

TEST_F(RtGuard, CondWaitStillWakes) {
  std::mutex mutex;
  std::condition_variable cond;
  bool ready = false;
  std::thread waker([&] {
    const std::lock_guard lock(mutex);
    ready = true;
    cond.notify_one();
  });
  {
    std::unique_lock lock(mutex);
    cond.wait(lock, [&] { return ready; });
  }
  waker.join();
}

TEST_F(RtGuardDeathTest, ReportsStandardLibraryTypes) {
  const auto reported = testing::KilledBySignal(SIGABRT);
  EXPECT_EXIT(
      {
        std::vector<int> v(4);
        const RtScope scope;
        v.resize(1000);
        g_sink = v.data();
      },
      reported, "rt_guard: malloc");
  EXPECT_EXIT(
      {
        const RtScope scope;
        const std::string s(100, 'x');
        g_sink = const_cast<char*>(s.data());  // NOLINT(cppcoreguidelines-pro-type-const-cast)
      },
      reported, "rt_guard: malloc");
  EXPECT_EXIT(
      {
        std::mutex mutex;
        const RtScope scope;
        const std::lock_guard lock(mutex);
      },
      reported, "rt_guard: pthread_mutex_lock");
  EXPECT_EXIT(
      {
        std::shared_mutex mutex;
        const RtScope scope;
        const std::shared_lock lock(mutex);
      },
      reported, "rt_guard: pthread_rwlock_rdlock");
}

TEST_F(RtGuardDeathTest, NamesTheThread) {
  EXPECT_EXIT(
      {
        std::thread([] {
          pthread_setname_np(pthread_self(), "ran-slot");
          const RtScope scope;
          g_sink = std::malloc(1);
        }).join();
      },
      testing::KilledBySignal(SIGABRT), "thread 'ran-slot'");
}

TEST_F(RtGuardDeathTest, ScopesNest) {
  EXPECT_EXIT(
      {
        const RtScope outer;
        {
          const RtExemption exemption;
          { const RtScope inner; }
          std::free(volatile_ptr(std::malloc(1)));  // the exemption is in force again
        }
        g_sink = std::malloc(1);
      },
      testing::KilledBySignal(SIGABRT), "rt_guard: malloc");
}

TEST_F(RtGuard, ChecksOnlyTheThreadInTheScope) {
  sem_t go;
  sem_init(&go, 0, 0);
  std::atomic<bool> done{false};
  std::thread other([&] {
    sem_wait(&go);
    std::free(volatile_ptr(std::malloc(16)));
    done.store(true);
  });
  {
    const RtScope scope;
    sem_post(&go);
    while (!done.load()) {
      sched_yield();
    }
  }
  std::free(volatile_ptr(std::malloc(16)));  // the scope has ended
  other.join();
  sem_destroy(&go);
}

std::string output_of(const std::string& command) {
  std::string output;
  FILE* const pipe = popen((command + " 2>&1").c_str(), "r");
  std::array<char, 256> line{};
  while (pipe != nullptr && std::fgets(line.data(), line.size(), pipe) != nullptr) {
    output += line.data();
  }
  const int status = pipe != nullptr ? pclose(pipe) : -1;
  if (WIFEXITED(status) && WEXITSTATUS(status) != 0) {
    output += "exit status " + std::to_string(WEXITSTATUS(status)) + "\n";
  }
  return output;
}

// Evidence that rests on a guard that is missing or has nothing to check must not pass.
TEST_F(RtGuard, RequirementFailsWithoutEvidence) {
  const std::string unused = output_of(GSTACK_RT_GUARD_UNUSED);
  EXPECT_NE(unused.find("no RtScope was entered"), std::string::npos) << unused;
  EXPECT_NE(unused.find("exit status 1"), std::string::npos) << unused;
  const std::string absent = output_of(GSTACK_RT_GUARD_ABSENT);
  EXPECT_NE(absent.find("rt_guard is not linked"), std::string::npos) << absent;
  EXPECT_NE(absent.find("exit status 1"), std::string::npos) << absent;
}

TEST_F(RtGuard, WorksThroughPreload) {
  EXPECT_EQ(output_of(GSTACK_RT_GUARD_VIOLATOR), "not caught\n");
  const std::string output =
      output_of("LD_PRELOAD=" GSTACK_RT_GUARD_LIBRARY " " GSTACK_RT_GUARD_VIOLATOR);
  EXPECT_NE(output.find("rt_guard: malloc() on the real-time path"), std::string::npos) << output;
  EXPECT_EQ(output.find("not caught"), std::string::npos) << output;
}

TEST_F(RtGuard, AllowsWhatDoesNotBlock) {
  pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
  pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
  bool locked = false;
  {
    const RtScope scope;
    locked = pthread_mutex_trylock(&mutex) == 0;
    pthread_mutex_unlock(&mutex);
    pthread_cond_signal(&cond);
    std::free(nullptr);
    sched_yield();
  }
  EXPECT_TRUE(locked);
}

}  // namespace
}  // namespace gstack::rt
