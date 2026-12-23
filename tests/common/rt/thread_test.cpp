// What rt::Thread asked for is read back from /proc, not from the pthread library.

#include "common/rt/thread.h"

#include <gtest/gtest.h>
#include <pthread.h>
#include <sched.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "common/rt/guard.h"
#include "common/rt/permissions.h"
#include "tests/common/rt_guard/require.h"

namespace gstack::rt {
namespace {

struct Kernel {  // of the calling thread
  std::string name, cpus;
  int nice = 0, priority = 0, policy = 0;
};

Kernel from_proc() {
  Kernel k;
  const std::string dir = "/proc/self/task/" + std::to_string(gettid());
  std::getline(std::ifstream(dir + "/comm"), k.name);

  // proc(5): the fields after the name in parentheses start with number 3.
  std::ifstream stat(dir + "/stat");
  std::string text;
  std::getline(stat, text);
  std::istringstream fields(text.substr(text.rfind(')') + 2));
  std::string field;
  for (int number = 3; fields >> field; ++number) {
    if (number == 19) k.nice = std::stoi(field);
    if (number == 40) k.priority = std::stoi(field);
    if (number == 41) k.policy = std::stoi(field);
  }

  std::ifstream status(dir + "/status");
  const std::string key = "Cpus_allowed_list:\t";
  while (std::getline(status, text)) {
    if (text.starts_with(key)) k.cpus = text.substr(key.size());
  }
  return k;
}

size_t first_allowed_cpu() {
  cpu_set_t set;
  CPU_ZERO(&set);
  EXPECT_EQ(sched_getaffinity(0, sizeof(set), &set), 0);
  size_t cpu = 0;
  while (!CPU_ISSET(cpu, &set)) ++cpu;
  return cpu;
}

int own_nice() { return getpriority(PRIO_PROCESS, 0); }

// Keeps the nice value of the test program: under nice(1) the default 0 is out of reach.
ThreadSpec spec(std::string name) {
  ThreadSpec s;
  s.name = std::move(name);
  s.nice = own_nice();
  return s;
}

ThreadSpec fifo_spec(std::string name, int priority) {
  ThreadSpec s;
  s.name = std::move(name);
  s.policy = SchedPolicy::fifo;
  s.priority = priority;
  return s;
}

// Runs body in a thread made from s and returns the error, empty if it ran.
std::string run(const ThreadSpec& s, std::function<void()> body, Errc* code = nullptr) {
  Result<Thread> thread = Thread::start(
      s,
      [](void* ctx, const std::atomic<bool>&) noexcept {
        (*static_cast<std::function<void()>*>(ctx))();
      },
      &body);
  if (!thread) {
    if (code != nullptr) *code = thread.error().code;
    return thread.error().message;
  }
  thread.value().join();
  return {};
}

TEST(Thread, OtherPolicyWithoutMask) {
  const std::string inherited = from_proc().cpus;
  Kernel k;
  ASSERT_EQ(run(spec("log"), [&] { k = from_proc(); }), "");
  EXPECT_EQ(k.name, "log");
  EXPECT_EQ(k.policy, SCHED_OTHER);
  EXPECT_EQ(k.priority, 0);
  EXPECT_EQ(k.nice, own_nice());
  EXPECT_EQ(k.cpus, inherited);
}

TEST(Thread, MaskAndNice) {
  const size_t cpu = first_allowed_cpu();
  ThreadSpec s = spec("fifteen-chars-x");
  s.cpus.set(cpu);
  s.nice = std::min(own_nice() + 7, 19);
  Kernel k;
  ASSERT_EQ(run(s, [&] { k = from_proc(); }), "");
  EXPECT_EQ(k.name, "fifteen-chars-x");
  EXPECT_EQ(k.cpus, std::to_string(cpu));
  EXPECT_EQ(k.nice, s.nice);
  EXPECT_EQ(from_proc().nice, own_nice());  // only the new thread
}

// A new thread inherits the value of its creator. 0 has to be set as well; where the kernel refuses
// that, start() has to fail.
TEST(Thread, NiceOfTheCreatorIsNotInherited) {
  ThreadSpec creator = spec("creator");
  creator.nice = std::min(own_nice() + 7, 19);
  for (const int wanted : {0, creator.nice, 19}) {
    ThreadSpec s = spec("created");
    s.nice = wanted;
    int nice = -100;
    std::string error;
    Errc code{};
    bool permitted = false;
    ASSERT_EQ(run(creator,
                  [&] {
                    permitted = Permissions::current().min_nice <= wanted;
                    error = run(
                        s, [&] { nice = from_proc().nice; }, &code);
                  }),
              "");
    if (permitted) {
      EXPECT_EQ(error, "");
      EXPECT_EQ(nice, wanted);
    } else {
      EXPECT_EQ(code, Errc::permission_denied);
      EXPECT_EQ(nice, -100);
    }
  }
}

// Where the user may not use SCHED_FIFO (CI) the same request must fail, not fall back.
TEST(Thread, FifoPriorityAndMask) {
  const size_t cpu = first_allowed_cpu();
  ThreadSpec s = fifo_spec("radio-rx", 7);
  s.cpus.set(cpu);
  s.external = true;  // from_proc() allocates
  Kernel k;
  Errc code{};
  const std::string error = run(
      s, [&] { k = from_proc(); }, &code);
  if (Permissions::current().max_fifo_priority >= 7) {
    ASSERT_EQ(error, "");
    EXPECT_EQ(k.name, "radio-rx");
    EXPECT_EQ(k.policy, SCHED_FIFO);
    EXPECT_EQ(k.priority, 7);
    EXPECT_EQ(k.cpus, std::to_string(cpu));
  } else {
    EXPECT_EQ(code, Errc::permission_denied);
    EXPECT_EQ(k.name, "");
  }
}

class LoweredLimit {
 public:
  LoweredLimit(__rlimit_resource resource, rlim_t value) : resource_(resource) {
    EXPECT_EQ(getrlimit(resource, &before_), 0);
    const rlimit lowered{value, before_.rlim_max};
    EXPECT_EQ(setrlimit(resource, &lowered), 0);
  }
  ~LoweredLimit() { setrlimit(resource_, &before_); }

 private:
  __rlimit_resource resource_;
  rlimit before_{};
};

TEST(Thread, MissingPermissionIsAnError) {
  if (geteuid() == 0) return;  // root has no limits
  const LoweredLimit rtprio(RLIMIT_RTPRIO, 0), nice(RLIMIT_NICE, 0);
  EXPECT_EQ(Permissions::current().max_fifo_priority, 0);
  EXPECT_EQ(Permissions::current().min_nice, own_nice());

  bool ran = false;
  Errc code{};
  const ThreadSpec fifo = fifo_spec("ran-slot", 80);
  EXPECT_NE(run(
                fifo, [&] { ran = true; }, &code)
                .find("RLIMIT_RTPRIO"),
            std::string::npos);
  EXPECT_EQ(code, Errc::permission_denied);

  ThreadSpec other = spec("ran-cp");
  other.nice = -10;
  EXPECT_NE(run(
                other, [&] { ran = true; }, &code)
                .find("RLIMIT_NICE"),
            std::string::npos);
  EXPECT_EQ(code, Errc::permission_denied);
  EXPECT_FALSE(ran);
}

TEST(Thread, MissingCpuIsAnError) {
  // 63 exists on neither target; next to a CPU that does exist the kernel would drop it silently.
  for (const bool with_existing : {false, true}) {
    ThreadSpec s = spec("l1-rx");
    s.cpus.set(63);
    if (with_existing) s.cpus.set(first_allowed_cpu());
    bool ran = false;
    Errc code{};
    EXPECT_NE(run(
                  s, [&] { ran = true; }, &code)
                  .find("missing or offline"),
              std::string::npos);
    EXPECT_EQ(code, Errc::invalid_argument);
    EXPECT_FALSE(ran);
  }
}

TEST(Thread, InvalidSpecs) {
  const auto rejected = [](const std::function<void(ThreadSpec&)>& change) {
    ThreadSpec s = spec("x");
    change(s);
    Errc code{};
    const bool failed = !run(
                             s, [] {}, &code)
                             .empty();
    return failed && code == Errc::invalid_argument;
  };
  const auto fifo = [](ThreadSpec& s, int priority) { s = fifo_spec("x", priority); };
  EXPECT_FALSE(rejected([](ThreadSpec&) {}));
  EXPECT_TRUE(rejected([](ThreadSpec& s) { s.name.clear(); }));
  EXPECT_TRUE(rejected([](ThreadSpec& s) { s.name = "sixteen-chars-xx"; }));
  EXPECT_TRUE(rejected([](ThreadSpec& s) { s.priority = 1; }));
  EXPECT_TRUE(rejected([&](ThreadSpec& s) { fifo(s, 0); }));
  EXPECT_TRUE(rejected([&](ThreadSpec& s) { fifo(s, 100); }));
  EXPECT_TRUE(rejected([&](ThreadSpec& s) {
    fifo(s, 1);
    s.nice = 1;
  }));
  EXPECT_TRUE(rejected([](ThreadSpec& s) { s.nice = 20; }));
  EXPECT_TRUE(rejected([](ThreadSpec& s) { s.nice = -21; }));
  EXPECT_TRUE(rejected([](ThreadSpec& s) { s.stack_kib = 1; }));
}

// Resident pages of the calling thread's stack, and all of them.
std::pair<size_t, size_t> stack_pages() {
  pthread_attr_t attr;
  void* lowest = nullptr;
  size_t size = 0;
  EXPECT_EQ(pthread_getattr_np(pthread_self(), &attr), 0);
  pthread_attr_getstack(&attr, &lowest, &size);
  pthread_attr_destroy(&attr);
  const auto page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
  EXPECT_EQ(reinterpret_cast<uintptr_t>(lowest) % page, 0U);
  std::vector<unsigned char> resident(size / page);
  EXPECT_EQ(mincore(lowest, resident.size() * page, resident.data()), 0);
  size_t count = 0;
  for (const unsigned char flags : resident) count += flags & 1U;
  return {count, resident.size()};
}

TEST(Thread, StackIsResident) {
  for (const uint32_t kib : {256U, 1024U, 3000U}) {
    ThreadSpec s = spec("stack");
    s.stack_kib = kib;
    std::pair<size_t, size_t> pages;
    ASSERT_EQ(run(s, [&] { pages = stack_pages(); }), "");
    EXPECT_EQ(pages.first, pages.second);
    // The thread descriptor and the guard page take a little of it.
    EXPECT_GE(pages.second * static_cast<size_t>(sysconf(_SC_PAGESIZE)), (kib - 64) * size_t{1024});
  }
}

void wait_for_stop(void* ctx, const std::atomic<bool>& stop) noexcept {
  auto& running = *static_cast<std::atomic<int>*>(ctx);
  running.fetch_add(1);
  while (!stop.load(std::memory_order_acquire)) sched_yield();
  running.fetch_sub(1);
}

Thread start(const char* name, Thread::Entry entry, void* ctx) {
  Result<Thread> thread = Thread::start(spec(name), entry, ctx);
  EXPECT_TRUE(thread) << (thread ? "" : thread.error().message);
  return std::move(thread).value();
}

TEST(Thread, StopsAndJoins) {
  std::atomic<int> running{0};
  {
    Thread a = start("a", wait_for_stop, &running);
    Thread b = start("b", wait_for_stop, &running);
    while (running.load() != 2) sched_yield();
    b.request_stop();
    b.join();
    EXPECT_EQ(running.load(), 1);
    b.join();  // nothing left to do
    b.request_stop();
  }  // the destructor of a stops it
  EXPECT_EQ(running.load(), 0);
}

TEST(Thread, Moves) {
  std::atomic<int> first{0}, second{0};
  Thread a = start("a", wait_for_stop, &first);
  Thread b = std::move(a);
  a.join();  // NOLINT(bugprone-use-after-move): moved from is empty
  Thread c = start("c", wait_for_stop, &second);
  while (first.load() != 1 || second.load() != 1) sched_yield();
  c = std::move(b);  // ends the thread c held before
  EXPECT_EQ(second.load(), 0);
  EXPECT_EQ(first.load(), 1);
  Thread& self = c;
  c = std::move(self);
  EXPECT_EQ(first.load(), 1);
}

TEST(Thread, IndicesAreUniqueAndReused) {
  EXPECT_EQ(thread_index(), 0);
  struct Context {
    std::atomic<int> running{0};
    std::array<std::atomic<int>, kMaxThreads> users{};
  } context;
  const Thread::Entry entry = [](void* ctx, const std::atomic<bool>& stop) noexcept {
    auto& c = *static_cast<Context*>(ctx);
    c.users[thread_index()].fetch_add(1);
    wait_for_stop(&c.running, stop);
  };
  for (int round = 1; round <= 3; ++round) {
    std::vector<Thread> threads;
    for (size_t i = 1; i < kMaxThreads; ++i) threads.push_back(start("t", entry, &context));
    while (context.running.load() != static_cast<int>(kMaxThreads) - 1) sched_yield();
    EXPECT_EQ(context.users[0].load(), 0);
    for (size_t i = 1; i < kMaxThreads; ++i) EXPECT_EQ(context.users[i].load(), round) << i;

    const Result<Thread> extra = Thread::start(spec("extra"), entry, &context);
    ASSERT_FALSE(extra);
    EXPECT_EQ(extra.error().code, Errc::no_resource);
  }
}

std::atomic<int> hook_calls{0};
thread_local std::string hook_saw;
void hook(std::string_view name) {
  hook_calls.fetch_add(1);
  hook_saw = std::string(name) + "/" + from_proc().name + "/" + std::to_string(thread_index());
}

TEST(Thread, StartHookRunsFirstInTheNewThread) {
  add_start_hook(hook);
  add_start_hook(hook);
  const int before = hook_calls.load();
  std::string saw, expected;
  ASSERT_EQ(run(spec("trace"),
                [&] {
                  saw = hook_saw;
                  expected = "trace/trace/" + std::to_string(thread_index());
                }),
            "");
  EXPECT_EQ(saw, expected);
  EXPECT_EQ(hook_calls.load(), before + 1);
  EXPECT_EQ(hook_saw, "");  // not in the creator
}

TEST(ThreadDeathTest, TooManyStartHooks) {
  EXPECT_DEATH(
      {
        add_start_hook([](std::string_view) {});
        add_start_hook([](std::string_view) {});
        add_start_hook([](std::string_view) {});
        add_start_hook([](std::string_view) {});
        add_start_hook([](std::string_view) {});
      },
      "too many start hooks");
}

// SCHED_FIFO threads are on the real-time path; the ones of an external library are not.
TEST(ThreadDeathTest, FifoThreadIsGuarded) {
  if (!rt_guard_expected() || Permissions::current().max_fifo_priority < 1) return;
  ASSERT_TRUE(gstack_rt_guard_check != nullptr) << "rt_guard is not linked";
  const auto allocate = [](bool external, SchedPolicy policy) {
    ThreadSpec s = policy == SchedPolicy::fifo ? fifo_spec("l1-dl", 1) : spec("l1-dl");
    s.external = external;
    EXPECT_EQ(run(s,
                  [] {
                    void* volatile block = std::malloc(16);
                    std::free(block);
                  }),
              "");
  };
  allocate(true, SchedPolicy::fifo);
  allocate(false, SchedPolicy::other);
  EXPECT_EXIT(allocate(false, SchedPolicy::fifo), testing::KilledBySignal(SIGABRT),
              "rt_guard: malloc.*thread 'l1-dl'");
}

}  // namespace
}  // namespace gstack::rt
