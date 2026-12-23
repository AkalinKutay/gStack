#pragma once

#include <atomic>
#include <cstdint>

namespace gstack::detail {

// Protocol of Notifier. The upper half of the word counts notifications, the lower half the threads
// between the last look at the count and the end of their sleep. Both live in one atomic object, so
// its modification order alone decides every race between notify() and sleep(): no sequentially
// consistent operation is needed.
//   notify() before the registration: futex_wait finds the new count and does not sleep.
//   notify() after it: notify() reads a sleeper and wakes.
//
// Only the sleeper itself takes its registration back. If the notifier did it before its system
// call and were preempted in between, later notifications would find no sleeper, and the consumer
// would sleep until the preempted, possibly low-priority, notifier runs again.
//
// The futex is the upper half alone: waiters that come and go do not change it, so they cannot make
// each other's futex_wait fail and retry.
template <class Sync>
class EventWord {
 public:
  uint32_t prepare() const noexcept {
    // acquire: pairs with notify(); rings written before a counted notification are visible now.
    return count(word_.load(std::memory_order_acquire));
  }

  bool changed(uint32_t seen) const noexcept { return prepare() != seen; }

  void notify() noexcept {
    // release: publishes the caller's ring writes with the new count. The count may wrap.
    const uint64_t before = word_.fetch_add(kNotification, std::memory_order_release);
    if (static_cast<uint32_t>(before) != 0) [[unlikely]] {
      Sync::futex_wake_all(word_);
    }
  }

  // Returns once a notification newer than `seen` exists; false: the deadline passed first.
  bool sleep(uint32_t seen, const int64_t* deadline_ns) noexcept {
    // relaxed: the registration carries no data. Being a read-modify-write, it stands behind every
    // notification that did not see it, and the kernel then cannot read an older count.
    word_.fetch_add(kSleeper, std::memory_order_relaxed);
    while (Sync::futex_wait(word_, seen, deadline_ns) && !changed(seen)) {
      // A signal ended the system call early.
    }
    // The count is read by the operation that ends the registration: a notification that finds no
    // sleeper any more is a later one, and one that comes with the deadline is reported.
    // acquire: the caller may read what the notifier published without calling prepare() again.
    return count(word_.fetch_sub(kSleeper, std::memory_order_acquire)) != seen;
  }

 private:
  static constexpr uint64_t kSleeper = 1;
  static constexpr uint64_t kNotification = uint64_t{1} << 32;

  static uint32_t count(uint64_t word) noexcept { return static_cast<uint32_t>(word >> 32); }

  typename Sync::template Atomic<uint64_t> word_{0};
};

}  // namespace gstack::detail
