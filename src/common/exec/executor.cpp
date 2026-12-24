#include "common/exec/executor.h"

#include "common/types.h"

namespace gstack {

SerialExecutor::SerialExecutor(uint32_t producers, Notifier& wake) noexcept
    : producers_(producers), wake_(wake) {
  GSTACK_ASSERT(producers >= 1 && producers <= kMaxProducers);
}

bool SerialExecutor::execute(Task task, uint32_t producer) noexcept {
  GSTACK_ASSERT(producer < producers_);
  if (!rings_[producer].try_push(task)) {
    return false;
  }
  wake_.notify();
  return true;
}

size_t SerialExecutor::run_pending() noexcept {
  size_t count = 0;
  for (uint32_t p = 0; p < producers_; ++p) {
    Task task;
    for (size_t left = rings_[p].size(); left > 0 && rings_[p].try_pop(task); --left) {
      task(p);
      ++count;
    }
  }
  return count;
}

}  // namespace gstack
