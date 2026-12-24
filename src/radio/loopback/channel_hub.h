#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "common/result.h"
#include "common/rt/rt_path.h"
#include "common/time/slot_clock.h"
#include "common/time/slot_point.h"
#include "common/types.h"
#include "radio/api/air_time.h"
#include "radio/loopback/channel.h"

namespace gstack::radio {

// Misbehaviour of a real device, planned on the sample axis of one endpoint: [time, time +
// samples).
enum class FaultType : uint8_t {
  // Received packets
  rx_gap,       // lost: `gap` and an rx_sequence_error event
  rx_overflow,  // lost: rx_overflow event, then `restarted` at the next slot boundary after them
  rx_delay,     // delay_ns late: `timeout` until then

  tx_late,  // transmit() is late for these samples; in a burst with a tx_underflow event

  // Packets that were sent and are not on air, with the events of the FPGA. If the last one of a
  // burst is among them, there is no burst_ack.
  tx_time_error,  // too late: a tx_late event for each
  tx_underflow,   // too late inside of a burst: tx_underflow for the first, tx_late for the others
  tx_sequence_error,  // lost on USB: one tx_sequence_error event; costs the packet after them too

  ref_unlocked,  // event when `time` is received
  lo_unlocked,   // event when `time` is received
  device_error   // receive() and transmit() fail from `time` on until the device is started again,
                 // which fails for a first sample in the range
};
struct Fault {
  FaultType type = FaultType::rx_gap;
  SampleTime time = 0;
  uint32_t samples = 1;
  uint32_t delay_ns = 0;
};

// Software radio channel between N endpoints (platform.md 3.2). Every receiver gets the sum of all
// links to it and Gaussian noise; the thread that receives computes it.
//
// Stepped mode has no clock and its result depends on the input and the seed alone:
//   * A read waits until every endpoint, the reader included, has sent the samples it covers; on a
//     link `delay_samples` less. So nothing moves before all endpoints were started, and an
//     endpoint never gets ahead of its own transmitter.
//   * A sender waits while an endpoint it is linked to is more than kMaxLead samples behind.
//   * The endpoints cannot lock up as long as each of them sends a sample without waiting for that
//     sample or a later one to be received, and no thread that also receives sends more than
//     kMaxLead samples ahead of what it has received itself: it would wait for its own reads.
//   * An endpoint that stops or goes away is silent from its last sample on; the others go on.
//     After expect_restart() they wait for it instead, until it starts again or goes away.
//   * An endpoint that is started but neither sends nor receives holds the others up; there is no
//     time limit, because the result would then depend on the speed of the machine.
// In realtime mode nobody waits for anybody: a sample that was not sent in time is silence.
class ChannelHub {
 public:
  static constexpr uint32_t kMaxEndpoints = 64;
  static constexpr uint32_t kMaxLead = 454'528;  // samples; 19.7 slots at 46.08 MS/s

  static Result<std::shared_ptr<ChannelHub>> create(
      uint32_t endpoints, uint32_t sample_rate_hz, uint64_t seed,
      SlotClock::Mode mode = SlotClock::Mode::stepped);
  ~ChannelHub();

  // Before the first endpoint starts. Endpoints without a link do not hear each other. Values out
  // of range are reported by ChannelPort::attach().
  void set_link(uint32_t from, uint32_t to, const ChannelLink& link) noexcept;
  void add_fault(uint32_t endpoint, const Fault& fault) noexcept;
  // The endpoint may be stopped and started again: see above. Needed in stepped mode only.
  void expect_restart(uint32_t endpoint) noexcept;

  SlotClock::Mode mode() const noexcept { return mode_; }
  uint32_t sample_rate_hz() const noexcept { return sample_rate_hz_; }

 private:
  friend class ChannelPort;
  struct Endpoint;

  ChannelHub(uint32_t endpoints, uint32_t sample_rate_hz, uint64_t seed, SlotClock::Mode mode);
  Endpoint& endpoint(uint32_t index) noexcept;
  void require_setup() const noexcept;

  const SlotClock::Mode mode_;
  const uint32_t sample_rate_hz_;
  const uint64_t seed_;
  std::vector<std::unique_ptr<Endpoint>> endpoints_;
  std::string error_;  // first problem of the set-up
  std::atomic<bool> started_{false};
  AirTime air_;
};

enum class PortStatus : uint8_t {
  ok,
  stopped,
  overrun  // realtime: the ring moved on while this thread or a receiver was held up
};

// One endpoint of the hub, for a radio driver or a bridge to another process. One thread receives,
// one sends.
class ChannelPort {
 public:
  // Longest pieces for send() and receive().
  static constexpr uint32_t kMaxSamples = 1U << 17;

  static Result<ChannelPort> attach(std::shared_ptr<ChannelHub> hub, uint32_t endpoint);
  ChannelPort(ChannelPort&&) noexcept = default;
  ChannelPort& operator=(ChannelPort&&) = delete;
  ~ChannelPort();  // stops for good

  std::span<const Fault> faults() const noexcept;

  // Set-up thread. Returns the first sample to receive: `first`, or the next first + m * step that
  // the device can still reach (realtime) or that was not received before (stepped, restart).
  Result<SampleTime> start(SampleTime first, uint32_t step);

  // Any thread, also while the others are in a call: they return `stopped` before this returns.
  void stop() noexcept;
  bool is_started() const noexcept;

  // Receiving thread: the samples from t on. Stepped mode waits for them, realtime mode takes what
  // is there: call it once the last one is over.
  GSTACK_RT PortStatus receive(SampleTime t, std::span<cs16> out) noexcept;
  // Nothing before t will be received any more.
  GSTACK_RT void skip_to(SampleTime t) noexcept;

  // Sending thread. The samples [begin, end) are prepared with reserve(), filled piece by piece in
  // ascending order with put() and handed over with commit(). What was not put is silence, like
  // everything between the last end and begin.
  GSTACK_RT SampleTime sent() const noexcept;  // end of the last commit()
  GSTACK_RT PortStatus reserve(SampleTime begin, SampleTime end) noexcept;
  GSTACK_RT void put(SampleTime t, std::span<const cs16> samples) noexcept;
  GSTACK_RT void commit(SampleTime end) noexcept;

  // Realtime mode: when sample t is on air, and a pause that stop() ends early (false).
  GSTACK_RT int64_t mono_at(SampleTime t) const noexcept;
  GSTACK_RT bool sleep_until(int64_t mono_ns) noexcept;

 private:
  ChannelPort(std::shared_ptr<ChannelHub> hub, uint32_t index) noexcept;
  bool stepped() const noexcept;
  void stop(bool for_good) noexcept;

  std::shared_ptr<ChannelHub> hub_;
  uint32_t index_;
};

}  // namespace gstack::radio
