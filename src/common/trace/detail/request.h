#pragma once

#include <atomic>
#include <cstdint>

#include "common/rt/rt_path.h"

namespace gstack::trace::detail {

// Hands one request for a dump from any thread to the trace thread. The first post() claims the
// slot with its time and then publishes the reason; the trace thread opens the slot with clear().
//
// Sync: common/buffer/detail/sync.h. The tests explore this source under a weak memory model.
template <class Sync>
class Request {
 public:
  // false: another request is waiting. ticks is not 0.
  GSTACK_RT bool post(const char* reason, uint64_t ticks) noexcept {
    uint64_t found = 0;
    // acquire: pairs with clear(), whose nullptr must not come after the new reason.
    while (!ticks_.compare_exchange_weak(found, ticks, std::memory_order_acquire,
                                         std::memory_order_relaxed)) {
      if (found != 0) {
        return false;
      }
    }
    // release: whoever sees the reason also sees the time and what the caller did before.
    reason_.store(reason, std::memory_order_release);
    return true;
  }

  // Trace thread only. nullptr: no request.
  const char* reason() const noexcept { return reason_.load(std::memory_order_acquire); }
  // relaxed: called after reason(), which orders it.
  uint64_t ticks() const noexcept { return ticks_.load(std::memory_order_relaxed); }
  void clear() noexcept {
    reason_.store(nullptr, std::memory_order_relaxed);
    ticks_.store(0, std::memory_order_release);
  }

 private:
  typename Sync::template Atomic<uint64_t> ticks_{0};
  typename Sync::template Atomic<const char*> reason_{nullptr};
};

}  // namespace gstack::trace::detail
