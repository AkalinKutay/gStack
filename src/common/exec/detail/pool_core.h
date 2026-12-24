#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>

#include "common/buffer/detail/sync.h"
#include "common/exec/detail/job_queue.h"
#include "common/exec/task.h"
#include "common/exec/worker_pool.h"
#include "common/rt/rt_path.h"
#include "common/time/slot_clock.h"
#include "common/types.h"

namespace gstack::detail {

// The decisions of WorkerPool: which worker gets a task and which task a worker takes next
// (phy.md 5.4). It has no threads and never waits, so tests drive it in virtual time.
class PoolCore {
 public:
  static constexpr size_t kMaxWorkers = WorkerPool::kMaxWorkers;

  PoolCore(std::span<const WorkerSpec> workers, const SlotClock& clock) noexcept;

  // --- Submitting thread ---

  GSTACK_RT void set_calendar(size_t worker, std::span<const BusyWindow> windows) noexcept;
  GSTACK_RT void estimate(std::span<const PoolGroup> groups, std::span<uint64_t> finish_ns,
                          bool from_idle) const noexcept;
  [[nodiscard]] GSTACK_RT bool submit(std::span<const PoolTask> tasks) noexcept;

  // --- Worker ---

  // The next task to run, or false. The worker counts as busy until it finds nothing to do.
  [[nodiscard]] GSTACK_RT bool next_task(size_t worker, Task& task) noexcept;
  // Tasks that nobody has started. The worker must not sleep unless this is 0.
  GSTACK_RT uint32_t pending() const noexcept { return queues_.pending(); }
  // Between two calls of next_task: the worker is going to need a wake-up.
  GSTACK_RT void fall_asleep(size_t worker) noexcept;
  GSTACK_RT void report_ratio(size_t worker, uint32_t ratio_q16) noexcept;

  // --- Any thread ---

  size_t size() const noexcept { return size_; }
  uint64_t steals(size_t worker) const noexcept;

 private:
  class Assignment;

  struct Key {  // cycles: P in the lower half, E in the upper one
    uint64_t finish_ns, cycles, min_cycles, deadline_ns;
  };

  // Written by the worker, read by all; one line per worker.
  struct alignas(kCacheLine) Worker {
    std::atomic<double> ns_per_cycle{0};  // includes the measured ratio
    Presence<StdSync> presence;
    std::atomic<uint64_t> steals{0};
  };

  struct Calendar {
    std::array<BusyWindow, WorkerPool::kMaxWindows> windows;
    size_t size = 0;
  };

  uint64_t now_ns() const noexcept { return static_cast<uint64_t>(clock_.now_ns()); }
  uint64_t duration_ns(size_t worker, uint64_t cycles) const noexcept;
  bool fits(size_t worker, const Key& key, uint64_t now) const noexcept;
  bool fits_another(size_t worker, const Key& key, uint64_t now) const noexcept;
  bool worth_stealing(size_t worker, size_t owner, const Key& key, uint64_t now) const noexcept;
  void count_steal(size_t worker) noexcept;

  const SlotClock& clock_;
  const size_t size_;
  std::array<WorkerSpec, kMaxWorkers> specs_{};
  std::array<Worker, kMaxWorkers> workers_;
  JobQueues<StdSync, Key, Task, kMaxWorkers, WorkerPool::kQueueDepth> queues_;

  // Submitting thread only.
  std::array<uint64_t, kMaxWorkers> finish_ns_{};  // expected end of all work in the queue
  std::array<Calendar, kMaxWorkers> calendars_{};
};

}  // namespace gstack::detail
