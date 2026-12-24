#pragma once

#include <atomic>
#include <cstdint>

#include "common/exec/executor.h"
#include "common/exec/task.h"
#include "common/rt/rt_path.h"
#include "common/types.h"

namespace gstack {

// Runs a task on another executor when n parts of a job are done (platform.md 4.3). May be armed
// again as soon as that task runs, or when none of the parts has been handed out.
class JoinCounter {
 public:
  GSTACK_RT void arm(uint32_t n, Executor& next, Task done) noexcept {
    GSTACK_ASSERT(n > 0);
    next_ = &next;
    done_ = done;
    // relaxed: the counter reaches the workers together with the parts, through their queue.
    left_.store(n, std::memory_order_relaxed);
  }

  // Once per part; worker: number of the caller among the producers of next. The job, this counter
  // included, may be gone when the call returns.
  GSTACK_RT void complete_one(uint32_t worker) noexcept {
    // release: what this part wrote is complete before the last one hands the job over.
    // acquire: the last one passes on the writes of all the others.
    const uint32_t before = left_.fetch_sub(1, std::memory_order_acq_rel);
    GSTACK_ASSERT(before != 0 && "more parts than armed");
    if (before == 1) {
      GSTACK_ASSERT(next_->execute(done_, worker) && "the executor is sized for every job");
    }
  }

 private:
  std::atomic<uint32_t> left_{0};
  Executor* next_ = nullptr;
  Task done_;
};

}  // namespace gstack
