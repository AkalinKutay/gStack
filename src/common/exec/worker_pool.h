#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>

#include "common/exec/executor.h"
#include "common/exec/task.h"
#include "common/result.h"
#include "common/rt/rt_path.h"
#include "common/rt/thread.h"
#include "common/time/slot_clock.h"

namespace gstack {

enum class CoreClass : uint8_t { P, E };

struct WorkerSpec {  // from the thread plan; machines with one kind of core only have P
  uint8_t cpu;
  CoreClass core;
  uint32_t khz;  // fixed frequency
};

struct BusyWindow {  // work of higher priority on the CPU of a worker, CLOCK_MONOTONIC
  uint64_t begin_ns, end_ns;
};

struct PoolTask {  // without a cost and a deadline unless they are given
  Task fn;         // gets the number of the worker
  // The whole task: decides about assignment and stealing.
  uint32_t cycles_p = 0, cycles_e = 0;
  // The least that a task which can stop early needs: decides whether it fits.
  uint32_t min_cycles_p = 0, min_cycles_e = 0;
  uint64_t deadline_ns = UINT64_MAX;
};

struct PoolGroup {  // tasks of equal cost that are not submitted yet
  uint64_t ready_ns;
  uint32_t cycles_p, cycles_e;
  uint16_t count;
};

// Runs tasks of known cost on several cores of unequal speed (platform.md 4.3, phy.md 5.4). Every
// task goes to the worker that is expected to finish it first; workers without work steal from the
// others.
//
// A pool without workers belongs to the stepped mode: submit() runs the tasks in the caller.
class WorkerPool final : public Executor {
 public:
  static constexpr size_t kMaxWorkers = 8, kQueueDepth = 128, kMaxWindows = 32;

  // Worker i of the tasks runs as threads[i] on workers[i]. clock must outlive the pool.
  static Result<std::unique_ptr<WorkerPool>> create(std::span<const WorkerSpec> workers,
                                                    std::span<const rt::ThreadSpec> threads,
                                                    const SlotClock& clock);
  WorkerPool(const WorkerPool&) = delete;
  WorkerPool& operator=(const WorkerPool&) = delete;
  // Runs what has been submitted, then ends the workers. Destroy the pool before the executors and
  // Notifiers that its tasks use.
  ~WorkerPool() override;

  // --- The submitting thread, always the same one ---

  // When the worker cannot run: ascending, at most kMaxWindows. Replaces the previous list.
  GSTACK_RT void set_calendar(size_t worker, std::span<const BusyWindow> windows) noexcept;

  // When would the last task of each group end if the groups were assigned in this order? Assigns
  // nothing. from_idle: as if no worker had anything to do now.
  GSTACK_RT void estimate(std::span<const PoolGroup> groups, std::span<uint64_t> finish_ns,
                          bool from_idle) const noexcept;

  // All tasks or none; false: a queue is full.
  [[nodiscard]] GSTACK_RT bool submit(std::span<const PoolTask> tasks) noexcept;

  // A task without a cost, for the worker that is free first. producer: 0, there is only one.
  [[nodiscard]] GSTACK_RT bool execute(Task task, uint32_t producer) noexcept override;

  // --- Worker `worker` itself ---

  // Measured cycles relative to the given ones, 65536 = 1; phy.md 5.4 has the rule for updates.
  GSTACK_RT void report_ratio(size_t worker, uint32_t ratio_q16) noexcept;

  // --- Any thread ---

  // Tasks that the worker has taken from the queues of others: the metric pool_steals.
  [[nodiscard]] uint64_t steals(size_t worker) const noexcept;

 private:
  struct Workers;

  WorkerPool(const SlotClock& clock, std::unique_ptr<Workers> workers) noexcept;

  const SlotClock& clock_;
  std::unique_ptr<Workers> workers_;  // nullptr: no workers
};

}  // namespace gstack
