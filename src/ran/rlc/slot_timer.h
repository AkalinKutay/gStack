#pragma once

#include <cstdint>

#include "common/rt/rt_path.h"
#include "common/time/slot_point.h"

namespace gstack::ran::rlc {

inline constexpr int32_t kSlotsPerMs = kSlotsPerFrame / 10;

// A timer of TS 38.322 V17.4.0 7.3, in slots. MAC may give pull_pdu() the slot on the air and
// tick() the present one: an expiry before its start does not happen. The entity looks at a running
// timer in every tick, long before slot_distance() changes its sign.
class SlotTimer {
 public:
  GSTACK_RT void start(SlotPoint now, uint16_t ms) noexcept {
    expiry_ = now + ms * kSlotsPerMs;
    running_ = true;
  }
  GSTACK_RT void stop() noexcept { running_ = false; }
  // Until expired() has seen the end.
  GSTACK_RT bool running() const noexcept { return running_; }
  GSTACK_RT bool running(SlotPoint now) const noexcept {
    return running_ && slot_distance(expiry_, now) > 0;
  }
  // True once: the timer has run out and is stopped now.
  GSTACK_RT bool expired(SlotPoint now) noexcept {
    if (!running_ || running(now)) {
      return false;
    }
    running_ = false;
    return true;
  }

 private:
  SlotPoint expiry_{};
  bool running_ = false;
};

}  // namespace gstack::ran::rlc
