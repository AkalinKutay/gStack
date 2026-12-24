#pragma once

// Two worker pools with the same interface, driven in virtual time by the tests of this directory:
// ReferencePool is written for the test from phy.md 5.4 alone, CorePool is the production code.
// Neither has threads: the test decides when a worker looks for work.

#include <gtest/gtest.h>
#include <sched.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "common/exec/detail/pool_core.h"
#include "common/exec/worker_pool.h"
#include "common/rt/guard.h"
#include "common/time/slot_clock.h"
#include "common/types.h"

namespace gstack::test {

// Times in us, work in thousands of cycles, speeds in thousands of cycles per us.
inline constexpr double kNever = 1e12;

struct Job {
  uint32_t id = 0;
  double p = 0, e = 0;          // the whole job
  double min_p = 0, min_e = 0;  // the least of it
  double deadline = kNever;
};
struct Group {
  double ready = 0;
  double p = 0, e = 0;
  uint16_t count = 0;
};
using Window = std::pair<double, double>;  // begin, end; ascending

struct Core {
  bool performance = false;
  double speed = 0;
};
// The workers of the i7-1355U: CPU 0, 6, 7, 10, 11 (platform.md 2.2, 2.4).
inline const std::vector<Core> kLaptop = {
    {true, 2.1}, {false, 1.5}, {false, 1.5}, {false, 1.5}, {false, 1.5}};

// The submitting thread shares the CPU of worker 0 and never has to wake it.
class ReferencePool {
 public:
  explicit ReferencePool(const std::vector<Core>& cores) : workers_(cores.size()) {
    for (size_t i = 0; i < cores.size(); ++i) {
      workers_[i].core = cores[i];
    }
  }

  void set_ratio(size_t worker, double ratio) { workers_[worker].ratio = ratio; }
  void set_calendar(size_t worker, std::vector<Window> busy) {
    workers_[worker].busy = std::move(busy);
  }

  std::vector<double> estimate(double now, const std::vector<Group>& groups, bool from_idle) const {
    std::vector<double> ends = queue_ends(now, from_idle);
    std::vector<double> result;
    for (const Group& group : groups) {
      double last = now;
      for (int i = 0; i < group.count; ++i) {
        last = std::max(last, assign(now, std::max(now, group.ready), group.p, group.e, ends));
      }
      result.push_back(last);
    }
    return result;
  }

  bool submit(double now, const std::vector<Job>& jobs) {
    std::vector<double> ends = queue_ends(now, false);
    for (const Job& job : jobs) {
      size_t worker = 0;
      const double finish = assign(now, now, job.p, job.e, ends, &worker);
      workers_[worker].queue.push_back({job, finish});
    }
    for (size_t i = 0; i < workers_.size(); ++i) {
      workers_[i].queue_end = ends[i];
    }
    return true;
  }

  double submit_and_get_end(double now, const std::vector<Job>& jobs) {
    double last = now;
    std::vector<double> ends = queue_ends(now, false);
    for (const Job& job : jobs) {
      last = std::max(last, assign(now, now, job.p, job.e, ends));
    }
    submit(now, jobs);
    return last;
  }

  // The worker did its jobs as assigned, without stealing, and went to sleep after the last one.
  void run_until(size_t self, double now) {
    Worker& worker = workers_[self];
    while (!worker.queue.empty() && worker.queue.front().finish <= now) {
      worker.asleep = worker.queue.front().finish < now;
      worker.queue.erase(worker.queue.begin());
    }
    worker.idle = worker.queue.empty();
    worker.asleep = worker.asleep && worker.idle;
  }

  // The worker looks for its next job.
  std::optional<uint32_t> take(size_t self, double now) {
    Worker& worker = workers_[self];
    worker.asleep = false;
    worker.idle = false;
    const auto run = [&](Worker& owner, size_t position) {
      const uint32_t id = owner.queue[position].job.id;
      owner.queue.erase(owner.queue.begin() + static_cast<std::ptrdiff_t>(position));
      steals_ += &owner == &worker ? 0 : 1;
      return id;
    };
    const auto fits_nowhere = [&](const Job& job) {
      return std::none_of(workers_.begin(), workers_.end(),
                          [&](const Worker& any) { return fits(any, job, now); });
    };

    // Step 1: first jobs of the others that their owners cannot end in time, then the own one.
    Worker* urgent = nullptr;
    for (Worker& other : workers_) {
      if (&other == &worker || other.queue.empty()) {
        continue;
      }
      const Job& first = other.queue.front().job;
      const bool lost_there = !fits(other, first, now);
      if (lost_there && (fits(worker, first, now) || fits_nowhere(first)) &&
          (urgent == nullptr || first.deadline < urgent->queue.front().job.deadline)) {
        urgent = &other;
      }
    }
    if (urgent != nullptr) {
      return run(*urgent, 0);
    }
    if (!worker.queue.empty()) {
      const Job& first = worker.queue.front().job;
      if (fits(worker, first, now) || fits_nowhere(first)) {
        return run(worker, 0);
      }
    }

    // Step 2: last jobs of the others.
    Worker* victim = nullptr;
    for (Worker& other : workers_) {
      if (&other == &worker || other.queue.empty()) {
        continue;
      }
      const Queued& last = other.queue.back();
      const double here = duration(worker, last.job.p, last.job.e);
      const double there = duration(other, last.job.p, last.job.e);
      const bool earlier = now + here < std::max(last.finish, now + there);
      const bool owner_is_late = now + there >= last.finish + kWakeUp;
      if (fits(worker, last.job, now) && (earlier || (owner_is_late && here <= 1.25 * there)) &&
          (victim == nullptr || last.finish > victim->queue.back().finish)) {
        victim = &other;
      }
    }
    if (victim != nullptr) {
      return run(*victim, victim->queue.size() - 1);
    }
    worker.idle = true;
    return std::nullopt;
  }

  size_t pending() const {
    size_t count = 0;
    for (const Worker& worker : workers_) {
      count += worker.queue.size();
    }
    return count;
  }
  void fall_asleep(size_t worker) { workers_[worker].asleep = true; }
  size_t steals() const { return steals_; }

 private:
  static constexpr double kWakeUp = 37, kTiny = 1e-6;

  struct Queued {
    Job job;
    double finish;
  };
  struct Worker {
    Core core;
    double ratio = 1;
    std::vector<Window> busy;
    std::vector<Queued> queue;
    double queue_end = 0;
    bool idle = true;  // found nothing when it looked last
    bool asleep = true;
  };

  static double duration(const Worker& worker, double p, double e) {
    return (worker.core.performance ? p : e) * worker.ratio / worker.core.speed;
  }
  static bool fits(const Worker& worker, const Job& job, double now) {
    return now + duration(worker, job.min_p, job.min_e) <= job.deadline;
  }

  std::vector<double> queue_ends(double now, bool from_idle) const {
    std::vector<double> ends;
    for (const Worker& worker : workers_) {
      const bool nothing_to_do = worker.idle && worker.queue.empty();
      ends.push_back(from_idle || nothing_to_do ? now : worker.queue_end);
    }
    return ends;
  }

  static double leave_windows(const std::vector<Window>& busy, double time) {
    for (const auto& [begin, end] : busy) {
      time = time >= begin && time < end ? end : time;
    }
    return time;
  }

  // Walks through the time in steps of at most 1 us.
  static double walk(const std::vector<Window>& busy, double time, double left) {
    time = leave_windows(busy, time);
    while (left > kTiny) {
      double step = std::min(1.0, left);
      for (const auto& [begin, end] : busy) {
        step = time < begin ? std::min(step, begin - time) : step;
      }
      time += step;
      left -= step;
      time = left > kTiny ? leave_windows(busy, time) : time;
    }
    return time;
  }

  double assign(double now, double ready, double p, double e, std::vector<double>& ends,
                size_t* chosen = nullptr) const {
    size_t best = 0;
    double best_end = std::numeric_limits<double>::infinity();
    for (size_t i = 0; i < workers_.size(); ++i) {
      bool sleeps = workers_[i].asleep;
      if (ready > now) {
        sleeps = ends[i] < ready;
      }
      const double start = std::max(ends[i], ready + (sleeps && i != 0 ? kWakeUp : 0));
      const double end = walk(workers_[i].busy, start, duration(workers_[i], p, e));
      if (end < best_end - kTiny) {
        best = i;
        best_end = end;
      }
    }
    ends[best] = best_end;
    if (chosen != nullptr) {
      *chosen = best;
    }
    return best_end;
  }

  std::vector<Worker> workers_;
  size_t steals_ = 0;
};

// The production code: PoolCore on a clock that the test sets.
class CorePool {
 public:
  explicit CorePool(const std::vector<Core>& cores)
      : clock_(std::make_unique<SlotClock>(SlotClock::Mode::stepped, 1'000'000'000, 500'000, 0)) {
    // The number of a worker's CPU only matters where it is that of the submitting thread.
    GSTACK_ASSERT(sched_getaffinity(0, sizeof(affinity_), &affinity_) == 0);
    const int here = sched_getcpu();
    cpu_set_t one;
    CPU_ZERO(&one);
    CPU_SET(static_cast<size_t>(here), &one);
    GSTACK_ASSERT(sched_setaffinity(0, sizeof(one), &one) == 0);
    std::vector<WorkerSpec> specs;
    for (size_t i = 0; i < cores.size(); ++i) {
      specs.push_back({static_cast<uint8_t>(i == 0 ? static_cast<size_t>(here) : 240 + i),
                       cores[i].performance ? CoreClass::P : CoreClass::E,
                       static_cast<uint32_t>(std::lround(cores[i].speed * 1e6))});
    }
    core_ = std::make_unique<detail::PoolCore>(specs, *clock_);
  }
  CorePool(const CorePool&) = delete;
  CorePool& operator=(const CorePool&) = delete;
  ~CorePool() { sched_setaffinity(0, sizeof(affinity_), &affinity_); }

  void set_ratio(size_t worker, double ratio) {
    core_->report_ratio(worker, static_cast<uint32_t>(std::lround(ratio * 65536)));
  }
  void set_calendar(size_t worker, const std::vector<Window>& busy) {
    std::vector<BusyWindow> windows;
    windows.reserve(busy.size());
    for (const auto& [begin, end] : busy) {
      windows.push_back({ns(begin), ns(end)});
    }
    const rt::RtScope scope;
    core_->set_calendar(worker, windows);
  }

  std::vector<double> estimate(double now, const std::vector<Group>& groups, bool from_idle) const {
    set_time(now);
    std::vector<PoolGroup> in;
    in.reserve(groups.size());
    for (const Group& group : groups) {
      in.push_back({ns(group.ready), cycles(group.p), cycles(group.e), group.count});
    }
    std::vector<uint64_t> out(groups.size());
    {
      const rt::RtScope scope;
      core_->estimate(in, out, from_idle);
    }
    std::vector<double> result;
    result.reserve(out.size());
    for (const uint64_t end : out) {
      result.push_back(static_cast<double>(end) / 1000);
    }
    return result;
  }

  bool submit(double now, const std::vector<Job>& jobs) {
    set_time(now);
    std::vector<PoolTask> tasks;
    tasks.reserve(jobs.size());
    for (const Job& job : jobs) {
      tasks.push_back({.fn = [this, id = job.id](uint32_t) noexcept { taken_ = id; },
                       .cycles_p = cycles(job.p),
                       .cycles_e = cycles(job.e),
                       .min_cycles_p = cycles(job.min_p),
                       .min_cycles_e = cycles(job.min_e),
                       .deadline_ns = ns(job.deadline)});
    }
    const rt::RtScope scope;
    return core_->submit(tasks);
  }

  std::optional<uint32_t> take(size_t worker, double now) {
    set_time(now);
    const rt::RtScope scope;
    Task task;
    if (!core_->next_task(worker, task)) {
      return std::nullopt;
    }
    task(static_cast<uint32_t>(worker));
    return taken_;
  }

  size_t pending() const { return core_->pending(); }
  void fall_asleep(size_t worker) { core_->fall_asleep(worker); }
  size_t steals() const {
    size_t count = 0;
    for (size_t i = 0; i < core_->size(); ++i) {
      count += core_->steals(i);
    }
    return count;
  }

 private:
  static uint64_t ns(double us) { return static_cast<uint64_t>(std::llround(us * 1000)); }
  static uint32_t cycles(double thousand) {
    return static_cast<uint32_t>(std::llround(thousand * 1000));
  }
  void set_time(double now) const { clock_->observe(static_cast<SampleTime>(ns(now))); }

  cpu_set_t affinity_{};
  std::unique_ptr<SlotClock> clock_;  // 1 GHz: one sample is one ns
  std::unique_ptr<detail::PoolCore> core_;
  uint32_t taken_ = 0;
};

// Both at once; a different decision is reported with its time.
class CheckedPool {
 public:
  explicit CheckedPool(const std::vector<Core>& cores) : reference_(cores), core_(cores) {}

  void set_ratio(size_t worker, double ratio) {
    reference_.set_ratio(worker, ratio);
    core_.set_ratio(worker, ratio);
  }
  void set_calendar(size_t worker, const std::vector<Window>& busy) {
    reference_.set_calendar(worker, busy);
    core_.set_calendar(worker, busy);
  }
  std::vector<double> estimate(double now, const std::vector<Group>& groups, bool from_idle) const {
    std::vector<double> expected = reference_.estimate(now, groups, from_idle);
    const std::vector<double> actual = core_.estimate(now, groups, from_idle);
    for (size_t g = 0; g < groups.size(); ++g) {
      EXPECT_NEAR(actual[g], expected[g], kRounding) << "group " << g << " at " << now;
    }
    return expected;
  }
  bool submit(double now, const std::vector<Job>& jobs) {
    const bool expected = reference_.submit(now, jobs);
    EXPECT_EQ(core_.submit(now, jobs), expected) << "at " << now;
    return expected;
  }
  std::optional<uint32_t> take(size_t worker, double now) {
    const std::optional<uint32_t> expected = reference_.take(worker, now);
    EXPECT_EQ(core_.take(worker, now), expected) << "worker " << worker << " at " << now;
    return expected;
  }
  size_t pending() const {
    EXPECT_EQ(core_.pending(), reference_.pending());
    return reference_.pending();
  }
  void fall_asleep(size_t worker) {
    reference_.fall_asleep(worker);
    core_.fall_asleep(worker);
  }
  size_t steals() const {
    EXPECT_EQ(core_.steals(), reference_.steals());
    return reference_.steals();
  }

 private:
  // The production code counts whole ns and whole cycles.
  static constexpr double kRounding = 0.05;

  ReferencePool reference_;
  CorePool core_;
};

}  // namespace gstack::test
