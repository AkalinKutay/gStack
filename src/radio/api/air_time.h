#pragma once

#include <atomic>
#include <cstdint>
#include <limits>

#include "common/time/slot_clock.h"
#include "common/time/slot_point.h"

namespace gstack::radio {

int64_t monotonic_ns() noexcept;  // CLOCK_MONOTONIC

// Realtime mode of the drivers without a device: ties the sample axis to CLOCK_MONOTONIC.
class AirTime {
 public:
  explicit AirTime(uint32_t sample_rate_hz) noexcept : ratio_(sample_rate_hz) {}

  // First sample of a stream that is to begin at `first`. The first call puts it 1 ms ahead and
  // fixes the axis for good. Later a `first` that is already over is replaced as a device would do:
  // by the next first + m * step that is at least 1 ms ahead.
  SampleTime begin(SampleTime first, uint32_t step) noexcept;

  // Host time at which sample t is on air; valid after the first begin().
  int64_t mono_at(SampleTime t) const noexcept {
    return zero_ns_.load(std::memory_order_acquire) + ratio_.to_ns(t);
  }

 private:
  static constexpr int64_t kUnset = std::numeric_limits<int64_t>::min();

  SampleRatio ratio_;
  std::atomic<int64_t> zero_ns_{kUnset};  // host time of sample 0
};

}  // namespace gstack::radio
