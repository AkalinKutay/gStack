#pragma once

#include <array>
#include <atomic>
#include <cstdint>

#include "common/rt/rt_path.h"
#include "common/time/slot_point.h"
#include "common/types.h"

namespace gstack {

// Exact sample <-> nanosecond conversion. Both directions round down, also for negative values.
class SampleRatio {
 public:
  explicit SampleRatio(uint32_t sample_rate_hz) noexcept;
  GSTACK_RT int64_t to_ns(SampleTime samples) const noexcept;
  GSTACK_RT SampleTime to_samples(int64_t ns) const noexcept;

 private:
  int64_t ns_, samples_;  // ns_ / samples_ = 10^9 / fs in lowest terms
};

// Smallest offset of the last second. Delivery delays only ever make an offset larger, so the
// minimum is the one closest to the air time; the window lets it follow the drift of both clocks.
class OffsetFilter {
 public:
  OffsetFilter() noexcept;
  // now_ns >= 0 and never decreases
  GSTACK_RT int64_t add(int64_t now_ns, int64_t offset_ns) noexcept;

 private:
  static constexpr int64_t kBuckets = 8, kBucketNs = 1'000'000'000 / kBuckets;
  std::array<int64_t, kBuckets> min_{};
  int64_t bucket_ = 0;
};

// Written by radio-rx only, read by every thread without locks (platform.md 4.10).
class SlotClock {
 public:
  enum class Mode : uint8_t { realtime, stepped };

  // slot_samples must span exactly 500 us at sample_rate_hz.
  // delivery_delay_ns: shortest time from the air to observe(), from the radio configuration
  // (platform.md 4.10); stepped mode has none and ignores it.
  // Until the first observe() a realtime clock takes sample 0 for the moment of construction.
  SlotClock(Mode mode, uint32_t sample_rate_hz, uint32_t slot_samples,
            int64_t delivery_delay_ns) noexcept;

  GSTACK_RT void observe(SampleTime end) noexcept;  // all samples before end have been received

  // realtime: CLOCK_MONOTONIC; stepped: time of the last observe
  GSTACK_RT int64_t now_ns() const noexcept;
  // the sample on air; stepped: end of the last observe
  GSTACK_RT SampleTime sample_now() const noexcept;
  // when sample t is on air, on the now_ns() axis
  GSTACK_RT int64_t mono_at(SampleTime t) const noexcept;
  GSTACK_RT int64_t slot_start_ns(int64_t slot_count) const noexcept;

 private:
  const Mode mode_;
  const uint32_t slot_samples_;
  const SampleRatio ratio_;
  const int64_t delivery_delay_ns_;
  // Changes rarely in realtime mode; keep it off the line that observe() writes for every packet.
  alignas(kCacheLine) std::atomic<int64_t> published_;  // realtime: offset in ns; stepped: end
  alignas(kCacheLine) OffsetFilter filter_;
};

}  // namespace gstack
