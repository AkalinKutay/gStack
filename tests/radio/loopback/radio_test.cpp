// The loopback driver behind the Radio interface: what a USB radio does to its user.

#include "radio/api/radio.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "common/rt/guard.h"
#include "common/time/slot_clock.h"
#include "radio/api/air_time.h"
#include "radio/loopback/channel_hub.h"
#include "tests/common/rt_guard/require.h"
#include "tests/radio/loopback/signals.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::radio {
namespace {

using Mode = SlotClock::Mode;

constexpr uint32_t kRate = 23'040'000;
constexpr int64_t kSlot = 11'520, kPacket = 1920;
constexpr SampleTime kFirst = -300;  // N_TA,offset at 23.04 MS/s
constexpr int64_t kSlots = 20;

RadioConfig config_for(uint32_t rate, uint32_t slot, uint32_t packet) {
  RadioConfig config;
  config.sample_rate_hz = rate;
  config.slot_samples = slot;
  config.samples_per_packet = packet;
  config.tx_min_lead_us = 100;
  return config;
}

std::unique_ptr<Radio> opened(const std::shared_ptr<ChannelHub>& hub, uint32_t endpoint,
                              const RadioConfig& config) {
  RadioEnv env;
  env.hub = hub;
  env.hub_endpoint = endpoint;
  env.time = hub->mode();
  std::unique_ptr<Radio> radio = make_radio("loopback", env).value();
  const Result<RadioCaps> caps = radio->open(config);
  EXPECT_TRUE(caps) << caps.error().message;
  EXPECT_EQ(caps.value().rx_packet_samples, config.samples_per_packet);
  EXPECT_EQ(caps.value().realtime, hub->mode() == Mode::realtime);
  return radio;
}

// The calls of the real-time threads, checked by rt_guard.
RxResult receive_from(Radio& radio, std::span<cs16> dst, int64_t deadline_ns) {
  const rt::RtScope scope;
  return radio.receive(dst, deadline_ns);
}
TxStatus transmit_to(Radio& radio, const TxChunk& chunk) {
  const rt::RtScope scope;
  return radio.transmit(chunk);
}
bool wait_event_of(Radio& radio, RadioEvent& event, uint32_t timeout_ms) {
  const rt::RtScope scope;
  return radio.wait_event(event, timeout_ms);
}

TxChunk full_slot(SampleTime time, std::span<const cs16> samples, bool continues = true) {
  return {time, samples, {{{0, static_cast<uint32_t>(samples.size())}, {}}}, 1, continues};
}

std::vector<RadioEvent> events_of(Radio& radio) {
  std::vector<RadioEvent> events;
  for (RadioEvent event{}; wait_event_of(radio, event, 0);) events.push_back(event);
  return events;
}

std::vector<SampleTime> times_of(const std::vector<RadioEvent>& events, RadioEventType type) {
  std::vector<SampleTime> times;
  for (const RadioEvent& event : events) {
    if (event.type == type) times.push_back(event.time);
  }
  return times;
}

// One radio in stepped mode that hears itself, with kSlots slots of white signal sent in advance,
// and the clock of a gNB around it.
class SteppedRadio : public testing::Test {
 protected:
  void add(FaultType type, SampleTime time, uint32_t samples = 1, uint32_t delay_ns = 0) {
    hub_->add_fault(0, {type, time, samples, delay_ns});
  }

  void start(SampleTime first = kFirst) {
    hub_->set_link(0, 0, {});
    radio_ = opened(hub_, 0, config_for(kRate, kSlot, kPacket));
    const Result<void> result = radio_->start(first);
    ASSERT_TRUE(result) << result.error().message;
    signal_ = white_samples(kSlot * kSlots, 10'000, 1);
    next_ = first;
  }

  std::span<const cs16> slot(int64_t n) const {
    return std::span(signal_).subspan(static_cast<size_t>(n * kSlot), kSlot);
  }
  std::vector<TxStatus> send_all() {
    std::vector<TxStatus> statuses;
    for (int64_t n = 0; n < kSlots; ++n) {
      statuses.push_back(transmit_to(*radio_, full_slot(n * kSlot, slot(n), n + 1 < kSlots)));
    }
    return statuses;
  }

  // Receives a packet as radio-rx of platform.md 3.5 does and keeps the clock and the ticks.
  RxResult receive() {
    packet_.assign(kPacket, cs16{1, 2});
    const RxResult r = receive_from(*radio_, packet_, clock_->slot_start_ns(next_tick_) + 250'000);
    if (r.status == RxStatus::ok || r.status == RxStatus::gap) {
      EXPECT_EQ(r.time, next_);
      next_ = r.time + kPacket;
      clock_->observe(next_);
      while (next_ >= next_tick_ * kSlot - 300) ++next_tick_;
    } else {
      EXPECT_EQ(packet_, std::vector<cs16>(kPacket, cs16{1, 2}));  // untouched
      if (r.status == RxStatus::timeout) ++next_tick_;
      if (r.status == RxStatus::restarted) next_ = r.time;
    }
    return r;
  }

  // The samples that must be in packet_, received from t on.
  bool holds_signal(SampleTime t) const {
    for (size_t k = 0; k < kPacket; ++k) {
      const SampleTime at = t + static_cast<SampleTime>(k);
      if (packet_[k] != (at < 0 ? cs16{} : signal_[static_cast<size_t>(at)])) return false;
    }
    return true;
  }
  bool silent() const { return packet_ == std::vector<cs16>(kPacket); }

  std::shared_ptr<ChannelHub> hub_ = ChannelHub::create(1, kRate, 1).value();
  std::unique_ptr<SlotClock> clock_ = std::make_unique<SlotClock>(Mode::stepped, kRate, kSlot, 0);
  std::unique_ptr<Radio> radio_;
  std::vector<cs16> signal_, packet_;
  SampleTime next_ = 0;
  int64_t next_tick_ = 1;
};

TEST_F(SteppedRadio, DeliversPacketsWithoutGaps) {
  start();
  EXPECT_EQ(send_all(), std::vector<TxStatus>(kSlots, TxStatus::ok));
  for (SampleTime t = kFirst; t < 100'000; t += kPacket) {
    const RxResult r = receive();
    ASSERT_EQ(r.status, RxStatus::ok);
    ASSERT_EQ(r.time, t);
    ASSERT_EQ(r.lost_samples, 0U);
    ASSERT_TRUE(holds_signal(t)) << t;
  }
  EXPECT_EQ(events_of(*radio_).size(), 1U);  // the end of the only burst
}

TEST_F(SteppedRadio, OnlyActiveRangesAreOnAir) {
  start();
  // Two bursts in one slot, and one that begins in it and goes on in the next.
  TxChunk chunk{0, slot(0), {{{0, 1000}, {5000, 5001}}}, 2, false};
  EXPECT_EQ(transmit_to(*radio_, chunk), TxStatus::ok);
  chunk = {kSlot, slot(1), {{{11'000, kSlot}, {}}}, 1, true};
  EXPECT_EQ(transmit_to(*radio_, chunk), TxStatus::ok);
  chunk = {2 * kSlot, slot(2), {{{0, 230}, {}}}, 1, false};
  EXPECT_EQ(transmit_to(*radio_, chunk), TxStatus::ok);
  chunk = {3 * kSlot, slot(3), {}, 0, false};
  EXPECT_EQ(transmit_to(*radio_, chunk), TxStatus::ok);
  for (int packet = 0; packet < 20; ++packet) {
    const RxResult r = receive();
    ASSERT_EQ(r.status, RxStatus::ok);
    for (size_t k = 0; k < kPacket; ++k) {
      const SampleTime t = r.time + static_cast<SampleTime>(k);
      const bool on_air = (t >= 0 && t < 1000) || t == 5000 || (t >= 22'520 && t < 23'270);
      ASSERT_EQ(packet_[k], on_air ? signal_[static_cast<size_t>(t)] : cs16{}) << t;
    }
  }
  EXPECT_EQ(times_of(events_of(*radio_), RadioEventType::burst_ack),
            (std::vector<SampleTime>{1000, 5001, 23'270}));
}

TEST_F(SteppedRadio, GapLosesWholePackets) {
  // The second and third packet: [1620, 3540) and [3540, 5460).
  add(FaultType::rx_gap, 1700, 1900);
  start();
  send_all();
  EXPECT_EQ(receive().status, RxStatus::ok);
  for (const SampleTime t : {SampleTime{1620}, SampleTime{3540}}) {
    const RxResult r = receive();
    EXPECT_EQ(r.status, RxStatus::gap);
    EXPECT_EQ(r.time, t);
    EXPECT_EQ(r.lost_samples, kPacket);
    EXPECT_TRUE(silent());
  }
  EXPECT_EQ(receive().status, RxStatus::ok);
  EXPECT_TRUE(holds_signal(5460));
  EXPECT_EQ(times_of(events_of(*radio_), RadioEventType::rx_sequence_error),
            std::vector<SampleTime>{1620});  // one event per gap
}

TEST_F(SteppedRadio, GapLosesWholePacketsInShorterReadsToo) {
  add(FaultType::rx_gap, 1700, 1);  // in the first half of packet [1620, 3540)
  start();
  send_all();
  std::vector<cs16> half(kPacket / 2);
  for (const RxStatus expected :
       {RxStatus::ok, RxStatus::ok, RxStatus::gap, RxStatus::gap, RxStatus::ok}) {
    const RxResult r = receive_from(*radio_, half, 0);
    EXPECT_EQ(r.status, expected) << r.time;
    EXPECT_EQ(r.lost_samples, expected == RxStatus::gap ? half.size() : 0U) << r.time;
  }
  EXPECT_EQ(times_of(events_of(*radio_), RadioEventType::rx_sequence_error),
            std::vector<SampleTime>{1620});
}

TEST_F(SteppedRadio, GapInsideOfALongerReadIsCounted) {
  add(FaultType::rx_gap, 1700, 1);
  start();
  send_all();
  std::vector<cs16> samples(3 * kPacket);
  const RxResult r = receive_from(*radio_, samples, 0);
  EXPECT_EQ(r.status, RxStatus::gap);
  EXPECT_EQ(r.lost_samples, kPacket);
  for (size_t k = 300; k < samples.size(); ++k) {
    const bool lost = k >= kPacket && k < 2 * kPacket;
    ASSERT_EQ(samples[k], lost ? cs16{} : signal_[k - 300]) << k;
  }
}

// Ticks 2 ... 5 end at 1.25, 1.75, 2.25 and 2.75 ms; the packet that ends at sample 13 140
// (0.570 ms) comes 2.2 ms late, at 2.770 ms.
TEST_F(SteppedRadio, DelayedPacketTimesOutUntilItArrives) {
  add(FaultType::rx_delay, 11'220, 1, 2'200'000);
  start();
  send_all();
  for (int packet = 0; packet < 6; ++packet) EXPECT_EQ(receive().status, RxStatus::ok);
  EXPECT_EQ(next_tick_, 2);
  for (int tick = 2; tick <= 5; ++tick) {
    const RxResult r = receive();
    EXPECT_EQ(r.status, RxStatus::timeout) << tick;
    EXPECT_EQ(r.time, 11'220);
  }
  EXPECT_EQ(receive().status, RxStatus::ok);
  EXPECT_TRUE(holds_signal(11'220));
  EXPECT_EQ(receive().status, RxStatus::ok);  // the packets behind it are here already
  EXPECT_TRUE(holds_signal(13'140));
}

// Lost from packet [11 220, 13 140) to sample 41 320. The stream goes on at the next boundary,
// -300 + 4 * 11 520 = 45 780; its first packet is complete at 47 700 (2.070 ms), after the limits
// of the ticks 2 and 3 (1.25 and 1.75 ms) and before that of tick 4.
TEST_F(SteppedRadio, OverflowRestartsAtASlotBoundary) {
  add(FaultType::rx_overflow, 11'320, 30'000);
  start();
  send_all();
  for (int packet = 0; packet < 6; ++packet) EXPECT_EQ(receive().status, RxStatus::ok);
  EXPECT_EQ(receive().status, RxStatus::timeout);
  EXPECT_EQ(receive().status, RxStatus::timeout);
  const RxResult r = receive();
  EXPECT_EQ(r.status, RxStatus::restarted);
  EXPECT_EQ(r.time, 45'780);
  EXPECT_EQ(receive().status, RxStatus::ok);
  EXPECT_TRUE(holds_signal(45'780));
  EXPECT_EQ(times_of(events_of(*radio_), RadioEventType::rx_overflow),
            std::vector<SampleTime>{11'320});
}

TEST_F(SteppedRadio, ShortOverflowIsReportedAtOnce) {
  add(FaultType::rx_overflow, 11'320, 5760);  // to 17 080; the next boundary is 22 740
  start();
  send_all();
  for (int packet = 0; packet < 6; ++packet) EXPECT_EQ(receive().status, RxStatus::ok);
  const RxResult r = receive();
  EXPECT_EQ(r.status, RxStatus::restarted);
  EXPECT_EQ(r.time, 22'740);
  EXPECT_EQ(receive().status, RxStatus::ok);
  EXPECT_TRUE(holds_signal(22'740));
}

TEST_F(SteppedRadio, LateSlotIsNotSent) {
  add(FaultType::tx_late, 2 * kSlot + 5);
  start();
  std::vector<TxStatus> expected(kSlots, TxStatus::ok);
  expected[2] = TxStatus::late;
  EXPECT_EQ(send_all(), expected);
  // The burst ran dry at the start of the slot.
  EXPECT_EQ(times_of(events_of(*radio_), RadioEventType::tx_underflow),
            std::vector<SampleTime>{2 * kSlot});
  while (next_ + kPacket < 4 * kSlot) {
    const RxResult r = receive();
    ASSERT_EQ(r.status, RxStatus::ok);
    for (size_t k = 0; k < kPacket; ++k) {
      const SampleTime t = r.time + static_cast<SampleTime>(k);
      const bool on_air = t >= 0 && t / kSlot != 2;
      ASSERT_EQ(packet_[k], on_air ? signal_[static_cast<size_t>(t)] : cs16{}) << t;
    }
  }
}

TEST_F(SteppedRadio, TimeThatWasSentAlreadyIsLate) {
  start();
  EXPECT_EQ(transmit_to(*radio_, full_slot(0, slot(0))), TxStatus::ok);
  EXPECT_EQ(transmit_to(*radio_, full_slot(kSlot / 2, slot(1))), TxStatus::late);
  EXPECT_EQ(transmit_to(*radio_, full_slot(2 * kSlot, slot(2))), TxStatus::ok);
  for (int packet = 0; packet < 17; ++packet) {
    const RxResult r = receive();
    ASSERT_EQ(r.status, RxStatus::ok);
    for (size_t k = 0; k < kPacket; ++k) {
      const SampleTime t = r.time + static_cast<SampleTime>(k);
      const bool on_air = t >= 0 && t / kSlot != 1;
      ASSERT_EQ(packet_[k], on_air ? signal_[static_cast<size_t>(t)] : cs16{}) << t;
    }
  }
}

// Packets of a slot begin at multiples of 1920 from its start, so packet p of the stream begins at
// p * 1920. The expected events and losses are those of new_tx_control.v in UHD 4.11.
class DeviceTransmitter : public SteppedRadio {
 protected:
  using Times = std::vector<SampleTime>;

  // Four slots; bursts of one slot each, or one burst over all of them.
  void run(bool one_burst) {
    start();
    for (int64_t n = 0; n < 4; ++n) {
      EXPECT_EQ(transmit_to(*radio_, full_slot(n * kSlot, slot(n), one_burst && n < 3)),
                TxStatus::ok);  // the host cannot know
    }
    events_ = events_of(*radio_);
  }
  Times times(RadioEventType type) const { return times_of(events_, type); }
  static Times packets(std::initializer_list<int64_t> numbers) {
    Times begin;
    for (const int64_t n : numbers) begin.push_back(n * kPacket);
    return begin;
  }
  void expect_lost(const std::vector<int64_t>& lost) {
    std::vector<cs16> samples(4 * kSlot + 300);
    ASSERT_EQ(receive_from(*radio_, samples, 0).status, RxStatus::ok);
    for (int64_t p = 0; p < 4 * kSlot / kPacket; ++p) {
      const bool silent = std::find(lost.begin(), lost.end(), p) != lost.end();
      for (int64_t t = p * kPacket; t < (p + 1) * kPacket; ++t) {
        const auto at = static_cast<size_t>(t);
        ASSERT_EQ(samples[at + 300], silent ? cs16{} : signal_[at]) << "packet " << p;
      }
    }
  }

  std::vector<RadioEvent> events_;
};

TEST_F(DeviceTransmitter, EveryLatePacketIsReported) {
  add(FaultType::tx_time_error, kSlot + 100, 2000);
  run(true);
  EXPECT_EQ(times(RadioEventType::tx_late), packets({6, 7}));
  EXPECT_EQ(times(RadioEventType::burst_ack), packets({24}));
  EXPECT_EQ(events_.size(), 3U);
  expect_lost({6, 7});
}

TEST_F(DeviceTransmitter, UnderrunDropsItsFirstPacketInSilence) {
  add(FaultType::tx_underflow, 13 * kPacket, 3 * kPacket);
  add(FaultType::tx_underflow, 20 * kPacket);
  run(true);
  EXPECT_EQ(times(RadioEventType::tx_underflow), packets({13, 20}));
  EXPECT_EQ(times(RadioEventType::tx_late), packets({14, 15}));
  EXPECT_EQ(events_.size(), 5U);  // and the end of the burst
  expect_lost({13, 14, 15, 20});
}

TEST_F(DeviceTransmitter, OutsideOfABurstThereIsNoUnderrun) {
  add(FaultType::tx_underflow, kSlot, 2 * kPacket);  // the first packets of a burst
  run(false);
  EXPECT_EQ(times(RadioEventType::tx_underflow), Times());
  EXPECT_EQ(times(RadioEventType::tx_late), packets({6, 7}));
  EXPECT_EQ(times(RadioEventType::burst_ack), packets({6, 12, 18, 24}));
  expect_lost({6, 7});
}

TEST_F(DeviceTransmitter, PacketLostOnUsbCostsTheNextOneToo) {
  add(FaultType::tx_sequence_error, 8 * kPacket);
  add(FaultType::tx_sequence_error, 3 * kSlot - 1, 2);  // packets 17 and 18, in two slots
  run(true);
  EXPECT_EQ(times(RadioEventType::tx_sequence_error), packets({8, 17}));
  EXPECT_EQ(events_.size(), 3U);
  expect_lost({8, 9, 17, 18, 19});
}

TEST_F(DeviceTransmitter, LossOfTheFirstPacketIsNoticedWithTheSecond) {
  add(FaultType::tx_sequence_error, kSlot);
  run(false);
  EXPECT_EQ(times(RadioEventType::tx_sequence_error), packets({7}));
  EXPECT_EQ(times(RadioEventType::burst_ack), packets({6, 12, 18, 24}));
  expect_lost({6, 7});
}

TEST_F(DeviceTransmitter, BurstWithoutItsLastPacketIsNotAcknowledged) {
  add(FaultType::tx_time_error, 2 * kSlot - 1);  // packet 11 ends the second burst
  run(false);
  EXPECT_EQ(times(RadioEventType::tx_late), packets({11}));
  EXPECT_EQ(times(RadioEventType::burst_ack), packets({6, 18, 24}));
  expect_lost({11});
}

TEST_F(DeviceTransmitter, LateLastPacketRunsTheBurstDry) {
  add(FaultType::tx_underflow, 2 * kSlot - 1);
  run(false);
  EXPECT_EQ(times(RadioEventType::tx_underflow), packets({11}));
  EXPECT_EQ(times(RadioEventType::burst_ack), packets({6, 18, 24}));
  expect_lost({11});
}

// Without its last packet the burst never ends. The device waits for more, runs dry and then drops
// what comes next: the first packet of the following burst, without an event.
TEST_F(DeviceTransmitter, LostEndOfABurstCostsTheStartOfTheNextOne) {
  add(FaultType::tx_sequence_error, 2 * kSlot - 1);
  run(false);
  EXPECT_EQ(times(RadioEventType::tx_underflow), packets({11}));
  EXPECT_EQ(times(RadioEventType::tx_sequence_error), Times());
  EXPECT_EQ(times(RadioEventType::burst_ack), packets({6, 18, 24}));
  expect_lost({11, 12});
}

// The same if the caller announces more samples than it sends.
TEST_F(DeviceTransmitter, AbandonedBurstRunsDry) {
  start();
  EXPECT_EQ(transmit_to(*radio_, full_slot(0, slot(0), true)), TxStatus::ok);
  EXPECT_EQ(transmit_to(*radio_, {kSlot, slot(1), {}, 0, false}), TxStatus::ok);
  EXPECT_EQ(transmit_to(*radio_, full_slot(2 * kSlot, slot(2), true)), TxStatus::ok);
  EXPECT_EQ(transmit_to(*radio_, full_slot(3 * kSlot, slot(3), false)), TxStatus::ok);
  events_ = events_of(*radio_);
  EXPECT_EQ(times(RadioEventType::tx_underflow), packets({6}));
  EXPECT_EQ(events_.size(), 2U);
  expect_lost({6, 7, 8, 9, 10, 11, 12});
}

// The contract of Radio: `late` costs its own slot only, also in the middle of a burst.
TEST_F(DeviceTransmitter, LateSlotLeavesTheNextOneAlone) {
  add(FaultType::tx_late, kSlot);
  start();
  EXPECT_EQ(transmit_to(*radio_, full_slot(0, slot(0), true)), TxStatus::ok);
  EXPECT_EQ(transmit_to(*radio_, full_slot(kSlot, slot(1), true)), TxStatus::late);
  EXPECT_EQ(transmit_to(*radio_, full_slot(2 * kSlot, slot(2), true)), TxStatus::ok);
  EXPECT_EQ(transmit_to(*radio_, full_slot(3 * kSlot, slot(3), false)), TxStatus::ok);
  events_ = events_of(*radio_);
  EXPECT_EQ(times(RadioEventType::tx_underflow), packets({6}));
  EXPECT_EQ(times(RadioEventType::burst_ack), packets({24}));
  EXPECT_EQ(events_.size(), 2U);
  expect_lost({6, 7, 8, 9, 10, 11});
}

// The packet that ends the burst instead of the late slot is the one that the device drops after an
// error, and it counts on from the number of that packet.
TEST_F(DeviceTransmitter, LateSlotAfterALostPacketLeavesTheNextOneAlone) {
  add(FaultType::tx_sequence_error, kSlot - 1);  // the last packet before the late slot
  add(FaultType::tx_late, kSlot);
  start();
  EXPECT_EQ(transmit_to(*radio_, full_slot(0, slot(0), true)), TxStatus::ok);
  EXPECT_EQ(transmit_to(*radio_, full_slot(kSlot, slot(1), true)), TxStatus::late);
  EXPECT_EQ(transmit_to(*radio_, full_slot(2 * kSlot, slot(2), true)), TxStatus::ok);
  EXPECT_EQ(transmit_to(*radio_, full_slot(3 * kSlot, slot(3), false)), TxStatus::ok);
  events_ = events_of(*radio_);
  EXPECT_EQ(times(RadioEventType::tx_underflow), packets({5}));
  EXPECT_EQ(times(RadioEventType::burst_ack), packets({24}));
  EXPECT_EQ(events_.size(), 2U);
  expect_lost({5, 6, 7, 8, 9, 10, 11});
}

TEST_F(DeviceTransmitter, LateSlotAfterALostStartOfTheBurstLeavesTheNextOneAlone) {
  add(FaultType::tx_sequence_error, 0, kSlot);
  add(FaultType::tx_late, kSlot);
  start();
  EXPECT_EQ(transmit_to(*radio_, full_slot(0, slot(0), true)), TxStatus::ok);
  EXPECT_EQ(transmit_to(*radio_, full_slot(kSlot, slot(1), true)), TxStatus::late);
  EXPECT_EQ(transmit_to(*radio_, full_slot(2 * kSlot, slot(2), true)), TxStatus::ok);
  EXPECT_EQ(transmit_to(*radio_, full_slot(3 * kSlot, slot(3), false)), TxStatus::ok);
  events_ = events_of(*radio_);
  // The device is idle: the first number that it sees is the one of the packet at slot 1.
  EXPECT_EQ(times(RadioEventType::tx_sequence_error), packets({6}));
  EXPECT_EQ(times(RadioEventType::burst_ack), packets({24}));
  EXPECT_EQ(events_.size(), 2U);
  expect_lost({0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11});
}

TEST_F(DeviceTransmitter, LateSlotAfterABurstThatRanDryLeavesTheNextOneAlone) {
  add(FaultType::tx_sequence_error, kSlot - 1, kSlot + 1);  // the end of slot 0 and all of slot 1
  add(FaultType::tx_late, 2 * kSlot);
  start();
  EXPECT_EQ(transmit_to(*radio_, full_slot(0, slot(0), false)), TxStatus::ok);
  EXPECT_EQ(transmit_to(*radio_, full_slot(kSlot, slot(1), true)), TxStatus::ok);
  EXPECT_EQ(transmit_to(*radio_, full_slot(2 * kSlot, slot(2), true)), TxStatus::late);
  EXPECT_EQ(transmit_to(*radio_, full_slot(3 * kSlot, slot(3), false)), TxStatus::ok);
  events_ = events_of(*radio_);
  EXPECT_EQ(times(RadioEventType::tx_underflow), packets({5}));
  EXPECT_EQ(times(RadioEventType::burst_ack), packets({24}));
  EXPECT_EQ(events_.size(), 2U);
  expect_lost({5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17});
}

TEST_F(DeviceTransmitter, PacketThatIsDroppedAfterAnErrorHidesALostOne) {
  add(FaultType::tx_sequence_error, 2 * kSlot - 1, 2);  // packets 11, the end of a burst, and 12
  run(false);
  EXPECT_EQ(times(RadioEventType::tx_underflow), packets({11}));
  EXPECT_EQ(times(RadioEventType::tx_sequence_error), Times());
  EXPECT_EQ(times(RadioEventType::burst_ack), packets({6, 18, 24}));
  expect_lost({11, 12, 13});
}

TEST_F(SteppedRadio, BurstThatBeginsInsideOfAPacketKeepsTheGrid) {
  add(FaultType::tx_time_error, 1950);  // packet 1 of the slot, the second one of the burst
  start();
  const TxChunk chunk{0, slot(0), {{{1000, 5000}, {}}}, 1, false};
  EXPECT_EQ(transmit_to(*radio_, chunk), TxStatus::ok);
  EXPECT_EQ(times_of(events_of(*radio_), RadioEventType::tx_late), std::vector<SampleTime>{1920});
  std::vector<cs16> samples(5000);
  EXPECT_EQ(receive_from(*radio_, samples, 0).status, RxStatus::ok);
  for (size_t k = 0; k < samples.size(); ++k) {
    const SampleTime t = kFirst + static_cast<SampleTime>(k);
    const bool on_air = (t >= 1000 && t < 1920) || (t >= 3840 && t < 5000);
    ASSERT_EQ(samples[k], on_air ? signal_[static_cast<size_t>(t)] : cs16{}) << t;
  }
}

TEST_F(SteppedRadio, UnlockedReferenceIsAnEvent) {
  add(FaultType::ref_unlocked, 2000);
  add(FaultType::lo_unlocked, kFirst);
  start();
  send_all();
  receive();
  EXPECT_EQ(times_of(events_of(*radio_), RadioEventType::lo_unlocked),
            std::vector<SampleTime>{kFirst});
  receive();
  EXPECT_EQ(times_of(events_of(*radio_), RadioEventType::ref_unlocked),
            std::vector<SampleTime>{2000});
}

TEST_F(SteppedRadio, DeviceErrorEndsWithARestart) {
  add(FaultType::device_error, 2 * kSlot + 7, 3 * kSlot);
  hub_->expect_restart(0);
  start();
  EXPECT_EQ(transmit_to(*radio_, full_slot(0, slot(0))), TxStatus::ok);
  EXPECT_EQ(transmit_to(*radio_, full_slot(kSlot, slot(1))), TxStatus::ok);
  EXPECT_EQ(transmit_to(*radio_, full_slot(2 * kSlot, slot(2))), TxStatus::device_error);
  for (int packet = 0; packet < 12; ++packet) EXPECT_EQ(receive().status, RxStatus::ok);
  EXPECT_EQ(receive().status, RxStatus::device_error);
  EXPECT_EQ(receive().status, RxStatus::device_error);
  radio_->stop();
  EXPECT_EQ(receive().status, RxStatus::stopped);

  EXPECT_TRUE(radio_->open(config_for(kRate, kSlot, kPacket)));
  const Result<void> early = radio_->start(3 * kSlot + kFirst);  // still broken
  ASSERT_FALSE(early);
  EXPECT_EQ(early.error().code, Errc::io_error);
  ASSERT_TRUE(radio_->start(6 * kSlot + kFirst));
  EXPECT_EQ(transmit_to(*radio_, full_slot(6 * kSlot, slot(6))), TxStatus::ok);
  next_ = 6 * kSlot + kFirst;
  EXPECT_EQ(receive().status, RxStatus::ok);
  EXPECT_TRUE(
      std::all_of(packet_.begin(), packet_.begin() + 300, [](cs16 x) { return x == cs16{}; }));
  EXPECT_TRUE(std::equal(packet_.begin() + 300, packet_.end(), slot(6).begin()));
}

TEST_F(SteppedRadio, CalibratedOffsetMovesTheReceiver) {
  // A device whose signal needs 57 samples from the transmitter to the receiver.
  ChannelLink link;
  link.delay_samples = 57;
  start(0);
  radio_.reset();
  hub_ = ChannelHub::create(1, kRate, 1).value();
  hub_->set_link(0, 0, link);
  RadioConfig config = config_for(kRate, kSlot, kPacket);
  config.tx_rx_offset_samples = 57;
  radio_ = opened(hub_, 0, config);
  ASSERT_TRUE(radio_->start(kFirst));
  send_all();
  next_ = kFirst;
  EXPECT_EQ(receive().status, RxStatus::ok);
  EXPECT_TRUE(holds_signal(kFirst));
}

TEST_F(SteppedRadio, StopEndsAWaitingReceiver) {
  start();
  std::atomic<bool> done{false};
  RxStatus status = RxStatus::ok;
  std::thread receiver([&] {
    std::vector<cs16> samples(kPacket);
    status = receive_from(*radio_, samples, 0).status;  // nothing was sent: no time limit
    done = true;
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  EXPECT_FALSE(done);
  radio_->stop();
  receiver.join();
  EXPECT_EQ(status, RxStatus::stopped);
  EXPECT_EQ(transmit_to(*radio_, full_slot(0, slot(0))), TxStatus::stopped);
}

TEST_F(SteppedRadio, WaitEventEndsInTime) {
  start();
  RadioEvent event{};
  const int64_t before = monotonic_ns();
  EXPECT_FALSE(wait_event_of(*radio_, event, 20));
  EXPECT_GE(monotonic_ns() - before, 20'000'000);
  std::thread sender([&] { transmit_to(*radio_, full_slot(0, slot(0), false)); });
  EXPECT_TRUE(wait_event_of(*radio_, event, 60'000));
  EXPECT_EQ(event.type, RadioEventType::burst_ack);
  EXPECT_EQ(event.time, kSlot);
  sender.join();
}

struct PairLog {
  std::vector<cs16> heard_by_ue, heard_by_gnb;
  std::vector<std::pair<RxStatus, SampleTime>> gnb_results;
  std::vector<SampleTime> gnb_events;
  friend bool operator==(const PairLog&, const PairLog&) = default;
};

// A gNB with an overflow, a lost packet and a device error, and a UE. Each has its own thread that
// sends slot n and then receives it; `jitter` disturbs their timing.
PairLog run_faulty_pair(uint32_t jitter) {
  constexpr int64_t kLast = 24;
  const std::shared_ptr<ChannelHub> hub = ChannelHub::create(2, kRate, 3).value();
  ChannelLink link;
  link.noise_dbfs = -40;
  hub->set_link(0, 1, link);
  hub->set_link(1, 0, link);
  hub->expect_restart(0);
  hub->add_fault(0, {FaultType::rx_overflow, 30'000, 9000});
  hub->add_fault(0, {FaultType::tx_time_error, 50'000, 100});
  hub->add_fault(0, {FaultType::device_error, 9 * kSlot + 100});
  const RadioConfig config = config_for(kRate, kSlot, kPacket);
  std::unique_ptr<Radio> gnb = opened(hub, 0, config), ue = opened(hub, 1, config);
  const std::vector<cs16> signal = white_samples(kSlot, 10'000, 9);
  const auto pause = [jitter](int64_t n) {
    if (jitter != 0) std::this_thread::sleep_for(std::chrono::microseconds(n * jitter % 1500));
  };

  PairLog log;
  std::thread gnb_thread([&] {
    std::vector<cs16> packet(kPacket);
    int64_t n = 0;
    SampleTime next = kFirst;
    while (n < kLast) {
      ASSERT_TRUE(gnb->start(next));
      bool broken = false;
      for (; n < kLast && !broken; ++n) {
        pause(n);
        broken = transmit_to(*gnb, full_slot(n * kSlot, signal)) == TxStatus::device_error;
        while (!broken && next < (n + 1) * kSlot + kFirst) {
          const RxResult r = receive_from(*gnb, packet, (n + 9) * 500'000);
          log.gnb_results.emplace_back(r.status, r.time);
          broken = r.status == RxStatus::device_error;
          next = r.status == RxStatus::restarted ? r.time : r.time + kPacket;
          if (r.status == RxStatus::ok) {
            log.heard_by_gnb.insert(log.heard_by_gnb.end(), packet.begin(), packet.end());
          }
        }
      }
      gnb->stop();
      pause(7);
      n += broken ? 2 : 0;  // the device is away for the slots 9, 10 and 11
      next = n * kSlot + kFirst;
    }
    for (const RadioEvent& event : events_of(*gnb)) log.gnb_events.push_back(event.time);
    gnb.reset();  // the UE need not wait any more
  });
  log.heard_by_ue.resize(kSlot * kLast);
  EXPECT_TRUE(ue->start(0));
  for (int64_t n = 0; n < kLast; ++n) {
    pause(kLast - n);
    EXPECT_EQ(transmit_to(*ue, full_slot(n * kSlot, signal)), TxStatus::ok);
    EXPECT_EQ(receive_from(
                  *ue, std::span(log.heard_by_ue).subspan(static_cast<size_t>(n * kSlot), kSlot), 0)
                  .status,
              RxStatus::ok);
  }
  gnb_thread.join();
  return log;
}

TEST(SteppedPair, FaultsAndRestartAreDeterministic) {
  const PairLog log = run_faulty_pair(0);
  EXPECT_EQ(run_faulty_pair(97), log);
  EXPECT_EQ(run_faulty_pair(501), log);

  // The UE hears noise of -40 dBFS while the gNB is away, and a signal else.
  for (int64_t n = 0; n < 24; ++n) {
    const double level =
        energy(std::span(log.heard_by_ue).subspan(static_cast<size_t>(n * kSlot), kSlot)) / kSlot;
    if (n >= 9 && n < 12) {
      EXPECT_NEAR(level, 32'768.0 * 32'768 * 1e-4, 6000) << n;
    } else {
      EXPECT_GT(level, 5e7) << n;  // 2 * 10^8 / 3, and one packet of six is lost in slot 4
    }
  }
  const std::pair<RxStatus, SampleTime> restarted{RxStatus::restarted, 45'780};
  EXPECT_EQ(std::count(log.gnb_results.begin(), log.gnb_results.end(), restarted), 1);
}

// --- Realtime mode ---------------------------------------------------------------------------

// Slow enough that a busy machine does not disturb it: slots of 5 ms, buffers of over 300 ms.
constexpr uint32_t kSlowRate = 500'000;
constexpr int64_t kSlowSlot = 2500;

class RealtimeRadio : public testing::Test {
 protected:
  void SetUp() override {
    hub_->set_link(0, 1, {});
    gnb_ = opened(hub_, 0, config_for(kSlowRate, kSlowSlot, kSlowSlot));
    ue_ = opened(hub_, 1, config_for(kSlowRate, kSlowSlot, kSlowSlot));
  }
  std::span<const cs16> slot(int64_t n) const {
    return std::span(signal_).subspan(static_cast<size_t>(n * kSlowSlot), kSlowSlot);
  }
  static constexpr int64_t kNoLimit = int64_t{1} << 62;

  std::shared_ptr<ChannelHub> hub_ = ChannelHub::create(2, kSlowRate, 1, Mode::realtime).value();
  std::unique_ptr<Radio> gnb_, ue_;
  std::vector<cs16> signal_ = white_samples(kSlowSlot * 40, 10'000, 2);
  std::vector<cs16> packet_ = std::vector<cs16>(kSlowSlot);
};

TEST_F(RealtimeRadio, SamplesArriveAtTheirTime) {
  const int64_t before = monotonic_ns();
  ASSERT_TRUE(ue_->start(0));
  // The first packet is there: 5 ms of signal, and 1 ms until it begins.
  EXPECT_GE(monotonic_ns(), before + 6'000'000);
  ASSERT_TRUE(gnb_->start(10'000));  // returns after slot 4; slot 20 is far ahead
  for (int64_t n = 20; n < 40; ++n) {
    EXPECT_EQ(transmit_to(*gnb_, full_slot(n * kSlowSlot, slot(n))), TxStatus::ok);
  }
  for (int64_t n = 0; n < 40; ++n) {
    const RxResult r = receive_from(*ue_, packet_, kNoLimit);
    ASSERT_EQ(r.status, RxStatus::ok);
    ASSERT_EQ(r.time, n * kSlowSlot);
    ASSERT_GE(monotonic_ns(), before + 1'000'000 + (n + 1) * 5'000'000);
    ASSERT_EQ(packet_, n < 20 ? std::vector<cs16>(kSlowSlot)
                              : std::vector<cs16>(slot(n).begin(), slot(n).end()));
  }
}

TEST_F(RealtimeRadio, DeadlineEndsTheWait) {
  ASSERT_TRUE(ue_->start(0));
  EXPECT_EQ(receive_from(*ue_, packet_, 0).status, RxStatus::ok);  // start() waited for this one
  packet_.assign(kSlowSlot, cs16{3, 4});
  std::vector<cs16> long_read(20 * kSlowSlot, cs16{3, 4});
  const int64_t deadline = monotonic_ns() + 10'000'000;
  const RxResult r = receive_from(*ue_, long_read, deadline);  // complete in 100 ms only
  EXPECT_EQ(r.status, RxStatus::timeout);
  EXPECT_EQ(r.time, kSlowSlot);
  EXPECT_GE(monotonic_ns(), deadline);
  EXPECT_EQ(long_read, std::vector<cs16>(20 * kSlowSlot, cs16{3, 4}));
  EXPECT_EQ(receive_from(*ue_, packet_, kNoLimit).time, kSlowSlot);  // nothing was skipped
}

TEST_F(RealtimeRadio, SlotThatIsNoLongerAheadIsLate) {
  ASSERT_TRUE(gnb_->start(0));  // returns at the end of slot 0
  EXPECT_EQ(transmit_to(*gnb_, full_slot(0, slot(0))), TxStatus::late);
  EXPECT_EQ(transmit_to(*gnb_, full_slot(30 * kSlowSlot, slot(30))), TxStatus::ok);
}

// transmit() begins a few microseconds before the time on air and copies 400 KB: it is on time when
// it looks at the clock, and too late when it is done.
TEST(RealtimeRadioEvents, SlotThatMissesItsTimeOnTheWayIsAnEvent) {
  constexpr uint32_t kFastRate = 50'000'000;
  constexpr int64_t kLongSlot = 100'000;
  const std::shared_ptr<ChannelHub> hub =
      ChannelHub::create(2, kFastRate, 1, Mode::realtime).value();
  RadioConfig config = config_for(kFastRate, kLongSlot, kLongSlot);
  config.tx_min_lead_us = 0;
  const std::unique_ptr<Radio> radio = opened(hub, 0, config);
  const ChannelPort observer = ChannelPort::attach(hub, 1).value();
  ASSERT_TRUE(radio->start(0));
  const std::vector<cs16> samples = white_samples(kLongSlot, 1000, 1);
  std::vector<SampleTime> missed;
  for (int64_t n = 3; missed.empty(); ++n) {  // a thread that wakes up too late tries again
    while (observer.mono_at(n * kLongSlot) < monotonic_ns() + 100'000) ++n;
    while (monotonic_ns() < observer.mono_at(n * kLongSlot) - 5000) {
    }
    const TxStatus status = transmit_to(*radio, full_slot(n * kLongSlot, samples, false));
    missed = times_of(events_of(*radio), RadioEventType::tx_late);
    if (status == TxStatus::late) {
      EXPECT_TRUE(missed.empty());
    } else {
      EXPECT_EQ(status, TxStatus::ok);
      EXPECT_EQ(missed, std::vector<SampleTime>{n * kLongSlot});
    }
  }
}

// A receiver that is held up inside of a read keeps the sender out of the ring. The slot is late
// then, and as always the next one is not.
TEST(RealtimeRadioEvents, SlotThatFindsNoRoomInTheRingIsLate) {
  const std::shared_ptr<ChannelHub> hub =
      ChannelHub::create(3, kSlowRate, 1, Mode::realtime).value();
  ChannelLink noisy;
  noisy.noise_dbfs = -50;  // makes the reads of endpoint 1 long
  hub->set_link(0, 1, noisy);
  hub->set_link(0, 2, {});
  const std::unique_ptr<Radio> radio = opened(hub, 0, config_for(kSlowRate, kSlowSlot, kSlowSlot));
  ChannelPort slow = ChannelPort::attach(hub, 1).value();
  ChannelPort witness = ChannelPort::attach(hub, 2).value();
  ASSERT_TRUE(radio->start(0));
  ASSERT_TRUE(slow.start(0, kSlowSlot));
  ASSERT_TRUE(witness.start(0, kSlowSlot));
  const std::vector<cs16> x = white_samples(3 * kSlowSlot, 10'000, 3);
  const auto send = [&](int64_t n, size_t part, bool continues) {
    return transmit_to(
        *radio,
        full_slot(n * kSlowSlot, std::span(x).subspan(part * kSlowSlot, kSlowSlot), continues));
  };
  int64_t n = 0;
  for (;; n += 3) {  // a sender that slips in between two reads tries again, with later slots
    while (slow.mono_at(n * kSlowSlot) < monotonic_ns() + 100'000'000) ++n;
    static_cast<void>(events_of(*radio));
    ASSERT_EQ(send(n, 0, true), TxStatus::ok);
    // Reads the oldest samples that are still there, again and again.
    const SampleTime oldest = (n + 1) * kSlowSlot - int64_t{ChannelHub::kMaxLead};
    std::atomic<bool> done{false};
    std::atomic<uint32_t> reads{0};
    std::thread reader([&] {
      std::vector<cs16> samples(16'384);
      while (!done) {
        static_cast<void>(slow.receive(oldest, samples));
        ++reads;
      }
    });
    while (reads == 0) std::this_thread::yield();
    const TxStatus status = send(n + 1, 1, true);
    const bool in_time = monotonic_ns() < slow.mono_at((n + 1) * kSlowSlot) - 100'000;
    done = true;
    reader.join();
    const TxStatus next = send(n + 2, 2, false);
    if (status != TxStatus::late || !in_time || next != TxStatus::ok) continue;

    const std::vector<RadioEvent> events = events_of(*radio);
    EXPECT_EQ(times_of(events, RadioEventType::tx_underflow),
              std::vector<SampleTime>{(n + 1) * kSlowSlot});
    EXPECT_EQ(times_of(events, RadioEventType::burst_ack),
              std::vector<SampleTime>{(n + 3) * kSlowSlot});
    EXPECT_EQ(events.size(), 2U);
    std::vector<cs16> heard(3 * kSlowSlot);
    ASSERT_EQ(witness.receive(n * kSlowSlot, heard), PortStatus::ok);
    std::vector<cs16> expected = x;
    std::fill_n(expected.begin() + kSlowSlot, kSlowSlot, cs16{});
    EXPECT_EQ(heard, expected);
    return;
  }
}

TEST_F(RealtimeRadio, FullDeviceBufferBlocksAndThenTimesOut) {
  ASSERT_TRUE(gnb_->start(0));
  // 48 packets of 5 ms fit; a slot 10 s ahead does not within 100 ms.
  const int64_t before = monotonic_ns();
  EXPECT_EQ(transmit_to(*gnb_, full_slot(2000 * kSlowSlot, slot(0))), TxStatus::timeout);
  EXPECT_GE(monotonic_ns(), before + 100'000'000);
  // Slot 60 ends 61 slots after sample 0; it fits once slot 12 is over.
  const int64_t start = monotonic_ns();
  EXPECT_EQ(transmit_to(*gnb_, full_slot(60 * kSlowSlot, slot(1))), TxStatus::ok);
  EXPECT_LT(monotonic_ns(), start + 100'000'000);
}

TEST_F(RealtimeRadio, SlowReceiverOverflows) {
  ASSERT_TRUE(ue_->start(0));
  EXPECT_EQ(receive_from(*ue_, packet_, kNoLimit).status, RxStatus::ok);
  std::this_thread::sleep_for(std::chrono::milliseconds(400));  // the buffer holds 320 ms
  const int64_t now = monotonic_ns();
  packet_.assign(kSlowSlot, cs16{3, 4});
  const RxResult r = receive_from(*ue_, packet_, kNoLimit);
  EXPECT_EQ(r.status, RxStatus::restarted);
  EXPECT_EQ(r.time % kSlowSlot, 0);
  EXPECT_EQ(packet_, std::vector<cs16>(kSlowSlot, cs16{3, 4}));
  EXPECT_GE(monotonic_ns(), now + 6'000'000);  // 1 ms ahead, and the first packet
  EXPECT_GE(r.time, 80 * kSlowSlot);
  EXPECT_EQ(times_of(events_of(*ue_), RadioEventType::rx_overflow),
            std::vector<SampleTime>{kSlowSlot});
  EXPECT_EQ(receive_from(*ue_, packet_, kNoLimit).time, r.time);
}

// Slots of 0.1 ms, so that the limits of the device show. A thread that is held up only makes the
// measured times longer, which the comparisons allow.
class FineRealtimeRadio : public testing::Test {
 protected:
  static constexpr uint32_t kFineRate = 500'000;
  static constexpr int64_t kFineSlot = 50;

  const std::shared_ptr<ChannelHub> hub_ =
      ChannelHub::create(2, kFineRate, 1, Mode::realtime).value();
  const std::unique_ptr<Radio> radio_ =
      opened(hub_, 0, config_for(kFineRate, kFineSlot, kFineSlot));
  const ChannelPort observer_ = ChannelPort::attach(hub_, 1).value();
};

TEST_F(FineRealtimeRadio, StreamRestartsAtLeastOneMillisecondAhead) {
  ASSERT_TRUE(radio_->start(0));
  std::this_thread::sleep_for(std::chrono::milliseconds(20));  // the buffer holds 6.4 ms
  const int64_t now = monotonic_ns();
  std::vector<cs16> packet(kFineSlot);
  const RxResult r = receive_from(*radio_, packet, int64_t{1} << 62);
  ASSERT_EQ(r.status, RxStatus::restarted);
  EXPECT_GE(observer_.mono_at(r.time), now + 1'000'000);
}

TEST_F(FineRealtimeRadio, DeviceTakesFortyEightPacketsInAdvance) {
  ASSERT_TRUE(radio_->start(0));
  const std::vector<cs16> x = white_samples(kFineSlot, 1000, 1);
  // 60 ms ahead; the device has room for it once all but 48 packets before its end are over.
  constexpr SampleTime kBegin = 30'000, kEnd = kBegin + kFineSlot;
  EXPECT_EQ(transmit_to(*radio_, full_slot(kBegin, x, false)), TxStatus::ok);
  EXPECT_GE(monotonic_ns(), observer_.mono_at(kEnd - 48 * kFineSlot));
}

TEST_F(RealtimeRadio, StartInThePastBeginsLater) {
  ASSERT_TRUE(gnb_->start(0));
  ASSERT_TRUE(ue_->start(0));
  const RxResult r = receive_from(*ue_, packet_, kNoLimit);
  EXPECT_EQ(r.status, RxStatus::restarted);
  EXPECT_GT(r.time, 0);
  EXPECT_EQ(r.time % kSlowSlot, 0);
  EXPECT_EQ(receive_from(*ue_, packet_, kNoLimit).time, r.time);
}

TEST_F(RealtimeRadio, StopEndsTheWait) {
  ASSERT_TRUE(ue_->start(0));
  std::vector<cs16> long_read(100'000);
  std::thread stopper([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    ue_->stop();
  });
  EXPECT_EQ(receive_from(*ue_, long_read, kNoLimit).status, RxStatus::stopped);
  stopper.join();
}

// --- Set-up ----------------------------------------------------------------------------------

TEST(MakeRadio, RejectsUnknownDriversAndBadSettings) {
  RadioEnv env;
  EXPECT_FALSE(make_radio("b210", env));
  const auto problem = [&](const RadioConfig& config) {
    const std::unique_ptr<Radio> radio = make_radio("loopback", env).value();
    const Result<RadioCaps> caps = radio->open(config);
    return caps ? std::string() : caps.error().message;
  };
  RadioConfig good = config_for(kRate, kSlot, kPacket);
  EXPECT_NE(problem(good), "");  // no hub
  env.hub = ChannelHub::create(1, kRate, 1).value();
  EXPECT_NE(problem(good), "");  // realtime radio, stepped hub
  env.time = Mode::stepped;
  EXPECT_EQ(problem(good), "");
  EXPECT_NE(problem(config_for(2 * kRate, kSlot, kPacket)), "");
  EXPECT_NE(problem(config_for(kRate, kSlot, 2040)), "");
  EXPECT_NE(problem(config_for(kRate, kSlot, 0)), "");
  env.hub_endpoint = 1;
  EXPECT_NE(problem(good), "");
  env.hub_endpoint = 0;
  const std::unique_ptr<Radio> closed = make_radio("loopback", env).value();
  EXPECT_FALSE(closed->start(0));
  EXPECT_EQ(receive_from(*closed, {}, 0).status, RxStatus::stopped);
}

}  // namespace
}  // namespace gstack::radio
