#include "radio/file/recorder.h"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <span>
#include <string>
#include <system_error>

#include "radio/file/sigmf.h"

namespace gstack::radio {

Recorder::~Recorder() {
  if (file_ >= 0) ::close(file_);
}

Result<void> Recorder::open(const std::string& path, double sample_rate_hz, double frequency_hz) {
  base_ = recording_base(path);
  sample_rate_hz_ = sample_rate_hz;
  frequency_hz_ = frequency_hz;
  // Written again by finish(), so that a broken recording is not taken for a complete one.
  ::unlink((base_ + ".sigmf-meta").c_str());
  const std::string data = base_ + ".sigmf-data";
  file_ = ::open(data.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
  if (file_ < 0) {
    return Error{Errc::io_error, data + ": " + std::generic_category().message(errno)};
  }
  samples_.resize(kSamples);
  return {};
}

void Recorder::cover(SampleTime begin, SampleTime end) noexcept {
  if (!origin_) origin_ = std::max<SampleTime>(begin, 0);
  end_ = std::max(end_, end);
}

bool Recorder::append(SampleTime time, std::span<const cs16> samples) noexcept {
  if (time < 0) {
    const size_t before = std::min(static_cast<size_t>(-time), samples.size());
    samples = samples.subspan(before);
    time += static_cast<SampleTime>(before);
  }
  auto file_sample = static_cast<uint64_t>(time - *origin_);
  while (!samples.empty()) {
    const auto place = static_cast<uint32_t>(queued_ % kSamples);
    const uint64_t room = kSamples - (queued_ - written_.load(std::memory_order_acquire));
    const size_t count = std::min({samples.size(), size_t{kSamples - place}, size_t{room}});
    std::copy_n(samples.begin(), count, samples_.begin() + place);
    if (count == 0 || !pieces_.try_push({file_sample, place, static_cast<uint32_t>(count)})) {
      failed_.store(true, std::memory_order_release);
      return false;
    }
    queued_ += count;
    file_sample += count;
    samples = samples.subspan(count);
  }
  return true;
}

void Recorder::drain() noexcept {
  Piece piece{};
  while (pieces_.try_pop(piece)) {
    const auto* bytes = reinterpret_cast<const char*>(&samples_[piece.place]);
    size_t left = piece.count * sizeof(cs16);
    auto offset = static_cast<off_t>(piece.file_sample * sizeof(cs16));
    while (left != 0 && !failed()) {  // silence between the pieces becomes a hole in the file
      const ssize_t written = pwrite(file_, bytes, left, offset);
      if (written < 0 && errno == EINTR) continue;
      if (written <= 0) {
        failed_.store(true, std::memory_order_release);
        break;
      }
      bytes += written;
      offset += written;
      left -= static_cast<size_t>(written);
    }
    // release: the place may be reused once its samples were read.
    written_.fetch_add(piece.count, std::memory_order_release);
  }
}

Result<void> Recorder::finish() {
  drain();
  const SampleTime origin = origin_.value_or(0);
  const auto samples = static_cast<uint64_t>(std::max<SampleTime>(end_ - origin, 0));
  if (failed() || ftruncate(file_, static_cast<off_t>(samples * sizeof(cs16))) != 0) {
    return Error{Errc::io_error, base_ + ".sigmf-data: samples are missing"};
  }
  return write_metadata(base_, sample_rate_hz_, frequency_hz_, origin);
}

}  // namespace gstack::radio
