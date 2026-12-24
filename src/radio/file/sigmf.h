#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "common/result.h"
#include "common/types.h"

namespace gstack::radio {

// A SigMF recording is <base>.sigmf-data, the bare samples, and <base>.sigmf-meta, a JSON object
// (SigMF v1.2.6). Supported: one channel, datatype ci16_le, no archives, collections or
// non-conforming datasets.

// Name of the recording without extension; the path may name either file or the bare name.
std::string recording_base(const std::string& path);

// Samples that follow each other without a gap.
struct RecordingSegment {
  int64_t first = 0, count = 0;  // in the dataset
  int64_t time = 0;              // core:global_index of the first one

  int64_t end() const noexcept { return time + count; }
};

// A recording mapped into memory.
class Recording {
 public:
  // preload: reads the whole file now, so that no later access waits for the disk.
  static Result<Recording> open(const std::string& path, double sample_rate_hz, bool preload);

  Recording(Recording&& other) noexcept;
  Recording& operator=(Recording&& other) noexcept;
  ~Recording();

  std::span<const cs16> samples() const noexcept { return samples_; }
  std::span<const RecordingSegment> segments() const noexcept { return segments_; }  // not empty

 private:
  Recording() noexcept = default;

  std::span<const cs16> samples_;
  std::vector<RecordingSegment> segments_;
};

// Metadata of a recording that begins at `time` of its sample stream and has no gaps.
Result<void> write_metadata(const std::string& base, double sample_rate_hz, double frequency_hz,
                            int64_t time);

}  // namespace gstack::radio
