// Cost of the LDPC worker pool (phy.md 5.4). The arguments are CPU numbers of the i7-1355U: 2 is a
// performance core, 10 an efficiency core.

#include <benchmark/benchmark.h>
#include <pthread.h>
#include <sched.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "common/arch/arch.h"
#include "common/buffer/notifier.h"
#include "common/exec/detail/pool_core.h"
#include "common/exec/executor.h"
#include "common/exec/join.h"
#include "common/exec/worker_pool.h"
#include "common/time/slot_clock.h"
#include "common/types.h"
#include "tests/bench/iterations.h"

namespace gstack {
namespace {

bool pin(int64_t cpu) {
  cpu_set_t set;
  CPU_ZERO(&set);
  CPU_SET(static_cast<size_t>(cpu), &set);
  return pthread_setaffinity_np(pthread_self(), sizeof(set), &set) == 0;
}

// Runs the benchmark thread on range(0) and gives the affinity back afterwards.
class Pinned {
 public:
  explicit Pinned(benchmark::State& state) {
    pthread_getaffinity_np(pthread_self(), sizeof(before_), &before_);
    if (!pin(state.range(0))) {
      state.SkipWithError("no such CPU");
    }
  }
  Pinned(const Pinned&) = delete;
  Pinned& operator=(const Pinned&) = delete;
  ~Pinned() { pthread_setaffinity_np(pthread_self(), sizeof(before_), &before_); }

 private:
  cpu_set_t before_{};
};

// 1 P and 4 E cores, one code block of the 4th transmission with 8 iterations (phy.md 5.3).
constexpr std::array<WorkerSpec, 5> kWorkers = {{{0, CoreClass::P, 2'100'000},
                                                 {6, CoreClass::E, 1'500'000},
                                                 {7, CoreClass::E, 1'500'000},
                                                 {10, CoreClass::E, 1'500'000},
                                                 {11, CoreClass::E, 1'500'000}}};

SlotClock make_clock() { return {SlotClock::Mode::realtime, 46'080'000, 23'040, 0}; }

PoolTask code_block(Task fn) {
  return {.fn = fn,
          .cycles_p = 248'000,
          .cycles_e = 438'000,
          .min_cycles_p = 130'000,
          .min_cycles_e = 234'000,
          .deadline_ns = UINT64_MAX};
}

// CPU 6 as l1-ul plans it for slot 8: the symbols of slot 9 and PRACH.
void write_calendar(detail::PoolCore& core, uint64_t now) {
  std::array<BusyWindow, 15> rx{};
  for (size_t i = 0; i < 14; ++i) {
    rx[i] = {now + 100'000 + i * 35'714, now + 110'000 + i * 35'714};
  }
  rx[14] = {now + 647'000, now + 797'000};
  core.set_calendar(1, rx);
  const BusyWindow front_end{now + 647'000, now + 807'000};
  core.set_calendar(0, {&front_end, 1});
}

// One check of the joint plan: two slots of range(1) TBs with range(2) code blocks each.
void estimate(benchmark::State& state) {
  const Pinned pinned(state);
  const SlotClock clock = make_clock();
  const auto core = std::make_unique<detail::PoolCore>(kWorkers, clock);
  const auto now = static_cast<uint64_t>(clock.now_ns());
  write_calendar(*core, now);
  const auto tbs = static_cast<size_t>(state.range(1));
  std::vector<PoolGroup> groups;
  for (size_t slot = 0; slot < 2; ++slot) {
    for (size_t t = 0; t < tbs; ++t) {
      groups.push_back({now + 40'000 * (t + 1) / tbs + slot * 350'000, 248'000, 438'000,
                        static_cast<uint16_t>(static_cast<size_t>(state.range(2)) / tbs)});
    }
  }
  std::vector<uint64_t> end(groups.size());
  for (auto _ : state) {
    core->estimate(groups, end, false);
    benchmark::DoNotOptimize(end.data());
    benchmark::ClobberMemory();
  }
}
BENCHMARK(estimate)
    ->ArgNames({"cpu", "tbs", "blocks"})
    ->ArgsProduct({{2, 10}, {1}, {14}})
    ->ArgsProduct({{2, 10}, {8}, {16, 128}});

// Time of part(core), which handles 14 tasks; before(core) and after(core) are not measured.
template <class Before, class Part, class After>
void per_slot(benchmark::State& state, Before before, Part part, After after) {
  const Pinned pinned(state);
  const SlotClock clock = make_clock();
  const auto core = std::make_unique<detail::PoolCore>(kWorkers, clock);
  for (auto _ : state) {
    before(*core);
    const uint64_t start = arch::ticks();
    part(*core);
    const uint64_t end = arch::ticks();
    after(*core);
    state.SetIterationTime(static_cast<double>(arch::ticks_to_ns(end - start)) * 1e-9);
  }
  state.SetItemsProcessed(bench::iterations(state) * 14);
}

const std::vector<PoolTask>& slot_of_tasks() {
  static const std::vector<PoolTask> tasks(14, code_block([](uint32_t) noexcept {}));
  return tasks;
}
void submit_slot(detail::PoolCore& core) { GSTACK_ASSERT(core.submit(slot_of_tasks())); }

void drain(detail::PoolCore& core) {
  Task task;
  for (size_t w = 0; w < kWorkers.size(); ++w) {
    while (core.next_task(w, task)) {
    }
  }
  GSTACK_ASSERT(core.pending() == 0);
}

// Placing and publishing the 14 code blocks of a slot; all lines are in the cache.
void submit(benchmark::State& state) {
  per_slot(
      state, [](detail::PoolCore&) {}, [](detail::PoolCore& core) { submit_slot(core); }, drain);
}
BENCHMARK(submit)->ArgName("cpu")->Arg(2)->Arg(10)->UseManualTime();

// All 14 taken by the P core: its own ones first, the others from the queues of the rest.
void take_or_steal(benchmark::State& state) {
  per_slot(
      state, submit_slot,
      [](detail::PoolCore& core) {
        Task task;
        for (int i = 0; i < 14; ++i) {
          GSTACK_ASSERT(core.next_task(0, task));
        }
      },
      drain);
}
BENCHMARK(take_or_steal)->ArgName("cpu")->Arg(2)->Arg(10)->UseManualTime();

// Median and 99th percentile of latencies in ticks.
class Latencies {
 public:
  Latencies() { ticks_.reserve(1 << 20); }
  void add(uint64_t ticks) {
    if (ticks_.size() < ticks_.capacity()) {
      ticks_.push_back(ticks);
    }
  }
  void report(benchmark::State& state, const std::string& name) {
    std::sort(ticks_.begin(), ticks_.end());
    const auto at = [&](size_t percent) {
      return static_cast<double>(arch::ticks_to_ns(ticks_[(ticks_.size() - 1) * percent / 100]));
    };
    state.counters[name + "_p50_ns"] = at(50);
    state.counters[name + "_p99_ns"] = at(99);
  }

 private:
  std::vector<uint64_t> ticks_;
};

// A job of one code block from the submitting thread to a worker on another CPU and back, as
// l1-ul sees it: submit, run, JoinCounter, SerialExecutor, Notifier. spin_us = 0: the worker and
// the submitting thread always sleep in between.
template <uint32_t kSpinUs>
void job_round_trip(benchmark::State& state) {
  const Pinned pinned(state);
  const SlotClock clock = make_clock();
  const WorkerSpec worker{static_cast<uint8_t>(state.range(1)), CoreClass::E, 1'500'000};
  rt::ThreadSpec thread;
  thread.name = "bench-worker/0";
  thread.cpus.set(worker.cpu);
  thread.spin_us = kSpinUs;
  const auto pool = std::move(WorkerPool::create({&worker, 1}, {&thread, 1}, clock).value());
  struct Shared {
    Notifier wake{kSpinUs};
    SerialExecutor executor{1, wake};
    JoinCounter join;
    uint64_t started = 0;  // by the worker, before the join
    bool done = false;
  };
  const auto shared = std::make_unique<Shared>();
  Shared& s = *shared;
  const PoolTask task = code_block([&s](uint32_t number) noexcept {
    s.started = arch::ticks();
    s.join.complete_one(number);
  });
  Latencies there;
  Latencies back;
  for (auto _ : state) {
    s.done = false;
    s.join.arm(1, s.executor, [&s](uint32_t) noexcept { s.done = true; });
    const uint64_t begin = arch::ticks();
    GSTACK_ASSERT(pool->submit({&task, 1}));
    while (!s.done) {
      const uint32_t seen = s.wake.prepare();
      if (s.executor.run_pending() == 0) {
        s.wake.wait(seen);
      }
    }
    const uint64_t end = arch::ticks();
    there.add(s.started - begin);
    back.add(end - s.started);
  }
  there.report(state, "start");
  back.report(state, "return");
}
BENCHMARK_TEMPLATE(job_round_trip, 5)
    ->ArgNames({"cpu", "worker"})
    ->Args({2, 10})
    ->Args({10, 2})
    ->UseRealTime();
BENCHMARK_TEMPLATE(job_round_trip, 0)
    ->ArgNames({"cpu", "worker"})
    ->Args({2, 10})
    ->Args({10, 2})
    ->UseRealTime();

// A task for a worker that comes too late; a polling worker on another CPU steals it. From submit()
// to the first instruction of the task.
void steal_latency(benchmark::State& state) {
  const Pinned pinned(state);
  const SlotClock clock = make_clock();
  // The owner is slower on paper, so the thief always wins, but too slow to be chosen: it is
  // expected to be asleep and has a long calendar entry.
  constexpr std::array<WorkerSpec, 2> kPair = {
      {{0, CoreClass::E, 1'500'000}, {1, CoreClass::P, 2'100'000}}};
  const auto core = std::make_unique<detail::PoolCore>(kPair, clock);
  const BusyWindow always{0, UINT64_MAX / 2};
  core->set_calendar(1, {&always, 1});
  std::atomic<bool> stop{false};
  std::atomic<bool> ready{false};
  std::atomic<uint64_t> started{0};
  std::thread thief([&, cpu = state.range(1)] {
    pin(cpu);
    ready = true;
    Task task;
    while (!stop.load(std::memory_order_relaxed)) {
      if (core->next_task(1, task)) {
        task(1);
      } else {
        arch::cpu_relax();
      }
    }
  });
  while (!ready) {
    std::this_thread::yield();
  }
  const PoolTask task = code_block([&started](uint32_t) noexcept { started.store(arch::ticks()); });
  Latencies there;
  Task none;
  for (auto _ : state) {
    const uint64_t begin = arch::ticks();
    GSTACK_ASSERT(core->submit({&task, 1}));
    uint64_t at = 0;
    while ((at = started.exchange(0)) == 0) {
      arch::cpu_relax();
    }
    there.add(at - begin);
    GSTACK_ASSERT(!core->next_task(0, none));  // the owner sees that it is gone
  }
  stop = true;
  thief.join();
  there.report(state, "start");
}
BENCHMARK(steal_latency)->ArgNames({"cpu", "worker"})->Args({2, 10})->Args({10, 2})->UseRealTime();

}  // namespace
}  // namespace gstack
