#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "common/buffer/notifier.h"
#include "common/buffer/spsc_ring.h"
#include "common/exec/task.h"
#include "common/rt/rt_path.h"

namespace gstack {

// Takes tasks and runs each of them exactly once (platform.md 4.3).
class Executor {
 public:
  virtual ~Executor() = default;
  // producer: number of the caller among the threads that use this executor; 0 where only one may.
  // false: no room, the task was not taken.
  [[nodiscard]] GSTACK_RT virtual bool execute(Task task, uint32_t producer) noexcept = 0;
};

// Runs the tasks of several producer threads in one consumer thread. There is one ring per
// producer, so no two threads ever write to the same one; the tasks of a producer keep their order.
// A task may run before the execute() that brought it has returned: the producers must have ended
// before the executor and its Notifier do.
class SerialExecutor final : public Executor {
 public:
  static constexpr size_t kMaxProducers = 8, kDepth = 64;

  // wake: the Notifier the consumer sleeps on. It must outlive the executor.
  SerialExecutor(uint32_t producers, Notifier& wake) noexcept;

  [[nodiscard]] GSTACK_RT bool execute(Task task, uint32_t producer) noexcept override;

  // Consumer only. Runs what each ring holds when its turn comes, and returns the number of tasks.
  // Later arrivals wait for the next call, so a busy producer cannot hold the consumer here.
  GSTACK_RT size_t run_pending() noexcept;

 private:
  std::array<SpscRing<Task, kDepth>, kMaxProducers> rings_;
  const uint32_t producers_;
  Notifier& wake_;
};

// Runs the task at once in the caller, with the producer number as worker.
class InlineExecutor final : public Executor {
 public:
  [[nodiscard]] GSTACK_RT bool execute(Task task, uint32_t producer) noexcept override {
    task(producer);
    return true;
  }
};

}  // namespace gstack
