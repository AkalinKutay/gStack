#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "common/rt/rt_path.h"

namespace gstack {

namespace detail {

constexpr uint32_t next_generation(uint32_t generation) noexcept {  // 0 marks an invalid handle
  return generation == UINT32_MAX ? 1 : generation + 1;
}

}  // namespace detail

// Hierarchical timer wheel for one thread: 4 levels of 64 slots; start, cancel and expiry are O(1)
// and allocate nothing (platform.md 4.10). It reads no clock itself: the owner feeds it from
// SlotClock::now_ns() or CLOCK_MONOTONIC.
//
// Delays count from the last advance(), so a thread that slept calls advance() before it handles
// events that start timers. A timer never fires early; it is at most one tick late plus the time
// until the next advance().
class TimerWheel {
 public:
  using Callback = void (*)(void* ctx, uint32_t arg) noexcept;
  struct Handle {
    uint32_t index = 0, generation = 0;  // generation 0: invalid
  };

  TimerWheel(uint32_t max_timers, int64_t tick_ns, int64_t start_ns);
  TimerWheel(const TimerWheel&) = delete;  // a handle is valid for one wheel only
  TimerWheel& operator=(const TimerWheel&) = delete;

  // An invalid handle means that max_timers are running. delay_ns <= 0 fires on the next tick, so
  // a callback that restarts itself cannot keep advance() busy.
  [[nodiscard]] GSTACK_RT Handle start(int64_t delay_ns, Callback callback, void* ctx,
                                       uint32_t arg) noexcept;

  GSTACK_RT bool cancel(Handle handle) noexcept;  // false: expired, cancelled or invalid

  // Calls the expired timers by expiry tick, equal ticks in start order. Callbacks may start and
  // cancel timers but not call advance().
  GSTACK_RT void advance(int64_t now_ns) noexcept;

  // The time at which advance() will fire the next timer; INT64_MAX: none. O(1) if that timer is
  // due in the current 64 ticks, otherwise linear in the timers that share its slot, in the worst
  // case all of them. For the owner that sets a timerfd or epoll timeout, not for the RT path.
  int64_t next_expiry_ns() const noexcept;

 private:
  static constexpr uint32_t kLevels = 4, kSlotBits = 6, kSlots = 1U << kSlotBits;
  static constexpr uint32_t kSpanBits = kLevels * kSlotBits;
  static constexpr uint32_t kFarList = kLevels * kSlots;  // beyond the span of the top level
  static constexpr uint32_t kNone = UINT32_MAX;

  struct Timer {
    uint64_t expiry_tick = 0;
    Callback callback = nullptr;
    void* ctx = nullptr;
    uint32_t arg = 0;
    uint32_t generation = 1;
    uint32_t prev = kNone, next = kNone;  // next also links the free timers
    uint32_t list = kNone;
  };
  struct List {
    uint32_t head = kNone, tail = kNone;
  };
  struct Event {
    uint64_t tick;
    uint32_t list;
  };

  Event next_event() const noexcept;
  void place(uint32_t index) noexcept;
  void unlink(uint32_t index) noexcept;
  void release(uint32_t index) noexcept;
  void expire(uint32_t list) noexcept;
  void cascade(uint32_t list) noexcept;

  std::vector<Timer> timers_;
  std::array<List, kFarList + 1> lists_{};
  std::array<uint64_t, kLevels> occupied_{};  // bit s: slot s of the level is not empty
  uint32_t free_ = kNone;
  bool advancing_ = false;
  const int64_t tick_ns_, start_ns_;
  int64_t now_ns_;
  uint64_t now_tick_ = 0;
  uint64_t cursor_ = 0;  // tick the slots are relative to; behind now_tick_ only inside advance()
};

}  // namespace gstack
