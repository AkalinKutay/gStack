#include "common/time/timer_wheel.h"

#include <algorithm>
#include <bit>
#include <limits>

#include "common/types.h"

namespace gstack {

// A timer sits on the level of the highest 6-bit digit in which its expiry tick differs from
// cursor_. Every timer of a level therefore expires before every timer of the levels above it, and
// slots of a level are ordered by time without wrapping around.

TimerWheel::TimerWheel(uint32_t max_timers, int64_t tick_ns, int64_t start_ns)
    : timers_(max_timers), tick_ns_(tick_ns), start_ns_(start_ns), now_ns_(start_ns) {
  GSTACK_ASSERT(max_timers < kNone);
  GSTACK_ASSERT(tick_ns > 0);
  for (uint32_t i = max_timers; i > 0; --i) {
    timers_[i - 1].next = free_;
    free_ = i - 1;
  }
}

TimerWheel::Handle TimerWheel::start(int64_t delay_ns, Callback callback, void* ctx,
                                     uint32_t arg) noexcept {
  if (free_ == kNone) return {};
  const uint32_t index = free_;
  Timer& timer = timers_[index];
  free_ = timer.next;

  // Both terms are below 2^63, so the unsigned sum cannot wrap.
  const uint64_t elapsed_ns = static_cast<uint64_t>(now_ns_) - static_cast<uint64_t>(start_ns_);
  const uint64_t expiry_ns = elapsed_ns + static_cast<uint64_t>(std::max<int64_t>(delay_ns, 0));
  const uint64_t tick_ns = static_cast<uint64_t>(tick_ns_);
  const uint64_t expiry_tick = expiry_ns / tick_ns + (expiry_ns % tick_ns != 0 ? 1 : 0);

  timer.expiry_tick = std::max(expiry_tick, now_tick_ + 1);
  timer.callback = callback;
  timer.ctx = ctx;
  timer.arg = arg;
  place(index);
  return {index, timer.generation};
}

bool TimerWheel::cancel(Handle handle) noexcept {
  if (handle.index >= timers_.size()) return false;
  const Timer& timer = timers_[handle.index];
  if (timer.generation != handle.generation || timer.list == kNone) return false;
  unlink(handle.index);
  release(handle.index);
  return true;
}

void TimerWheel::advance(int64_t now_ns) noexcept {
  GSTACK_ASSERT(!advancing_);
  if (now_ns <= now_ns_) return;
  advancing_ = true;
  now_ns_ = now_ns;
  now_tick_ = (static_cast<uint64_t>(now_ns) - static_cast<uint64_t>(start_ns_)) /
              static_cast<uint64_t>(tick_ns_);
  for (Event event = next_event(); event.list != kNone && event.tick <= now_tick_;
       event = next_event()) {
    cursor_ = event.tick;
    if (event.list < kSlots) {
      expire(event.list);
    } else {
      cascade(event.list);
    }
  }
  cursor_ = now_tick_;
  advancing_ = false;
}

int64_t TimerWheel::next_expiry_ns() const noexcept {
  constexpr int64_t kNever = std::numeric_limits<int64_t>::max();
  Event event = next_event();
  if (event.list == kNone) return kNever;
  if (event.list >= kSlots) {
    event.tick = std::numeric_limits<uint64_t>::max();
    for (uint32_t i = lists_[event.list].head; i != kNone; i = timers_[i].next) {
      event.tick = std::min(event.tick, timers_[i].expiry_tick);
    }
  }
  const uint64_t tick_ns = static_cast<uint64_t>(tick_ns_);
  const uint64_t start_ns = static_cast<uint64_t>(start_ns_);
  if (event.tick > (static_cast<uint64_t>(kNever) - start_ns) / tick_ns) return kNever;
  return static_cast<int64_t>(start_ns + event.tick * tick_ns);
}

// The first tick at which a slot has to be handled: an expiry on level 0, a cascade above it.
TimerWheel::Event TimerWheel::next_event() const noexcept {
  for (uint32_t level = 0; level < kLevels; ++level) {
    if (occupied_[level] == 0) continue;
    const uint32_t slot = static_cast<uint32_t>(std::countr_zero(occupied_[level]));
    const uint32_t shift = level * kSlotBits;
    const uint64_t block = cursor_ >> (shift + kSlotBits) << (shift + kSlotBits);
    return {block | uint64_t{slot} << shift, level * kSlots + slot};
  }
  if (lists_[kFarList].head != kNone) return {((cursor_ >> kSpanBits) + 1) << kSpanBits, kFarList};
  return {std::numeric_limits<uint64_t>::max(), kNone};
}

void TimerWheel::place(uint32_t index) noexcept {
  Timer& timer = timers_[index];
  const uint64_t differing = timer.expiry_tick ^ cursor_;
  const uint32_t level =
      differing == 0 ? 0 : (static_cast<uint32_t>(std::bit_width(differing)) - 1) / kSlotBits;
  uint32_t list = kFarList;
  if (level < kLevels) {
    const uint32_t slot =
        static_cast<uint32_t>(timer.expiry_tick >> (level * kSlotBits)) & (kSlots - 1);
    occupied_[level] |= uint64_t{1} << slot;
    list = level * kSlots + slot;
  }
  // Appending keeps equal ticks in start order: a slot is cascaded before new timers can enter it.
  List& target = lists_[list];
  timer.list = list;
  timer.prev = target.tail;
  timer.next = kNone;
  (target.tail == kNone ? target.head : timers_[target.tail].next) = index;
  target.tail = index;
}

void TimerWheel::unlink(uint32_t index) noexcept {
  Timer& timer = timers_[index];
  List& list = lists_[timer.list];
  (timer.prev == kNone ? list.head : timers_[timer.prev].next) = timer.next;
  (timer.next == kNone ? list.tail : timers_[timer.next].prev) = timer.prev;
  if (list.head == kNone && timer.list != kFarList) {
    occupied_[timer.list / kSlots] &= ~(uint64_t{1} << (timer.list % kSlots));
  }
}

void TimerWheel::release(uint32_t index) noexcept {
  Timer& timer = timers_[index];
  timer.generation = detail::next_generation(timer.generation);
  timer.list = kNone;
  timer.next = free_;
  free_ = index;
}

void TimerWheel::expire(uint32_t list) noexcept {
  // Reads the head again each time: a callback may cancel timers of this list.
  while (lists_[list].head != kNone) {
    const uint32_t index = lists_[list].head;
    const Timer timer = timers_[index];
    unlink(index);
    release(index);
    timer.callback(timer.ctx, timer.arg);
  }
}

void TimerWheel::cascade(uint32_t list) noexcept {
  uint32_t index = lists_[list].head;
  lists_[list] = {};
  if (list != kFarList) {
    occupied_[list / kSlots] &= ~(uint64_t{1} << (list % kSlots));
  } else {
    // Go straight to the span of the first expiry, so that a long gap costs one pass, not one per
    // span.
    uint64_t first = now_tick_;
    for (uint32_t i = index; i != kNone; i = timers_[i].next) {
      first = std::min(first, timers_[i].expiry_tick);
    }
    cursor_ = first >> kSpanBits << kSpanBits;
  }
  while (index != kNone) {
    const uint32_t next = timers_[index].next;
    place(index);
    index = next;
  }
}

}  // namespace gstack
