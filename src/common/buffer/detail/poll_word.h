#pragma once

#include <atomic>
#include <cstdint>

#include "common/types.h"

namespace gstack::detail {

// Protocol of FdNotifier: that of EventWord (event_word.h) with a consumer that sleeps in
// epoll_wait instead of a futex. The upper half of the word counts notifications, the lower half
// says whether the consumer is armed, that is between its last look at the count and the end of
// epoll_wait. The modification order of the one word decides every race:
//   notify() before arm(): arm() returns the news, the consumer does not sleep.
//   notify() after arm(): notify() reads an armed consumer and signals; the descriptor stays
//   readable until disarm(), so the signal may also come before epoll_wait.
//
// Only the consumer disarms. If the notifier did it before its system call and were preempted in
// between, later notifications would not signal, and the consumer would sleep until the preempted,
// possibly low-priority, notifier runs again.
//
// Sync::Signal has raise(), which makes the descriptor readable, and drain(), which ends that.
template <class Sync>
class PollWord {
 public:
  using Signal = typename Sync::Signal;

  uint32_t prepare() const noexcept {
    // acquire: pairs with notify(); rings written before a counted notification are visible now.
    return count(word_.load(std::memory_order_acquire));
  }

  void notify(Signal& signal) noexcept {
    // release: publishes the caller's ring writes with the new count. The count may wrap.
    const uint64_t before = word_.fetch_add(kNotification, std::memory_order_release);
    if (static_cast<uint32_t>(before) != 0) [[unlikely]] {
      signal.raise();
    }
  }

  // false: a notification newer than `seen` exists; the consumer must not sleep.
  [[nodiscard]] bool arm(uint32_t seen) noexcept {
    // acquire: after `false` the caller may drain its rings without calling prepare() again.
    const uint64_t before = word_.fetch_add(kArmed, std::memory_order_acquire);
    GSTACK_ASSERT(static_cast<uint32_t>(before) == 0 && "one consumer, armed once");
    return count(before) == seen;
  }

  void disarm(Signal& signal) noexcept {
    // acquire: the caller may drain its rings without calling prepare() again.
    const uint64_t before = word_.fetch_sub(kArmed, std::memory_order_acquire);
    GSTACK_ASSERT(static_cast<uint32_t>(before) == kArmed && "disarm() without arm()");
    // Last, so that only a notifier preempted before its system call can still signal afterwards.
    // The consumer then wakes once without news.
    signal.drain();
  }

 private:
  static constexpr uint64_t kArmed = 1;
  static constexpr uint64_t kNotification = uint64_t{1} << 32;

  static uint32_t count(uint64_t word) noexcept { return static_cast<uint32_t>(word >> 32); }

  typename Sync::template Atomic<uint64_t> word_{0};
};

}  // namespace gstack::detail
