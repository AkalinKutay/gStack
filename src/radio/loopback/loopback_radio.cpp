#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>

#include "common/buffer/notifier.h"
#include "common/buffer/spsc_ring.h"
#include "common/result.h"
#include "common/time/slot_clock.h"
#include "common/types.h"
#include "radio/api/air_time.h"
#include "radio/api/drivers.h"
#include "radio/api/radio.h"
#include "radio/loopback/channel_hub.h"

namespace gstack::radio {
namespace {

// Buffers of the UHD device arguments num_recv_frames and num_send_frames (platform.md 1.3), in
// packets. The limits in samples keep both inside of the ring of the hub.
constexpr int64_t kRxFrames = 64, kMaxRxBuffer = 196'608;
constexpr int64_t kTxFrames = 48, kMaxTxBuffer = 131'072;
constexpr int64_t kSendTimeoutNs = 100'000'000;
constexpr int64_t kMinRestartNs = 1'000'000;  // a stream restarts at least 1 ms ahead (1.3)

bool overlaps(const Fault& fault, SampleTime begin, SampleTime end) noexcept {
  return fault.time < end && fault.time + fault.samples > begin;
}

// Endpoint of a ChannelHub with the behaviour of a USB radio: packets, buffers of limited length,
// late and lost samples.
class LoopbackRadio final : public Radio {
 public:
  explicit LoopbackRadio(const RadioEnv& env)
      : hub_(env.hub), endpoint_(env.hub_endpoint), time_(env.time) {}

  Result<RadioCaps> open(const RadioConfig& config) override;
  Result<void> start(SampleTime first_rx) override;
  void stop() noexcept override {
    if (port_) port_->stop();
  }
  RxResult receive(std::span<cs16> dst, int64_t deadline_ns) noexcept override;
  TxStatus transmit(const TxChunk& chunk) noexcept override;
  bool wait_event(RadioEvent& event, uint32_t timeout_ms) noexcept override;

 private:
  using EventRing = SpscRing<RadioEvent, 256>;

  bool stepped() const noexcept { return time_ == SlotClock::Mode::stepped; }
  // The device receives sample t at t + offset of the channel (platform.md 2.5).
  SampleTime to_channel(SampleTime t) const noexcept { return t + offset_; }
  // When the samples before `end` are here, on the axis of the caller's deadlines.
  int64_t arrival_ns(SampleTime end) const noexcept {
    return stepped() ? ratio_->to_ns(end) : port_->mono_at(to_channel(end));
  }
  SampleTime slot_boundary(SampleTime from) const noexcept;
  bool device_failed(SampleTime end) const noexcept;
  void push(EventRing& ring, RadioEventType type, SampleTime time) noexcept;

  void restart_stream(SampleTime at) noexcept;
  uint32_t drop_rx_packets(std::span<cs16> dst, SampleTime begin) noexcept;
  void report_unlocks(SampleTime end) noexcept;

  void send_active(const TxChunk& chunk) noexcept;
  bool device_sends(SampleTime begin, SampleTime end, bool last) noexcept;
  void burst_ran_dry() noexcept;
  void close_burst(SampleTime at) noexcept;

  // Set-up
  std::shared_ptr<ChannelHub> hub_;
  const uint32_t endpoint_;
  const SlotClock::Mode time_;
  std::optional<ChannelPort> port_;
  std::optional<SampleRatio> ratio_;
  std::span<const Fault> faults_;
  int64_t packet_ = 0, slot_ = 0, offset_ = 0;
  int64_t rx_buffer_ = 0, tx_buffer_ = 0;
  int64_t min_lead_ns_ = 0;
  SampleTime stream_first_ = 0;  // slot boundaries and packets count from here

  // Receiving thread
  SampleTime next_rx_ = 0;
  bool restarted_ = false;  // to be reported
  bool losing_ = false;     // inside of an rx_gap
  SampleTime unlocks_ = 0;  // reported up to here
  int64_t restart_ready_ = 0;

  // Sending thread
  bool in_burst_ = false;  // the caller goes on with a burst in the next slot
  // State of the device
  std::optional<SampleTime> burst_due_;      // inside of a burst: end of the last packet on air
  SampleTime announced_ = 0;                 // where the caller goes on with a burst
  bool swallow_next_ = false;                // drops the next packet without an event
  std::optional<SampleTime> missing_since_;  // lost on the way, not noticed yet

  EventRing rx_events_, tx_events_;
  Notifier event_;
};

Result<RadioCaps> LoopbackRadio::open(const RadioConfig& config) {
  if (hub_ == nullptr) return Error{Errc::invalid_argument, "loopback radio: no channel hub"};
  if (time_ != hub_->mode()) {
    return Error{Errc::invalid_argument, "loopback radio: radio.time differs from the hub"};
  }
  if (config.sample_rate_hz != hub_->sample_rate_hz()) {
    return Error{Errc::invalid_argument, "loopback radio: the sample rate differs from the hub"};
  }
  if (config.samples_per_packet == 0 || config.slot_samples == 0 ||
      config.slot_samples % config.samples_per_packet != 0) {
    return Error{Errc::invalid_argument,
                 "loopback radio: samples_per_packet does not divide the slot"};
  }
  if (config.slot_samples > ChannelPort::kMaxSamples) {
    return Error{Errc::invalid_argument, "loopback radio: slot_samples is too large"};
  }
  if (!port_) {
    Result<ChannelPort> port = ChannelPort::attach(hub_, endpoint_);
    if (!port) return port.error();
    port_.emplace(std::move(port).value());
  }
  faults_ = port_->faults();
  ratio_.emplace(hub_->sample_rate_hz());
  packet_ = config.samples_per_packet;
  slot_ = config.slot_samples;
  offset_ = config.tx_rx_offset_samples;
  rx_buffer_ = std::min(kRxFrames * packet_, kMaxRxBuffer);
  tx_buffer_ = std::min(kTxFrames * packet_, kMaxTxBuffer);
  min_lead_ns_ = int64_t{config.tx_min_lead_us} * 1000;
  RadioCaps caps;
  caps.actual_sample_rate_hz = config.sample_rate_hz;
  caps.actual_master_clock_hz = config.master_clock_hz;
  caps.rx_packet_samples = config.samples_per_packet;
  caps.realtime = !stepped();
  return caps;
}

Result<void> LoopbackRadio::start(SampleTime first_rx) {
  if (!port_) return Error{Errc::invalid_state, "loopback radio: not open"};
  for (const Fault& fault : faults_) {
    if (fault.type == FaultType::device_error && overlaps(fault, first_rx, first_rx + 1)) {
      return Error{Errc::io_error, "loopback radio: the device does not answer (planned fault)"};
    }
  }
  const Result<SampleTime> at = port_->start(to_channel(first_rx), static_cast<uint32_t>(slot_));
  if (!at) return at.error();
  stream_first_ = at.value() - offset_;
  next_rx_ = stream_first_;
  unlocks_ = stream_first_;
  restarted_ = stream_first_ != first_rx;
  restart_ready_ = arrival_ns(stream_first_ + packet_);
  losing_ = false;
  in_burst_ = false;
  burst_due_.reset();
  swallow_next_ = false;
  missing_since_.reset();
  // Stepped mode must not wait here: the thread may have to start the other endpoints first.
  if (!stepped()) port_->sleep_until(restart_ready_);
  return {};
}

SampleTime LoopbackRadio::slot_boundary(SampleTime from) const noexcept {
  const int64_t slots = std::max<int64_t>(0, from - stream_first_ + slot_ - 1) / slot_;
  return stream_first_ + slots * slot_;
}

// A stream that began behind the fault is not affected any more.
bool LoopbackRadio::device_failed(SampleTime end) const noexcept {
  return std::any_of(faults_.begin(), faults_.end(), [&](const Fault& fault) {
    return fault.type == FaultType::device_error && fault.time >= stream_first_ && fault.time < end;
  });
}

void LoopbackRadio::push(EventRing& ring, RadioEventType type, SampleTime time) noexcept {
  // Without a reader the ring fills up; UHD drops messages then as well.
  if (ring.try_push({type, time})) event_.notify();
}

// Everything before `at` is lost. The caller learns it when the first packet of the new stream is
// there, as with the realignment of the UHD driver (platform.md 1.3).
void LoopbackRadio::restart_stream(SampleTime at) noexcept {
  next_rx_ = at;
  restarted_ = true;
  losing_ = false;
  restart_ready_ = arrival_ns(at + packet_);
  port_->skip_to(to_channel(at));
}

RxResult LoopbackRadio::receive(std::span<cs16> dst, int64_t deadline_ns) noexcept {
  if (!port_ || !port_->is_started()) return {RxStatus::stopped, next_rx_, 0};
  const auto size = static_cast<int64_t>(dst.size());
  int64_t ready = restart_ready_;
  if (!restarted_) {
    const SampleTime end = next_rx_ + size;
    if (device_failed(end)) return {RxStatus::device_error, next_rx_, 0};
    ready = arrival_ns(end);
    bool planned = false;  // the arrival matters in stepped mode too
    for (const Fault& fault : faults_) {
      if (!overlaps(fault, next_rx_, end)) continue;
      if (fault.type == FaultType::rx_overflow) {
        push(rx_events_, RadioEventType::rx_overflow, std::max(fault.time, next_rx_));
        restart_stream(slot_boundary(fault.time + fault.samples));
        ready = restart_ready_;
        break;
      }
      if (fault.type == FaultType::rx_delay) {
        ready = std::max(ready, arrival_ns(end) + int64_t{fault.delay_ns});
        planned = true;
      }
    }
    if (stepped() && !restarted_ && !planned) ready = deadline_ns;
  }

  if (stepped()) {
    if (ready > deadline_ns) return {RxStatus::timeout, next_rx_, 0};
  } else {
    if (!port_->sleep_until(std::min(ready, deadline_ns))) return {RxStatus::stopped, next_rx_, 0};
    if (monotonic_ns() < ready) return {RxStatus::timeout, next_rx_, 0};
  }
  if (restarted_) {
    restarted_ = false;
    report_unlocks(next_rx_);
    return {RxStatus::restarted, next_rx_, 0};
  }

  const SampleTime begin = next_rx_;
  PortStatus status = PortStatus::overrun;
  const bool fits = stepped() || monotonic_ns() < arrival_ns(begin + size + rx_buffer_);
  if (fits) status = port_->receive(to_channel(begin), dst);
  if (status == PortStatus::stopped) return {RxStatus::stopped, begin, 0};
  if (status == PortStatus::overrun) {  // the caller came too late
    push(rx_events_, RadioEventType::rx_overflow, begin);
    const int64_t late = monotonic_ns() + kMinRestartNs - arrival_ns(begin);
    restart_stream(slot_boundary(begin + ratio_->to_samples(late) + 1));
    return receive(dst, deadline_ns);
  }
  next_rx_ = begin + size;
  report_unlocks(next_rx_);
  const uint32_t lost = drop_rx_packets(dst, begin);
  return {lost == 0 ? RxStatus::ok : RxStatus::gap, begin, lost};
}

uint32_t LoopbackRadio::drop_rx_packets(std::span<cs16> dst, SampleTime begin) noexcept {
  const SampleTime end = begin + static_cast<int64_t>(dst.size());
  uint32_t lost = 0;
  for (SampleTime at = begin; at < end;) {
    const SampleTime packet = at - (at - stream_first_) % packet_;
    const SampleTime next = std::min(end, packet + packet_);
    const bool drop = std::any_of(faults_.begin(), faults_.end(), [&](const Fault& fault) {
      return fault.type == FaultType::rx_gap && overlaps(fault, packet, packet + packet_);
    });
    if (drop) {
      std::fill(dst.begin() + (at - begin), dst.begin() + (next - begin), cs16{});
      lost += static_cast<uint32_t>(next - at);
      if (!losing_) push(rx_events_, RadioEventType::rx_sequence_error, at);
    }
    losing_ = drop;
    at = next;
  }
  return lost;
}

void LoopbackRadio::report_unlocks(SampleTime end) noexcept {
  for (const Fault& fault : faults_) {
    if (fault.time < unlocks_ || fault.time >= end) continue;
    if (fault.type == FaultType::ref_unlocked) {
      push(rx_events_, RadioEventType::ref_unlocked, fault.time);
    } else if (fault.type == FaultType::lo_unlocked) {
      push(rx_events_, RadioEventType::lo_unlocked, fault.time);
    }
  }
  unlocks_ = end;
}

TxStatus LoopbackRadio::transmit(const TxChunk& chunk) noexcept {
  const SampleTime begin = chunk.time;
  const SampleTime end = begin + static_cast<int64_t>(chunk.samples.size());
  GSTACK_ASSERT(!chunk.samples.empty() && chunk.n_active <= chunk.active.size());
  if (!port_ || !port_->is_started()) return TxStatus::stopped;
  if (device_failed(end)) return TxStatus::device_error;

  bool late = begin < port_->sent();
  if (!stepped()) {
    const int64_t on_air = port_->mono_at(begin);
    late = late || monotonic_ns() > on_air - min_lead_ns_;
    // The buffers of the device are full: send() blocks, for 100 ms at most.
    const int64_t room = port_->mono_at(end - tx_buffer_), now = monotonic_ns();
    if (!port_->sleep_until(std::min(room, now + kSendTimeoutNs))) return TxStatus::stopped;
    if (room > now + kSendTimeoutNs) return TxStatus::timeout;
  }
  late = late || std::any_of(faults_.begin(), faults_.end(), [&](const Fault& fault) {
           return fault.type == FaultType::tx_late && overlaps(fault, begin, end);
         });
  if (late) close_burst(begin);

  if (const SampleTime from = std::max(begin, port_->sent()); from < end) {
    const PortStatus status = port_->reserve(from, end);
    if (status == PortStatus::stopped) return TxStatus::stopped;
    if (status == PortStatus::overrun) {
      close_burst(begin);
      return TxStatus::late;
    }
    if (!late) send_active(chunk);
    port_->commit(end);
    // The thread was held up after the check above: the device finds the packets too late.
    if (!stepped() && !late && monotonic_ns() > port_->mono_at(begin)) {
      push(tx_events_, RadioEventType::tx_late, begin);
    }
  }
  return late ? TxStatus::late : TxStatus::ok;
}

void LoopbackRadio::send_active(const TxChunk& chunk) noexcept {
  const auto size = static_cast<uint32_t>(chunk.samples.size());
  const auto packet = static_cast<uint32_t>(packet_);
  if (burst_due_ && (chunk.n_active == 0 || chunk.time + chunk.active[0].begin != announced_)) {
    burst_ran_dry();  // the caller had announced more samples
  }
  uint32_t previous = 0;
  for (size_t r = 0; r < chunk.n_active; ++r) {
    const TxRange range = chunk.active[r];
    GSTACK_ASSERT(range.begin >= previous && range.begin < range.end && range.end <= size);
    previous = range.end;
    const bool goes_on = chunk.burst_continues && r + 1 == chunk.n_active;
    for (uint32_t at = range.begin; at < range.end;) {
      const uint32_t next = std::min(range.end, (at / packet + 1) * packet);
      const bool last = next == range.end && !goes_on;
      if (device_sends(chunk.time + at, chunk.time + next, last)) {
        port_->put(chunk.time + at, chunk.samples.subspan(at, next - at));
        if (last) push(tx_events_, RadioEventType::burst_ack, chunk.time + next);
      }
      at = next;
    }
  }
  announced_ = chunk.time + previous;
  in_burst_ = chunk.n_active != 0 && chunk.burst_continues;
}

// The transmitter of the FPGA (UHD 4.11, new_tx_control.v, policy next_packet) for one packet:
// is it on air? After an error the FPGA drops the packet that is or comes next up to its end and
// then waits for the time of the following one.
bool LoopbackRadio::device_sends(SampleTime begin, SampleTime end, bool last) noexcept {
  std::optional<FaultType> fault;
  for (const Fault& planned : faults_) {
    const bool of_packets = planned.type == FaultType::tx_time_error ||
                            planned.type == FaultType::tx_underflow ||
                            planned.type == FaultType::tx_sequence_error;
    if (of_packets && overlaps(planned, begin, end)) fault = planned.type;
  }
  if (fault == FaultType::tx_sequence_error) {  // never arrives; the next packet shows it
    if (!missing_since_) missing_since_ = begin;
    if (last && burst_due_) burst_ran_dry();
    return false;
  }
  if (swallow_next_) {
    swallow_next_ = false;
    missing_since_.reset();  // the FPGA goes on counting from the packet that it drops
    return false;
  }
  if (missing_since_) {  // the number of this packet is wrong
    push(tx_events_, RadioEventType::tx_sequence_error, burst_due_ ? *missing_since_ : begin);
    missing_since_.reset();
    burst_due_.reset();
    return false;
  }
  if (fault) {
    // Arrives after its time. In a burst the device has run dry by then, and this is the packet
    // that it drops for that.
    const bool dry = fault == FaultType::tx_underflow && burst_due_;
    push(tx_events_, dry ? RadioEventType::tx_underflow : RadioEventType::tx_late, begin);
    burst_due_.reset();
    return false;
  }
  burst_due_ = last ? std::nullopt : std::optional(end);
  return true;
}

// The burst was not ended and nothing follows in time.
void LoopbackRadio::burst_ran_dry() noexcept {
  push(tx_events_, RadioEventType::tx_underflow, missing_since_.value_or(*burst_due_));
  burst_due_.reset();
  missing_since_.reset();
  swallow_next_ = true;
}

// Contract of Radio: `late` costs this slot and nothing else. The FPGA by itself would drop the
// first packet after an error too, so the UHD driver ends the burst with one zero sample instead of
// the slot (platform.md 1.3), and that is the packet that is dropped. It may still come after the
// burst ran dry, so the caller has to expect an underrun for the slot that it knows to be late.
void LoopbackRadio::close_burst(SampleTime at) noexcept {
  if (!in_burst_) return;
  if (burst_due_) {
    push(tx_events_, RadioEventType::tx_underflow, missing_since_.value_or(at));
  } else if (missing_since_ && !swallow_next_) {  // nothing of the burst arrived before
    push(tx_events_, RadioEventType::tx_sequence_error, at);
  }
  in_burst_ = false;
  burst_due_.reset();
  missing_since_.reset();
  swallow_next_ = false;
}

bool LoopbackRadio::wait_event(RadioEvent& event, uint32_t timeout_ms) noexcept {
  const int64_t deadline = monotonic_ns() + int64_t{timeout_ms} * 1'000'000;
  for (;;) {
    const auto seen = event_.prepare();
    if (rx_events_.try_pop(event) || tx_events_.try_pop(event)) return true;
    if (!event_.wait_until(seen, deadline)) return false;
  }
}

}  // namespace

Result<std::unique_ptr<Radio>> make_loopback_radio(const RadioEnv& env) {
  return std::unique_ptr<Radio>(std::make_unique<LoopbackRadio>(env));
}

}  // namespace gstack::radio
