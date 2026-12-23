#pragma once

#include <cstdint>

#include "common/buffer/detail/event_word.h"
#include "common/buffer/detail/sync.h"
#include "common/rt/rt_path.h"
#include "common/types.h"

namespace gstack {

// Wakes the thread that serves one or more rings (platform.md 4.2). Any number of producers.
// Consumer: seen = prepare(); drain every ring; if there was no work, wait(seen).
class Notifier {
 public:
  explicit Notifier(uint32_t spin_us = 5) noexcept;  // 0: no polling, straight to the futex
  Notifier(const Notifier&) = delete;
  Notifier& operator=(const Notifier&) = delete;

  // Before the rings are drained.
  GSTACK_RT uint32_t prepare() const noexcept { return event_.prepare(); }
  // After the ring is written.
  GSTACK_RT void notify() noexcept { event_.notify(); }
  GSTACK_RT void wait(uint32_t seen) noexcept;
  // mono_ns: absolute CLOCK_MONOTONIC time. false: it passed without a notification.
  GSTACK_RT bool wait_until(uint32_t seen, int64_t mono_ns) noexcept;

 private:
  bool poll(uint32_t seen, int64_t duration_ns) const noexcept;

  // The constants share the line of the word: only a waiter reads them, and it reads the word too.
  // The alignment keeps neighbouring objects away.
  alignas(kCacheLine) detail::EventWord<detail::StdSync> event_;
  uint64_t ticks_per_us_;
  int64_t spin_ns_;
};

}  // namespace gstack
