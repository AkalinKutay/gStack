#pragma once

#include <chrono>

#include "common/time/timer_wheel.h"
#include "common/types.h"

namespace gstack::core::amf {

// One timer of the wheel; stops when its owner dies.
class Timer {
 public:
  explicit Timer(TimerWheel& wheel) noexcept : wheel_(wheel) {}
  ~Timer() { stop(); }
  Timer(const Timer&) = delete;
  Timer& operator=(const Timer&) = delete;

  // Restarts it. The wheel is made for all timers that the limits of the AMF allow.
  void start(std::chrono::nanoseconds delay, TimerWheel::Callback callback,
             void* context) noexcept {
    stop();
    handle_ = wheel_.start(delay.count(), callback, context, 0);
    GSTACK_ASSERT(handle_.generation != 0 && "the timer wheel is too small");
  }
  void stop() noexcept {
    wheel_.cancel(handle_);
    handle_ = {};
  }

 private:
  TimerWheel& wheel_;
  TimerWheel::Handle handle_;
};

}  // namespace gstack::core::amf
