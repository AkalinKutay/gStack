// WorkerPool with its threads. The decisions are tested in assignment_test.cpp.

#include "common/exec/worker_pool.h"

#include <gtest/gtest.h>
#include <pthread.h>
#include <sched.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "common/buffer/notifier.h"
#include "common/exec/executor.h"
#include "common/exec/join.h"
#include "common/rt/guard.h"
#include "common/time/slot_clock.h"
#include "tests/common/rt_guard/require.h"

// For all files of this program: the tests of the RT functions run inside an RtScope, and so do the
// threads of the pool.
GSTACK_REQUIRE_RT_GUARD();

namespace gstack {
namespace {

using std::chrono::milliseconds;

const std::vector<CoreClass> kLaptop = {CoreClass::P, CoreClass::E, CoreClass::E, CoreClass::E,
                                        CoreClass::E};

std::vector<WorkerSpec> specs_of(const std::vector<CoreClass>& cores) {
  std::vector<WorkerSpec> specs;
  for (size_t i = 0; i < cores.size(); ++i) {
    specs.push_back({static_cast<uint8_t>(240 + i), cores[i],
                     cores[i] == CoreClass::P ? 2'100'000U : 1'500'000U});
  }
  return specs;
}

std::vector<rt::ThreadSpec> threads_of(size_t count) {
  std::vector<rt::ThreadSpec> threads(count);
  for (size_t i = 0; i < count; ++i) {
    threads[i].name = "test-worker/" + std::to_string(i);
  }
  return threads;
}

struct Pool {
  Pool(const std::vector<CoreClass>& cores, SlotClock::Mode mode)
      : Pool(cores, mode, threads_of(cores.size())) {}
  Pool(const std::vector<CoreClass>& cores, SlotClock::Mode mode,
       const std::vector<rt::ThreadSpec>& threads)
      : clock(mode, 1'000'000'000, 500'000, 0),  // stepped: one sample is one ns
        pool(std::move(WorkerPool::create(specs_of(cores), threads, clock).value())) {}
  WorkerPool* operator->() const { return pool.get(); }

  SlotClock clock;
  std::unique_ptr<WorkerPool> pool;
};

PoolTask task_of(Task fn, uint32_t cycles_p, uint32_t cycles_e) {
  return {.fn = fn,
          .cycles_p = cycles_p,
          .cycles_e = cycles_e,
          .min_cycles_p = cycles_p,
          .min_cycles_e = cycles_e,
          .deadline_ns = UINT64_MAX};
}

// Without a bound a lost task would look like a slow machine; ctest ends the test then.
template <class Condition>
void wait_for(Condition condition) {
  while (!condition()) {
    std::this_thread::sleep_for(milliseconds(1));
  }
}

// --- Every task runs exactly once ---

// What the decoder does: jobs of several parts in a fixed set of records. The last part returns
// the record through the executor of the submitting thread, which uses it again at once. Random
// costs and deadlines make workers steal, leave tasks to others and run hopeless ones.
struct Decoding {
  static constexpr uint32_t kTasks = 600'000, kRecords = 32, kParts = 28;

  struct Record {
    JoinCounter join;
    std::atomic<uint32_t> parts_left{0};    // as cbs_left: counted down before complete_one()
    std::array<uint32_t, kParts> result{};  // plain memory, handed over by the join
    uint32_t first = 0, parts = 0;
  };

  Decoding() : executor(5, wake), seen(kTasks) {
    free.reserve(kRecords);
    for (uint32_t r = 0; r < kRecords; ++r) {
      free.push_back(r);
    }
  }

  void run_part(uint32_t r, uint32_t part, uint32_t worker) noexcept {
    Record& record = records[r];
    const uint32_t id = record.first + part;
    repeated.fetch_add(seen[id].fetch_add(1, std::memory_order_relaxed), std::memory_order_relaxed);
    record.result[part] = id + 1;
    record.parts_left.fetch_sub(1, std::memory_order_release);
    record.join.complete_one(worker);
  }

  void finish(uint32_t r) noexcept {
    Record& record = records[r];
    wrong += record.parts_left.load(std::memory_order_acquire) == 0 ? 0U : 1U;
    for (uint32_t part = 0; part < record.parts; ++part) {
      wrong += record.result[part] == record.first + part + 1 ? 0U : 1U;
    }
    done += record.parts;
    free.push_back(r);
  }

  Notifier wake;
  SerialExecutor executor;
  std::array<Record, kRecords> records;
  std::vector<uint32_t> free;  // the submitting thread's
  std::vector<std::atomic<uint8_t>> seen;
  std::atomic<uint32_t> repeated{0};
  uint32_t done = 0, wrong = 0;
};

TEST(WorkerPool, RunsEveryTaskExactlyOnce) {
  const auto state = std::make_unique<Decoding>();
  Decoding& d = *state;
  // Ends first: a worker may still be in execute() when its last task has run already.
  const Pool pool(kLaptop, SlotClock::Mode::realtime);
  std::mt19937 random(1);
  uint32_t submitted = 0;
  uint32_t refused = 0;
  uint32_t pauses = 0;
  {
    const rt::RtScope scope;
    std::array<PoolTask, Decoding::kParts> tasks;
    while (d.done < Decoding::kTasks) {
      const uint32_t seen = d.wake.prepare();
      const size_t ran = d.executor.run_pending();
      if (d.free.empty() || submitted == Decoding::kTasks) {
        if (ran == 0) {
          d.wake.wait(seen);
        }
        continue;
      }
      const uint32_t r = d.free.back();
      Decoding::Record& record = d.records[r];
      record.first = submitted;
      record.parts = std::min<uint32_t>(1 + static_cast<uint32_t>(random() % Decoding::kParts),
                                        Decoding::kTasks - submitted);
      record.parts_left.store(record.parts, std::memory_order_relaxed);
      record.join.arm(record.parts, d.executor, [&d, r](uint32_t) noexcept { d.finish(r); });
      const auto cycles = static_cast<uint32_t>(random() % 20'000);
      const uint64_t deadline = static_cast<uint64_t>(pool.clock.now_ns()) + random() % 40'000;
      for (uint32_t part = 0; part < record.parts; ++part) {
        tasks[part] = {
            .fn = [&d, r, part](uint32_t worker) noexcept { d.run_part(r, part, worker); },
            .cycles_p = cycles,
            .cycles_e = 2 * cycles,
            .min_cycles_p = cycles / 2,
            .min_cycles_e = cycles,
            .deadline_ns = random() % 4 == 0 ? UINT64_MAX : deadline};
      }
      if (!pool->submit({tasks.data(), record.parts})) {
        ++refused;  // the record stays free
        if (ran == 0) {
          d.wake.wait(seen);
        }
        continue;
      }
      d.free.pop_back();
      submitted += record.parts;
      if (random() % 512 == 0) {  // let the workers fall asleep
        ++pauses;
        while (d.done < submitted) {
          const uint32_t before = d.wake.prepare();
          if (d.executor.run_pending() == 0) {
            d.wake.wait(before);
          }
        }
        const timespec pause{0, 50'000};
        nanosleep(&pause, nullptr);
      }
    }
  }
  uint64_t steals = 0;
  for (size_t w = 0; w < kLaptop.size(); ++w) {
    steals += pool->steals(w);
  }
  std::printf("%u tasks, %llu stolen, %u submissions refused, %u pauses\n", d.done,
              static_cast<unsigned long long>(steals), refused, pauses);
  EXPECT_EQ(submitted, Decoding::kTasks);
  EXPECT_EQ(d.wrong, 0U);
  EXPECT_EQ(d.repeated.load(), 0U);
  EXPECT_TRUE(std::all_of(d.seen.begin(), d.seen.end(), [](const auto& n) { return n == 1; }));
  EXPECT_GT(steals, 100U);
}

TEST(WorkerPool, DestructorRunsWhatIsLeft) {
  constexpr int kTasks = 100;
  for (int round = 0; round < 200; ++round) {
    std::atomic<int> runs{0};
    {
      const Pool pool({CoreClass::P, CoreClass::E}, SlotClock::Mode::realtime);
      for (int i = 0; i < kTasks; ++i) {
        ASSERT_TRUE(pool->execute([&runs](uint32_t) noexcept { ++runs; }, 0));
      }
    }
    ASSERT_EQ(runs.load(), kTasks);
  }
}

// The second task waits behind the first one, which takes 5 ms instead of 1 cycle. For the P core
// it is too expensive to steal. After 4 ms it does not fit the E core any more, which then leaves
// it to the P core: that one must not have ended meanwhile.
TEST(WorkerPool, DestructorWaitsForATaskThatNobodyWantsYet) {
  std::atomic<int> runs{0};
  {
    const Pool pool({CoreClass::P, CoreClass::E}, SlotClock::Mode::realtime);
    const int64_t start = pool.clock.now_ns();
    const std::array<PoolTask, 2> tasks = {
        PoolTask{.fn =
                     [&pool, start](uint32_t) noexcept {
                       while (pool.clock.now_ns() < start + 5'000'000) {
                       }
                     },
                 .cycles_p = UINT32_MAX,
                 .cycles_e = 1},
        PoolTask{.fn = [&runs](uint32_t) noexcept { ++runs; },
                 .cycles_p = UINT32_MAX,
                 .cycles_e = 1,
                 .min_cycles_p = 0,
                 .min_cycles_e = 6'000'000,
                 .deadline_ns = static_cast<uint64_t>(start + 8'000'000)}};
    ASSERT_TRUE(pool->submit(tasks));
  }
  EXPECT_EQ(runs, 1);
}

TEST(WorkerPool, FullQueueRefusesTheWholeSubmission) {
  const Pool pool({CoreClass::P}, SlotClock::Mode::stepped);
  std::atomic<bool> started{false};
  std::atomic<bool> release{false};
  std::atomic<uint32_t> runs{0};
  ASSERT_TRUE(pool->execute(
      [&](uint32_t) noexcept {
        started = true;
        while (!release) {
          sched_yield();
        }
      },
      0));
  wait_for([&] { return started.load(); });
  const PoolTask count = task_of([&runs](uint32_t) noexcept { ++runs; }, 100, 100);
  const std::vector<PoolTask> all(WorkerPool::kQueueDepth, count);
  ASSERT_TRUE(pool->submit({all.data(), all.size() - 1}));
  EXPECT_FALSE(pool->submit({all.data(), 2}));
  EXPECT_FALSE(pool->submit(all));
  EXPECT_TRUE(pool->submit({all.data(), 1}));
  EXPECT_FALSE(pool->execute(count.fn, 0));
  release = true;
  wait_for([&] { return runs == all.size(); });
  // Room again, for all of them.
  wait_for([&] { return pool->submit(all); });
  wait_for([&] { return runs == 2 * all.size(); });
}

// --- Threads ---

TEST(WorkerPool, WorkerNumbersFollowTheList) {
  cpu_set_t allowed;
  ASSERT_EQ(sched_getaffinity(0, sizeof(allowed), &allowed), 0);
  std::vector<WorkerSpec> workers;
  std::vector<rt::ThreadSpec> threads;
  for (size_t cpu = 0; cpu < 64 && workers.size() < 4; ++cpu) {
    if (CPU_ISSET(cpu, &allowed)) {
      workers.push_back({static_cast<uint8_t>(cpu), CoreClass::E, 1'500'000});
      threads.push_back(threads_of(workers.size()).back());
      threads.back().cpus.set(cpu);
    }
  }
  const SlotClock clock(SlotClock::Mode::stepped, 1'000'000'000, 500'000, 0);
  const auto created = WorkerPool::create(workers, threads, clock);
  ASSERT_TRUE(created) << created.error().message;
  // Tasks of 1 ms go to different workers; none ends before all have begun.
  struct Seen {
    std::atomic<size_t> begun{0};
    std::array<std::atomic<int>, 4> cpu{-1, -1, -1, -1};
    std::array<std::array<char, 16>, 4> name{};
    std::atomic<size_t> ended{0};
  } seen;
  const std::vector<PoolTask> tasks(
      workers.size(), task_of(
                          [&seen, count = workers.size()](uint32_t worker) noexcept {
                            seen.cpu[worker] = sched_getcpu();
                            pthread_getname_np(pthread_self(), seen.name[worker].data(), 16);
                            ++seen.begun;
                            while (seen.begun < count) {
                              sched_yield();
                            }
                            ++seen.ended;
                          },
                          1'500'000, 1'500'000));
  ASSERT_TRUE(created.value()->submit(tasks));
  wait_for([&] { return seen.ended == workers.size(); });
  for (size_t w = 0; w < workers.size(); ++w) {
    EXPECT_EQ(seen.cpu[w], workers[w].cpu);
    EXPECT_EQ(threads[w].name, seen.name[w].data());
  }
}

int64_t cpu_time_ns(pthread_t thread) {
  clockid_t clock{};
  timespec time{};
  if (pthread_getcpuclockid(thread, &clock) != 0 || clock_gettime(clock, &time) != 0) {
    return -1;
  }
  return int64_t{time.tv_sec} * 1'000'000'000 + time.tv_nsec;
}

// A worker without work polls while a task waits, even if it cannot have it, and sleeps otherwise.
TEST(WorkerPool, SleepsOnlyWhenNothingWaits) {
  std::atomic<bool> release{false};
  std::atomic<bool> hold{true};
  std::atomic<bool> last{false};
  std::atomic<int> blocked{0};
  std::array<pthread_t, 2> threads{};
  const Pool pool({CoreClass::P, CoreClass::E}, SlotClock::Mode::stepped);
  const Task block = [&](uint32_t worker) noexcept {
    threads[worker] = pthread_self();
    ++blocked;
    while (!release) {
      sched_yield();
    }
  };
  // One for each worker, then one that only the P core can finish soon: it waits there.
  constexpr uint32_t kMs = 2'100'000;
  const std::array<PoolTask, 2> first = {task_of(block, kMs, 0xFFFFFFFF), task_of(block, kMs, 1)};
  ASSERT_TRUE(pool->submit(first));
  wait_for([&] { return blocked == 2; });
  release = true;  // both go on; the P core is held again by the next task
  ASSERT_TRUE(pool->submit(std::array<PoolTask, 2>{
      task_of(
          [&](uint32_t) noexcept {
            ++blocked;
            while (hold) {
              sched_yield();
            }
          },
          kMs, 0xFFFFFFFF),
      task_of([&last](uint32_t) noexcept { last = true; }, kMs, 0xFFFFFFFF)}));
  wait_for([&] { return blocked == 3; });

  const int64_t before = cpu_time_ns(threads[1]);
  wait_for([&] { return cpu_time_ns(threads[1]) - before > 5'000'000; });  // it polls
  EXPECT_FALSE(last);
  hold = false;
  wait_for([&] { return last.load(); });
  for (const pthread_t thread : threads) {  // both sleep: their CPU time stands still
    wait_for([&] {
      const int64_t start = cpu_time_ns(thread);
      std::this_thread::sleep_for(milliseconds(20));
      return cpu_time_ns(thread) == start;
    });
  }
  // One submission wakes them.
  ASSERT_TRUE(pool->execute([&last](uint32_t) noexcept { last = false; }, 0));
  wait_for([&] { return !last; });
}

// False after 20 s: long enough for any machine, short enough for a test that fails.
template <class Condition>
bool soon(Condition condition) {
  for (int i = 0; i < 20'000; ++i) {
    if (condition()) {
      return true;
    }
    std::this_thread::sleep_for(milliseconds(1));
  }
  return false;
}

// The worker of the second task has started something that takes 0.1 ms by the plan and does not
// come back. An equal worker runs the task all the same.
TEST(WorkerPool, AFrozenOwnerDoesNotHoldItsTasks) {
  std::array<std::atomic<bool>, 2> release{};
  std::atomic<int> blocked{0};
  std::atomic<int> runs{0};
  const Pool pool({CoreClass::E, CoreClass::E}, SlotClock::Mode::realtime);
  const Task block = [&](uint32_t worker) noexcept {
    ++blocked;
    while (!release[worker]) {
      sched_yield();
    }
  };
  // 1 ms each, so that every worker gets one and starts with its own.
  const std::array<PoolTask, 2> blocks = {task_of(block, 1'500'000, 1'500'000),
                                          task_of(block, 1'500'000, 1'500'000)};
  ASSERT_TRUE(pool->submit(blocks));
  wait_for([&] { return blocked == 2; });
  const std::vector<PoolTask> tasks(
      4, task_of([&runs](uint32_t) noexcept { ++runs; }, 150'000, 150'000));
  ASSERT_TRUE(pool->submit(tasks));  // two for each
  release[1] = true;
  EXPECT_TRUE(soon([&] { return runs == 4; })) << runs << " of 4 tasks ran";
  EXPECT_GE(pool->steals(1), 2U);
  release[0] = true;
}

uint64_t end_of_1ms(const Pool& pool) {
  const PoolGroup group{0, 0, 1'500'000, 1};
  uint64_t end = 0;
  pool->estimate({&group, 1}, {&end, 1}, false);
  return end;
}

// The estimate shows whether the worker needs a wake-up of 37 us.
TEST(WorkerPool, WorkerPollsForAWhileAndThenSleeps) {
  std::vector<rt::ThreadSpec> threads = threads_of(1);
  const SlotClock clock(SlotClock::Mode::stepped, 1'000'000'000, 500'000, 0);
  for (const auto& [spin_us, end] :
       {std::pair{60'000'000U, 1'000'000U}, std::pair{5U, 1'037'000U}}) {
    threads.at(0).spin_us = spin_us;
    const Pool pool({CoreClass::E}, SlotClock::Mode::stepped, threads);
    std::atomic<bool> done{false};
    ASSERT_TRUE(pool->execute([&done](uint32_t) noexcept { done = true; }, 0));
    wait_for([&] { return done.load(); });
    EXPECT_TRUE(soon([&pool, end = end] { return end_of_1ms(pool) == end; }))
        << "spin_us " << spin_us << ": " << end_of_1ms(pool);
    std::this_thread::sleep_for(milliseconds(20));
    EXPECT_EQ(end_of_1ms(pool), end) << "spin_us " << spin_us;
  }
}

TEST(WorkerPool, MeasuredSpeedChangesTheEstimate) {
  const Pool pool({CoreClass::E}, SlotClock::Mode::stepped);
  EXPECT_TRUE(soon([&] { return end_of_1ms(pool) == 1'037'000; })) << end_of_1ms(pool);
  std::atomic<bool> done{false};
  ASSERT_TRUE(pool->execute(
      [&](uint32_t worker) noexcept {
        pool->report_ratio(worker, 3U << 15);  // 1.5
        done = true;
      },
      0));
  wait_for([&] { return done.load(); });
  EXPECT_TRUE(soon([&] { return end_of_1ms(pool) == 1'537'000; })) << end_of_1ms(pool);
  const BusyWindow busy{0, 10'000'000};
  pool->set_calendar(0, {&busy, 1});
  EXPECT_EQ(end_of_1ms(pool), 11'500'000U);
}

// --- Without workers: the stepped mode ---

TEST(WorkerPool, WithoutWorkersTasksRunInTheCaller) {
  SlotClock clock(SlotClock::Mode::stepped, 1'000'000'000, 500'000, 0);
  const auto created = WorkerPool::create({}, {}, clock);
  ASSERT_TRUE(created);
  WorkerPool& pool = *created.value();
  std::vector<int> order;
  order.reserve(4);
  const auto note = [&order](int id) {
    return task_of(
        [&order, id](uint32_t worker) noexcept {
          order.push_back(10 * static_cast<int>(worker) + id);
        },
        1000, 1000);
  };
  const std::array<PoolTask, 3> tasks = {note(3), note(1), note(2)};
  EXPECT_TRUE(pool.submit(tasks));
  EXPECT_EQ(order, (std::vector<int>{3, 1, 2})) << "in the given order, before submit() returns";
  EXPECT_TRUE(pool.execute(note(4).fn, 0));
  EXPECT_EQ(order.back(), 4);

  const BusyWindow busy{0, 1'000'000};
  pool.set_calendar(0, {&busy, 1});
  pool.report_ratio(0, 1U << 20);
  clock.observe(777);
  const std::array<PoolGroup, 2> groups = {{{0, 1000, 1000, 5}, {900'000, 1000, 1000, 5}}};
  std::array<uint64_t, 2> end{};
  pool.estimate(groups, end, false);
  EXPECT_EQ(end, (std::array<uint64_t, 2>{777, 777}));
  EXPECT_EQ(pool.steals(0), 0U);
}

// Completions go through the executor of the caller, so a job that submits the next one does not
// nest.
TEST(WorkerPool, WithoutWorkersJobsFollowEachOtherInOrder) {
  struct Chain {
    SlotClock clock{SlotClock::Mode::stepped, 46'080'000, 23'040, 0};
    std::unique_ptr<WorkerPool> pool = std::move(WorkerPool::create({}, {}, clock).value());
    Notifier wake;
    SerialExecutor executor{1, wake};
    JoinCounter join;
    std::vector<int> order;
    int depth = 0, deepest = 0;

    void start(int job) noexcept {
      deepest = std::max(deepest, ++depth);
      join.arm(2, executor, [this, job](uint32_t) noexcept {
        order.push_back(10 * job + 9);
        if (job < 3) {
          start(job + 1);
        }
      });
      std::array<PoolTask, 2> parts;
      for (int part = 0; part < 2; ++part) {
        parts[static_cast<size_t>(part)] = task_of(
            [this, job, part](uint32_t worker) noexcept {
              order.push_back(10 * job + part);
              join.complete_one(worker);
            },
            1, 1);
      }
      EXPECT_TRUE(pool->submit(parts));
      --depth;
    }
  };
  const auto chain = std::make_unique<Chain>();
  chain->order.reserve(16);
  chain->start(1);
  while (chain->executor.run_pending() != 0) {
  }
  EXPECT_EQ(chain->order, (std::vector<int>{10, 11, 19, 20, 21, 29, 30, 31, 39}));
  EXPECT_EQ(chain->deepest, 1);
}

// --- Errors ---

TEST(WorkerPool, RejectsInvalidPlans) {
  const SlotClock clock(SlotClock::Mode::stepped, 1'000'000'000, 500'000, 0);
  const std::vector<CoreClass> two(2, CoreClass::E);
  const auto error = [&](const std::vector<WorkerSpec>& workers,
                         const std::vector<rt::ThreadSpec>& threads) {
    const auto result = WorkerPool::create(workers, threads, clock);
    return result ? std::string("accepted") : result.error().message;
  };
  EXPECT_EQ(error(specs_of(two), threads_of(2)), "accepted");
  EXPECT_EQ(error(specs_of(two), threads_of(1)), "2 workers and 1 threads; at most 8 of each");
  EXPECT_EQ(error(specs_of(std::vector<CoreClass>(9, CoreClass::E)), threads_of(9)),
            "9 workers and 9 threads; at most 8 of each");
  std::vector<WorkerSpec> workers = specs_of(two);
  workers.at(1).khz = 0;
  EXPECT_EQ(error(workers, threads_of(2)), "worker 'test-worker/1' has no valid frequency");
  workers = specs_of(two);
  std::vector<rt::ThreadSpec> threads = threads_of(2);
  threads.at(0).cpus.set(3);
  workers.at(0).cpu = 5;
  EXPECT_EQ(error(workers, threads),
            "worker 'test-worker/0' is planned for CPU 5, but its thread cannot run there");
  // The first thread runs already when the second one fails; it is ended again.
  threads = threads_of(2);
  threads.at(1).name.clear();
  EXPECT_NE(error(specs_of(two), threads).find("name"), std::string::npos);
}

// The pool is made in the child process: a fork does not copy its threads.
TEST(WorkerPoolDeathTest, MisuseIsFatal) {
  const auto misuse = [](auto&& call) {
    const Pool pool({CoreClass::P}, SlotClock::Mode::stepped);
    call(*pool.pool);
  };
  EXPECT_DEATH(misuse([](WorkerPool& pool) {
                 static_cast<void>(pool.execute([](uint32_t) noexcept {}, 1));
               }),
               "producer == 0");
  EXPECT_DEATH(misuse([](WorkerPool& pool) {
                 pool.set_calendar(0, std::vector<BusyWindow>(WorkerPool::kMaxWindows + 1));
               }),
               "kMaxWindows");
  EXPECT_DEATH(misuse([](WorkerPool& pool) { pool.set_calendar(1, {}); }), "worker < size_");
  EXPECT_DEATH(misuse([](WorkerPool& pool) {
                 std::array<uint64_t, 1> end{};
                 pool.estimate(std::array<PoolGroup, 2>{}, end, false);
               }),
               "finish_ns.size");
}

}  // namespace
}  // namespace gstack
