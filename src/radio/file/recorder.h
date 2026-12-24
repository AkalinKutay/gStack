#pragma once

#include <atomic>
#include <cstdint>
#include <optional>
#include <span>
#include <string>

#include "common/buffer/spsc_ring.h"
#include "common/result.h"
#include "common/rt/rt_path.h"
#include "common/time/slot_point.h"
#include "common/types.h"

namespace gstack::radio {

// Records samples as the SigMF recording <base>. One thread puts them into a ring, another one
// writes them to the disk.
class Recorder {
 public:
  static constexpr uint32_t kSamples = 1U << 21;  // of the ring; 45 ms at 46.08 MS/s

  Recorder() = default;
  Recorder(const Recorder&) = delete;
  Recorder& operator=(const Recorder&) = delete;
  ~Recorder();

  Result<void> open(const std::string& path, double sample_rate_hz, double frequency_hz);
  bool is_open() const noexcept { return file_ >= 0; }

  // Sending thread. The recording begins with the first range that is covered; samples before
  // time 0 have no index in it and are left out. append() is false if the disk does not keep up.
  GSTACK_RT void cover(SampleTime begin, SampleTime end) noexcept;
  GSTACK_RT bool append(SampleTime time, std::span<const cs16> samples) noexcept;

  void drain() noexcept;  // writing thread

  // Samples are missing in the file, for good.
  GSTACK_RT bool failed() const noexcept { return failed_.load(std::memory_order_acquire); }

  // Set-up thread, while the others do not run: completes both files. A recording that failed gets
  // no metadata, so that nobody takes it for a complete one.
  Result<void> finish();

 private:
  struct Piece {
    uint64_t file_sample;
    uint32_t place, count;
  };

  std::string base_;
  double sample_rate_hz_ = 0, frequency_hz_ = 0;
  int file_ = -1;

  // Sending thread
  std::optional<SampleTime> origin_;
  SampleTime end_ = 0;
  uint64_t queued_ = 0;

  AlignedVector<cs16> samples_;
  SpscRing<Piece, 4096> pieces_;
  alignas(kCacheLine) std::atomic<uint64_t> written_{0};
  std::atomic<bool> failed_{false};
};

}  // namespace gstack::radio
