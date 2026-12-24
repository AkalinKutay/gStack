#include "common/exec/executor.h"

#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <thread>
#include <vector>

#include "common/buffer/notifier.h"
#include "common/exec/join.h"
#include "common/exec/task.h"
#include "common/rt/guard.h"

namespace gstack {
namespace {

TEST(InlineExecutor, RunsAtOnceInTheCaller) {
  InlineExecutor executor;
  uint32_t got = 0;
  EXPECT_TRUE(executor.execute([&got](uint32_t worker) noexcept { got = worker; }, 5));
  EXPECT_EQ(got, 5U);
}

struct Serial {
  explicit Serial(uint32_t producers) : executor(producers, wake) {}
  Notifier wake;
  SerialExecutor executor;
};

TEST(SerialExecutor, RunsTasksOfAProducerInOrderAndPassesItsNumber) {
  const auto serial = std::make_unique<Serial>(3);
  std::vector<uint32_t> order;
  order.reserve(16);
  for (uint32_t i = 0; i < 4; ++i) {
    for (const uint32_t producer : {2U, 0U}) {
      ASSERT_TRUE(serial->executor.execute(
          [&order, i](uint32_t worker) noexcept { order.push_back(10 * worker + i); }, producer));
    }
  }
  EXPECT_TRUE(order.empty()) << "ran before run_pending()";
  EXPECT_EQ(serial->executor.run_pending(), 8U);
  EXPECT_EQ(order, (std::vector<uint32_t>{0, 1, 2, 3, 20, 21, 22, 23}));
  EXPECT_EQ(serial->executor.run_pending(), 0U);
}

TEST(SerialExecutor, RefusesATaskWhenTheRingOfTheProducerIsFull) {
  const auto serial = std::make_unique<Serial>(2);
  int runs = 0;
  const Task task = [&runs](uint32_t) noexcept { ++runs; };
  for (size_t i = 0; i < SerialExecutor::kDepth; ++i) {
    ASSERT_TRUE(serial->executor.execute(task, 0));
  }
  const uint32_t seen = serial->wake.prepare();
  EXPECT_FALSE(serial->executor.execute(task, 0));
  EXPECT_EQ(serial->wake.prepare(), seen) << "nothing to wake up for";
  EXPECT_TRUE(serial->executor.execute(task, 1)) << "the other producer has its own ring";
  EXPECT_EQ(serial->executor.run_pending(), SerialExecutor::kDepth + 1);
  EXPECT_EQ(runs, static_cast<int>(SerialExecutor::kDepth) + 1);
  EXPECT_TRUE(serial->executor.execute(task, 0));
}

TEST(SerialExecutor, NotifiesTheConsumerAfterEveryTask) {
  const auto serial = std::make_unique<Serial>(1);
  const uint32_t seen = serial->wake.prepare();
  ASSERT_TRUE(serial->executor.execute([](uint32_t) noexcept {}, 0));
  EXPECT_NE(serial->wake.prepare(), seen);
}

// A task that submits again must not keep run_pending() busy forever.
TEST(SerialExecutor, LeavesNewTasksToTheNextCall) {
  const auto serial = std::make_unique<Serial>(1);
  struct Again {
    SerialExecutor* executor;
    int* runs;
    void operator()(uint32_t worker) noexcept {
      ++*runs;
      EXPECT_TRUE(executor->execute(*this, worker));
    }
  };
  int runs = 0;
  ASSERT_TRUE(serial->executor.execute(Again{&serial->executor, &runs}, 0));
  for (int call = 1; call <= 3; ++call) {
    EXPECT_EQ(serial->executor.run_pending(), 1U);
    EXPECT_EQ(runs, call);
  }
}

TEST(SerialExecutorDeathTest, ChecksTheNumberOfProducers) {
  Notifier wake;
  EXPECT_DEATH(SerialExecutor(0, wake), "producers");
  EXPECT_DEATH(SerialExecutor(SerialExecutor::kMaxProducers + 1, wake), "producers");
  const auto serial = std::make_unique<Serial>(2);
  EXPECT_DEATH(static_cast<void>(serial->executor.execute([](uint32_t) noexcept {}, 2)),
               "producer < producers_");
}

TEST(JoinCounter, LastPartHandsOverWithItsWorkerNumber) {
  InlineExecutor next;
  JoinCounter join;
  std::vector<uint32_t> done;
  done.reserve(2);
  for (int round = 0; round < 2; ++round) {  // it can be armed again
    join.arm(3, next, [&done](uint32_t worker) noexcept { done.push_back(worker); });
    join.complete_one(1);
    join.complete_one(4);
    EXPECT_EQ(done.size(), static_cast<size_t>(round));
    join.complete_one(2);
    ASSERT_EQ(done.size(), static_cast<size_t>(round) + 1);
    EXPECT_EQ(done.back(), 2U);
  }
}

// WorkerPool::submit() returned false: no part ever completes, and the next job uses the counter.
TEST(JoinCounter, MayBeArmedAgainWithoutCompletion) {
  InlineExecutor next;
  JoinCounter join;
  int first = 0;
  int second = 0;
  join.arm(2, next, [&first](uint32_t) noexcept { ++first; });
  join.arm(1, next, [&second](uint32_t) noexcept { ++second; });
  join.complete_one(0);
  EXPECT_EQ(first, 0);
  EXPECT_EQ(second, 1);
}

TEST(JoinCounterDeathTest, ProgrammingErrorsAreFatal) {
  struct Full final : Executor {
    bool execute(Task, uint32_t) noexcept override { return false; }
  };
  InlineExecutor next;
  Full full;
  JoinCounter join;
  const Task nothing = [](uint32_t) noexcept {};
  EXPECT_DEATH(join.arm(0, next, nothing), "n > 0");
  EXPECT_DEATH(join.complete_one(0), "more parts than armed");
  join.arm(1, full, nothing);
  EXPECT_DEATH(join.complete_one(0), "sized for every job");
}

// The way back of the decoder: jobs of several parts, finished by 5 workers in any order. on_done
// gives the job back, and it is used again at once. TSan sees a part that touches a job too late.
TEST(JoinCounter, JobsReturnThroughTheExecutorAndAreReused) {
  constexpr uint32_t kWorkers = 5;
  constexpr uint32_t kJobs = 8;
  constexpr uint32_t kRounds = 20'000;
  struct Job {
    JoinCounter join;
    std::array<uint32_t, 16> result{};  // plain: written by the workers, read by on_done
    uint32_t round = 0;
  };
  struct Shared {
    Notifier wake;
    SerialExecutor executor{kWorkers, wake};
    std::array<Job, kJobs> jobs;
    std::array<std::atomic<uint32_t>, kJobs> published{};  // round + 1
    std::atomic<bool> stop{false};
    std::vector<uint32_t> free;
    uint32_t done = 0;
    uint32_t wrong = 0;
  };
  const auto shared = std::make_unique<Shared>();
  shared->free.reserve(kJobs);
  for (uint32_t j = 0; j < kJobs; ++j) {
    shared->free.push_back(j);
  }
  std::vector<std::thread> workers;
  workers.reserve(kWorkers);
  for (uint32_t w = 0; w < kWorkers; ++w) {
    workers.emplace_back([&s = *shared, w] {
      const rt::RtScope scope;
      std::array<uint32_t, kJobs> seen{};
      while (!s.stop.load(std::memory_order_relaxed)) {
        for (uint32_t j = 0; j < kJobs; ++j) {
          const uint32_t round = s.published[j].load(std::memory_order_acquire);
          if (round == seen[j]) {
            continue;
          }
          seen[j] = round;
          // Every worker does exactly one part of every round, so all of them meet at the counter.
          Job& job = s.jobs[j];
          job.result[w] = round;
          job.join.complete_one(w);
        }
        std::this_thread::yield();
      }
    });
  }
  {
    const rt::RtScope scope;
    uint32_t started = 0;
    while (shared->done < kRounds) {
      const uint32_t seen = shared->wake.prepare();
      const size_t ran = shared->executor.run_pending();
      while (!shared->free.empty() && started < kRounds) {
        const uint32_t j = shared->free.back();
        shared->free.pop_back();
        Job& job = shared->jobs[j];
        job.round = ++started;
        job.result = {};
        job.join.arm(kWorkers, shared->executor, [s = shared.get(), j](uint32_t) noexcept {
          const Job& finished = s->jobs[j];
          for (uint32_t w = 0; w < kWorkers; ++w) {
            s->wrong += finished.result[w] == finished.round ? 0U : 1U;
          }
          ++s->done;
          s->free.push_back(j);
        });
        shared->published[j].store(started, std::memory_order_release);
      }
      if (ran == 0) {
        shared->wake.wait(seen);
      }
    }
  }
  shared->stop.store(true, std::memory_order_relaxed);
  for (std::thread& worker : workers) {
    worker.join();
  }
  EXPECT_EQ(shared->done, kRounds);
  EXPECT_EQ(shared->wrong, 0U);
}

// 6 producers, one consumer behind one Notifier: nothing is lost, the order per producer holds.
TEST(SerialExecutor, SixProducersLoseNothing) {
  constexpr uint32_t kProducers = 6;
  constexpr uint32_t kTasks = 100'000;
  struct Shared {
    Notifier wake;
    SerialExecutor executor{kProducers, wake};
    std::array<uint32_t, kProducers> next{};
    uint32_t wrong = 0;
  };
  const auto shared = std::make_unique<Shared>();
  std::vector<std::thread> producers;
  producers.reserve(kProducers);
  for (uint32_t p = 0; p < kProducers; ++p) {
    producers.emplace_back([&s = *shared, p] {
      for (uint32_t i = 0; i < kTasks; ++i) {
        const Task task = [&s, p, i](uint32_t worker) noexcept {
          s.wrong += worker == p && s.next[p] == i ? 0U : 1U;
          ++s.next[p];
        };
        while (!s.executor.execute(task, p)) {
          std::this_thread::yield();
        }
      }
    });
  }
  size_t done = 0;
  while (done < size_t{kProducers} * kTasks) {
    const uint32_t seen = shared->wake.prepare();
    const size_t ran = shared->executor.run_pending();
    done += ran;
    if (ran == 0) {
      shared->wake.wait(seen);
    }
  }
  for (std::thread& producer : producers) {
    producer.join();
  }
  EXPECT_EQ(shared->executor.run_pending(), 0U);
  EXPECT_EQ(shared->wrong, 0U);
  for (const uint32_t next : shared->next) {
    EXPECT_EQ(next, kTasks);
  }
}

}  // namespace
}  // namespace gstack
