#include <algorithm>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <system_error>
#include <utility>

#include "common/buffer/notifier.h"
#include "common/result.h"
#include "common/rt/thread.h"
#include "common/time/slot_clock.h"
#include "common/types.h"
#include "radio/api/air_time.h"
#include "radio/api/call_gate.h"
#include "radio/api/drivers.h"
#include "radio/api/radio.h"
#include "radio/file/recorder.h"
#include "radio/file/sigmf.h"

namespace gstack::radio {
namespace {

// Plays one recording as the received signal and records what is sent. In stepped mode it never
// gets ahead of its own transmitter, like the loopback radio.
//
// File access has no place in a real-time thread. In realtime mode a thread of the driver writes
// the recording; stepped mode has no real-time threads, and transmit() writes itself, so that a
// fast simulation cannot outrun the disk.
class FileRadio final : public Radio {
 public:
  explicit FileRadio(const RadioEnv& env)
      : rx_path_(env.rx_path),
        tx_path_(env.tx_path),
        stepped_(env.time == SlotClock::Mode::stepped) {}
  ~FileRadio() override { stop(); }

  Result<RadioCaps> open(const RadioConfig& config) override;
  Result<void> start(SampleTime first_rx) override;
  void stop() noexcept override;  // also from another thread while the others wait
  RxResult receive(std::span<cs16> dst, int64_t deadline_ns) noexcept override;
  TxStatus transmit(const TxChunk& chunk) noexcept override;
  bool wait_event(RadioEvent& event, uint32_t timeout_ms) noexcept override;

 private:
  uint32_t play(int64_t position, std::span<cs16> dst) const noexcept;
  static void write_recording(void* radio, const std::atomic<bool>& stop) noexcept;

  const std::string rx_path_, tx_path_;
  const bool stepped_;
  bool open_ = false;
  std::optional<Recording> recording_;
  Recorder recorder_;
  std::optional<AirTime> air_;
  std::optional<SampleTime> first_ever_;  // time of the first sample of the recording
  uint32_t slot_ = 0, packet_ = 0;
  int64_t min_lead_ns_ = 0;

  // Receiving thread
  SampleTime next_rx_ = 0;
  bool restarted_ = false;
  size_t segment_ = 0;  // the first one that is not over

  CallGate gate_;  // open while started
  alignas(kCacheLine) std::atomic<SampleTime> sent_{0};
  Notifier sent_changed_;  // stepped mode

  Notifier queued_;  // realtime mode: something to write
  std::optional<rt::Thread> writer_;
  Notifier events_;  // nobody notifies it
};

Result<RadioCaps> FileRadio::open(const RadioConfig& config) {
  if (gate_.is_open()) return Error{Errc::invalid_state, "file radio: already started"};
  if (rx_path_.empty() && tx_path_.empty()) {
    return Error{Errc::invalid_argument, "file radio: neither rx nor tx is given"};
  }
  // Opening the recording for tx empties it.
  std::error_code no_such_file;
  if (!rx_path_.empty() && !tx_path_.empty() &&
      std::filesystem::equivalent(recording_base(rx_path_) + ".sigmf-data",
                                  recording_base(tx_path_) + ".sigmf-data", no_such_file)) {
    return Error{Errc::invalid_argument, "file radio: rx and tx are the same recording"};
  }
  if (config.samples_per_packet == 0 || config.slot_samples == 0 ||
      config.slot_samples % config.samples_per_packet != 0 || config.sample_rate_hz < 1 ||
      config.sample_rate_hz != static_cast<uint32_t>(config.sample_rate_hz)) {
    return Error{Errc::invalid_argument, "file radio: invalid sample rate, packet or slot"};
  }
  if (!rx_path_.empty() && !recording_) {
    Result<Recording> recording = Recording::open(rx_path_, config.sample_rate_hz, !stepped_);
    if (!recording) return recording.error();
    recording_.emplace(std::move(recording).value());
  }
  if (!tx_path_.empty() && !recorder_.is_open()) {
    const Result<void> opened = recorder_.open(tx_path_, config.sample_rate_hz, config.tx_freq_hz);
    if (!opened) return opened.error();
  }
  if (!air_) air_.emplace(static_cast<uint32_t>(config.sample_rate_hz));
  slot_ = config.slot_samples;
  packet_ = config.samples_per_packet;
  min_lead_ns_ = int64_t{config.tx_min_lead_us} * 1000;
  open_ = true;
  RadioCaps caps;
  caps.actual_sample_rate_hz = config.sample_rate_hz;
  caps.actual_master_clock_hz = config.master_clock_hz;
  caps.rx_packet_samples = config.samples_per_packet;
  caps.realtime = !stepped_;
  return caps;
}

Result<void> FileRadio::start(SampleTime first_rx) {
  if (!open_ || gate_.is_open()) {
    return Error{Errc::invalid_state, "file radio: not open or already started"};
  }
  next_rx_ = stepped_ ? first_rx : air_->begin(first_rx, slot_);
  restarted_ = next_rx_ != first_rx;
  if (!first_ever_) {
    first_ever_ = first_rx;
    sent_ = first_rx;
  }
  segment_ = 0;
  if (!stepped_ && recorder_.is_open()) {
    rt::ThreadSpec spec;  // OTHER, on the CPUs of the caller
    spec.name = "file-writer";
    Result<rt::Thread> writer = rt::Thread::start(spec, write_recording, this);
    if (!writer) return writer.error();
    writer_.emplace(std::move(writer).value());
  }
  gate_.open();
  if (!stepped_) gate_.sleep_until(air_->mono_at(next_rx_ + packet_));
  return {};
}

void FileRadio::write_recording(void* radio, const std::atomic<bool>& stop) noexcept {
  FileRadio& self = *static_cast<FileRadio*>(radio);
  for (;;) {
    const auto seen = self.queued_.prepare();
    const bool last = stop.load(std::memory_order_acquire);
    self.recorder_.drain();
    if (last) return;
    self.queued_.wait(seen);
  }
}

void FileRadio::stop() noexcept {
  if (!gate_.is_open()) return;
  gate_.close();
  sent_changed_.notify();
  gate_.wait_idle();
  if (writer_) {
    writer_->request_stop();
    queued_.notify();
    writer_.reset();
  }
  // A failure shows as a missing metadata file.
  if (recorder_.is_open()) static_cast<void>(recorder_.finish());
}

RxResult FileRadio::receive(std::span<cs16> dst, int64_t deadline_ns) noexcept {
  const CallGate::Call call(gate_, CallGate::kReceive);
  if (!gate_.is_open()) return {RxStatus::stopped, next_rx_, 0};
  if (restarted_) {
    restarted_ = false;
    return {RxStatus::restarted, next_rx_, 0};
  }
  const SampleTime begin = next_rx_, end = begin + static_cast<SampleTime>(dst.size());
  if (stepped_) {
    for (;;) {
      const auto seen = sent_changed_.prepare();
      if (!gate_.is_open()) return {RxStatus::stopped, begin, 0};
      if (sent_.load(std::memory_order_acquire) >= end) break;
      sent_changed_.wait(seen);
    }
  } else {
    const int64_t ready = air_->mono_at(end);
    if (!gate_.sleep_until(std::min(ready, deadline_ns))) return {RxStatus::stopped, begin, 0};
    if (monotonic_ns() < ready) return {RxStatus::timeout, begin, 0};
  }
  if (!recording_) {
    std::fill(dst.begin(), dst.end(), cs16{});
    next_rx_ = end;
    return {RxStatus::ok, begin, 0};
  }
  const std::span<const RecordingSegment> segments = recording_->segments();
  const int64_t position = begin - *first_ever_ + static_cast<int64_t>(segments[0].time);
  while (segment_ < segments.size() && segments[segment_].end() <= position) ++segment_;
  if (segment_ == segments.size()) return {RxStatus::stopped, begin, 0};
  const uint32_t lost = play(position, dst);
  next_rx_ = end;
  return {lost == 0 ? RxStatus::ok : RxStatus::gap, begin, lost};
}

// Fills dst from `position` of the recorded stream; returns how many samples were not recorded.
uint32_t FileRadio::play(int64_t position, std::span<cs16> dst) const noexcept {
  std::fill(dst.begin(), dst.end(), cs16{});
  const int64_t end = position + static_cast<int64_t>(dst.size());
  size_t lost = dst.size();
  for (const RecordingSegment& segment : recording_->segments().subspan(segment_)) {
    if (segment.time >= end) break;
    const int64_t from = std::max(segment.time, position), to = std::min(segment.end(), end);
    const auto count = static_cast<size_t>(to - from);
    const auto source = static_cast<size_t>(segment.first + from - segment.time);
    std::copy_n(recording_->samples().begin() + static_cast<ptrdiff_t>(source), count,
                dst.begin() + (from - position));
    lost -= count;
  }
  return static_cast<uint32_t>(lost);
}

TxStatus FileRadio::transmit(const TxChunk& chunk) noexcept {
  const CallGate::Call call(gate_, CallGate::kSend);
  if (!gate_.is_open()) return TxStatus::stopped;
  if (recorder_.failed()) return TxStatus::device_error;
  const SampleTime begin = chunk.time;
  const SampleTime end = begin + static_cast<SampleTime>(chunk.samples.size());
  bool late = begin < sent_.load(std::memory_order_relaxed);
  late = late || (!stepped_ && monotonic_ns() > air_->mono_at(begin) - min_lead_ns_);
  bool recorded = true;
  if (recorder_.is_open()) {
    recorder_.cover(begin, end);
    for (size_t r = 0; r < chunk.n_active && !late && recorded; ++r) {
      const TxRange range = chunk.active[r];
      recorded = recorder_.append(begin + range.begin,
                                  chunk.samples.subspan(range.begin, range.end - range.begin));
    }
    if (stepped_) {
      recorder_.drain();
    } else {
      queued_.notify();
    }
  }
  sent_.store(std::max(end, sent_.load(std::memory_order_relaxed)), std::memory_order_release);
  sent_changed_.notify();
  if (!recorded) return TxStatus::device_error;
  return late ? TxStatus::late : TxStatus::ok;
}

// A file has no events.
bool FileRadio::wait_event(RadioEvent&, uint32_t timeout_ms) noexcept {
  const int64_t deadline = monotonic_ns() + int64_t{timeout_ms} * 1'000'000;
  events_.wait_until(events_.prepare(), deadline);
  return false;
}

}  // namespace

Result<std::unique_ptr<Radio>> make_file_radio(const RadioEnv& env) {
  return std::unique_ptr<Radio>(std::make_unique<FileRadio>(env));
}

}  // namespace gstack::radio
