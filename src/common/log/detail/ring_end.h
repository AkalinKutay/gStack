#pragma once

#include <atomic>
#include <cstddef>

namespace gstack::log::detail {

// Tells the reader of a ring that the thread writing to it has ended.
//
// Sync: common/buffer/detail/sync.h. The tests explore this source under a weak memory model.
template <class Sync>
class RingEnd {
 public:
  // The writer, after its last push.
  void set() noexcept {
    // release: whoever sees the end also sees the last push.
    ended_.store(true, std::memory_order_release);
  }

  // The reader. Passes what is in the ring to take(value). true: nothing will follow.
  template <class T, class Ring, class Take>
  bool drain(Ring& ring, Take&& take) const {
    // Before the ring: what is pushed after a look at the ring would be lost with it.
    // acquire: see set().
    const bool ended = ended_.load(std::memory_order_acquire);
    // No more than there is now: a thread that never stops writing must not hold up the others.
    for (size_t n = ring.size(); n > 0; --n) {
      T value{};
      if (ring.try_pop(value)) {
        take(value);
      }
    }
    return ended;
  }

 private:
  typename Sync::template Atomic<bool> ended_{false};
};

}  // namespace gstack::log::detail
