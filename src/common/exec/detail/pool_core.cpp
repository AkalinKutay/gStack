#include "common/exec/detail/pool_core.h"

#include <sched.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <span>

namespace gstack::detail {
namespace {

// Time from the wake-up of a sleeping worker to its first instruction, p99.9 (platform.md 2.4).
// An owner that is later than this does not have its CPU.
constexpr uint64_t kWakeNs = 37'000;
constexpr uint32_t kRatioOne = 1U << 16;

constexpr uint64_t both_classes(uint32_t p, uint32_t e) noexcept { return uint64_t{e} << 32 | p; }

constexpr uint32_t cycles_of(CoreClass core, uint64_t both) noexcept {
  return static_cast<uint32_t>(core == CoreClass::P ? both : both >> 32);
}

// Rounded: 1500 cycles at 1.5 GHz are 1000 ns, not 999.
uint64_t to_ns(double ns_per_cycle, uint32_t cycles) noexcept {
  return static_cast<uint64_t>(std::nearbyint(ns_per_cycle * cycles));
}

}  // namespace

// Places tasks one after the other, each on the worker that finishes it first. submit() and
// estimate() share it, so that a plan and the assignment that follows cannot differ.
class PoolCore::Assignment {
 public:
  struct Place {
    size_t worker;
    uint64_t finish_ns;
  };

  Assignment(const PoolCore& pool, uint64_t now, bool from_idle) noexcept
      : now_(now), size_(pool.size_) {
    const int cpu = sched_getcpu();
    for (size_t i = 0; i < size_; ++i) {
      const Worker& worker = pool.workers_[i];
      Lane& lane = lanes_[i];
      lane.core = pool.specs_[i].core;
      // relaxed: a snapshot; a worker that reports a new speed right now costs some precision.
      lane.ns_per_cycle = worker.ns_per_cycle.load(std::memory_order_relaxed);
      // A worker may be without work before the expected end: it finished early, or others took it.
      const bool no_work = from_idle || worker.presence.has_no_work(pool.queues_, i);
      lane.free_ns = no_work ? now : pool.finish_ns_[i];
      // The CPU of the submitting thread is awake.
      const bool same_cpu = cpu == pool.specs_[i].cpu;
      lane.wake_now_ns = worker.presence.asleep() && !same_cpu ? kWakeNs : 0;
      lane.wake_later_ns = same_cpu ? 0 : kWakeNs;
      const Calendar& calendar = pool.calendars_[i];
      lane.window = calendar.windows.data();
      lane.windows_end = lane.window + calendar.size;
    }
  }

  // The tasks placed from now on have this cost and cannot start before ready_ns.
  void set_work(uint64_t ready_ns, uint32_t cycles_p, uint32_t cycles_e) noexcept {
    const uint64_t ready = std::max(ready_ns, now_);
    for (size_t i = 0; i < size_; ++i) {
      Lane& lane = lanes_[i];
      uint64_t wake = lane.wake_now_ns;
      if (ready > now_) {  // a worker without work until then has fallen asleep
        wake = lane.free_ns >= ready ? 0 : lane.wake_later_ns;
      }
      lane.cost_ns = to_ns(lane.ns_per_cycle, lane.core == CoreClass::P ? cycles_p : cycles_e);
      next_end_ns_[i] = finish(lane, std::max(lane.free_ns, ready + wake));
    }
  }

  Place place() noexcept {
    size_t best = 0;
    uint64_t end_ns = next_end_ns_[0];
    for (size_t i = 1; i < size_; ++i) {
      best = next_end_ns_[i] < end_ns ? i : best;
      end_ns = std::min(end_ns, next_end_ns_[i]);
    }
    Lane& lane = lanes_[best];
    lane.free_ns = end_ns;
    while (lane.window != lane.windows_end && lane.window->end_ns <= end_ns) {
      ++lane.window;
    }
    next_end_ns_[best] = finish(lane, end_ns);
    return {best, end_ns};
  }

  uint64_t free_ns(size_t worker) const noexcept { return lanes_[worker].free_ns; }

 private:
  struct Lane {                // one worker
    uint64_t free_ns;          // end of its work so far
    uint64_t cost_ns;          // of the next task
    const BusyWindow* window;  // those before it are over at free_ns
    const BusyWindow* windows_end;
    double ns_per_cycle;
    uint64_t wake_now_ns, wake_later_ns;
    CoreClass core;
  };

  // End of the next task if it starts at start_ns and stands still in the busy windows.
  static uint64_t finish(const Lane& lane, uint64_t start_ns) noexcept {
    uint64_t time = start_ns;
    uint64_t left = lane.cost_ns;
    for (const BusyWindow* window = lane.window; window != lane.windows_end; ++window) {
      if (window->begin_ns > time) {
        const uint64_t gap = window->begin_ns - time;
        if (left <= gap) {
          break;
        }
        left -= gap;
      }
      time = std::max(time, window->end_ns);
    }
    return time + left;
  }

  const uint64_t now_;
  const size_t size_;
  std::array<uint64_t, kMaxWorkers> next_end_ns_{};  // of the next task, if it went there
  std::array<Lane, kMaxWorkers> lanes_{};
};

PoolCore::PoolCore(std::span<const WorkerSpec> workers, const SlotClock& clock) noexcept
    : clock_(clock), size_(workers.size()) {
  GSTACK_ASSERT(size_ >= 1 && size_ <= kMaxWorkers);
  std::copy(workers.begin(), workers.end(), specs_.begin());
  for (size_t i = 0; i < size_; ++i) {
    report_ratio(i, kRatioOne);
  }
}

void PoolCore::set_calendar(size_t worker, std::span<const BusyWindow> windows) noexcept {
  GSTACK_ASSERT(worker < size_ && windows.size() <= WorkerPool::kMaxWindows);
  Calendar& calendar = calendars_[worker];
  std::copy(windows.begin(), windows.end(), calendar.windows.begin());
  calendar.size = windows.size();
}

void PoolCore::estimate(std::span<const PoolGroup> groups, std::span<uint64_t> finish_ns,
                        bool from_idle) const noexcept {
  GSTACK_ASSERT(finish_ns.size() >= groups.size());
  const uint64_t now = now_ns();
  Assignment assignment(*this, now, from_idle);
  for (size_t g = 0; g < groups.size(); ++g) {
    const PoolGroup& group = groups[g];
    assignment.set_work(group.ready_ns, group.cycles_p, group.cycles_e);
    uint64_t last = now;
    for (uint32_t i = 0; i < group.count; ++i) {
      last = std::max(last, assignment.place().finish_ns);
    }
    finish_ns[g] = last;
  }
}

bool PoolCore::submit(std::span<const PoolTask> tasks) noexcept {
  const uint64_t now = now_ns();
  Assignment assignment(*this, now, false);
  auto ends = queues_.ends();
  const PoolTask* previous = nullptr;
  for (const PoolTask& task : tasks) {
    if (previous == nullptr || task.cycles_p != previous->cycles_p ||
        task.cycles_e != previous->cycles_e) {
      assignment.set_work(now, task.cycles_p, task.cycles_e);
    }
    previous = &task;
    const auto [worker, finish_ns] = assignment.place();
    const Key key{.finish_ns = finish_ns,
                  .cycles = both_classes(task.cycles_p, task.cycles_e),
                  .min_cycles = both_classes(task.min_cycles_p, task.min_cycles_e),
                  .deadline_ns = task.deadline_ns};
    if (!queues_.write(worker, ends[worker], key, task.fn)) {
      return false;  // nothing is published yet
    }
    ++ends[worker];
  }
  queues_.publish(ends);
  for (size_t i = 0; i < size_; ++i) {
    finish_ns_[i] = assignment.free_ns(i);
  }
  return true;
}

bool PoolCore::next_task(size_t worker, Task& task) noexcept {
  using Queues = decltype(queues_);
  Presence<StdSync>& presence = workers_[worker].presence;
  const uint64_t now = now_ns();
  const auto agree = [&](bool yes) noexcept {
    if (yes) {
      presence.set_busy();
    }
    return yes;
  };
  // What fits elsewhere only stays for the others. If it fits nowhere, whoever comes first takes
  // it: every task runs once and reports its own failure.
  const auto suits = [&](const Key& key) noexcept {
    return fits(worker, key, now) || !fits_another(worker, key, now);
  };
  // First of all the tasks that their owners cannot end in time, the most urgent one.
  const bool rescued = queues_.template take_other<Queues::End::first>(
      worker,
      [&](size_t owner, const Key& key) noexcept {
        return agree(!fits(owner, key, now) && suits(key));
      },
      [](const Key& a, const Key& b) noexcept { return a.deadline_ns < b.deadline_ns; }, task);
  if (rescued) {
    count_steal(worker);
    return true;
  }
  const auto own = queues_.take_own(
      worker, [&](const Key& key) noexcept { return agree(suits(key)); }, task);
  if (own == Queues::Own::taken) {
    return true;
  }
  const bool stolen = queues_.template take_other<Queues::End::last>(
      worker,
      [&](size_t owner, const Key& key) noexcept {
        return agree(fits(worker, key, now) && worth_stealing(worker, owner, key, now));
      },
      [](const Key& a, const Key& b) noexcept { return a.finish_ns > b.finish_ns; }, task);
  if (stolen) {
    count_steal(worker);
    return true;
  }
  if (own == Queues::Own::empty) {
    presence.set_idle(queues_.head(worker), false);
  } else {
    presence.set_busy();
  }
  return false;
}

// Does the task end earlier here than with its owner? An owner that has missed the start of the
// task by more than a wake-up may stay away for long, so a slightly slower worker will do as well.
bool PoolCore::worth_stealing(size_t worker, size_t owner, const Key& key,
                              uint64_t now) const noexcept {
  const uint64_t here = duration_ns(worker, key.cycles);
  const uint64_t there = duration_ns(owner, key.cycles);
  const bool late = now + there >= key.finish_ns + kWakeNs;
  return now + here < std::max(key.finish_ns, now + there) || (late && 4 * here <= 5 * there);
}

void PoolCore::count_steal(size_t worker) noexcept {
  std::atomic<uint64_t>& steals = workers_[worker].steals;
  // relaxed: a counter with a single writer.
  steals.store(steals.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
}

void PoolCore::fall_asleep(size_t worker) noexcept {
  workers_[worker].presence.set_idle(queues_.head(worker), true);
}

void PoolCore::report_ratio(size_t worker, uint32_t ratio_q16) noexcept {
  GSTACK_ASSERT(worker < size_);
  const double ns_per_cycle = 1e6 / specs_[worker].khz * ratio_q16 / kRatioOne;
  // relaxed: a single value; decisions use the latest one they see.
  workers_[worker].ns_per_cycle.store(ns_per_cycle, std::memory_order_relaxed);
}

uint64_t PoolCore::steals(size_t worker) const noexcept {
  GSTACK_ASSERT(worker < size_);
  return workers_[worker].steals.load(std::memory_order_relaxed);
}

uint64_t PoolCore::duration_ns(size_t worker, uint64_t cycles) const noexcept {
  return to_ns(workers_[worker].ns_per_cycle.load(std::memory_order_relaxed),
               cycles_of(specs_[worker].core, cycles));
}

bool PoolCore::fits(size_t worker, const Key& key, uint64_t now) const noexcept {
  return now + duration_ns(worker, key.min_cycles) <= key.deadline_ns;
}

bool PoolCore::fits_another(size_t worker, const Key& key, uint64_t now) const noexcept {
  for (size_t i = 0; i < size_; ++i) {
    if (i != worker && fits(i, key, now)) {
      return true;
    }
  }
  return false;
}

}  // namespace gstack::detail
