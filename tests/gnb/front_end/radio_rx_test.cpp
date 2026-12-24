// radio-rx against the loopback radio of radio/loopback with planned faults, in virtual time. The
// expected ticks are written down by hand from platform.md 2.6 and 3.5: packet p, counted from 1,
// ends at sample -300 + 1920 p, tick k needs all samples before 11520 k - 300, so without faults it
// comes with packet 6 k; without the data it comes at T(k) + 250 us = 0.5 k + 0.25 ms.

#include "gnb/front_end/radio_rx.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <memory>
#include <span>
#include <thread>
#include <utility>
#include <vector>

#include "gnb/front_end/radio_evt.h"
#include "radio/api/air_time.h"
#include "radio/loopback/channel_hub.h"
#include "tests/common/rt_guard/require.h"
#include "tests/gnb/front_end/front_end_test_util.h"
#include "tests/radio/loopback/signals.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::gnb {
namespace {

using radio::ChannelHub;
using radio::FaultType;
using radio::RadioEvent;
using radio::RxResult;
using radio::TxChunk;
using radio::TxStatus;

using Ticks = std::vector<std::pair<int, int64_t>>;  // call of run_once(), slot

constexpr int64_t kSignalSlots = 24;

// Holds up receive() as a thread that does not get the CPU would: the clock goes on meanwhile.
class StallingRadio final : public RadioDecorator {
 public:
  StallingRadio(std::unique_ptr<Radio> radio, SlotClock& clock)
      : RadioDecorator(std::move(radio)), clock_(clock) {}

  void stall_until(SampleTime now) { now_ = now; }

  RxResult receive(std::span<cs16> dst, int64_t deadline_ns) noexcept override {
    const RxResult result = RadioDecorator::receive(dst, deadline_ns);
    if (now_ != 0) clock_.observe(std::exchange(now_, 0));
    return result;
  }

 private:
  SlotClock& clock_;
  SampleTime now_ = 0;
};

// Every packet is there at once, unless the test says otherwise.
class InstantRadio final : public radio::Radio {
 public:
  Result<radio::RadioCaps> open(const radio::RadioConfig&) override { return radio::RadioCaps{}; }
  Result<void> start(SampleTime) override { return {}; }
  void stop() noexcept override {}
  RxResult receive(std::span<cs16> dst, int64_t) noexcept override {
    if (timeouts != 0) {
      --timeouts;
      if (before_timeout) before_timeout();
      return {radio::RxStatus::timeout, next, 0};
    }
    if (before_packet) before_packet();
    std::fill(dst.begin(), dst.end(), cs16{static_cast<int16_t>(next / kPacket), 1});
    const SampleTime time = next;
    next += kPacket;
    return {radio::RxStatus::ok, time, 0};
  }
  TxStatus transmit(const TxChunk&) noexcept override { return TxStatus::ok; }
  bool wait_event(RadioEvent&, uint32_t) noexcept override { return false; }

  SampleTime next = -300;
  int timeouts = 0;
  std::function<void()> before_timeout, before_packet;
};

class RadioRxTest : public testing::Test {
 protected:
  void add(FaultType type, SampleTime time, uint32_t samples = 1, uint32_t delay_ns = 0) {
    hub_->add_fault(0, {type, time, samples, delay_ns});
  }

  // The radio hears the slots 0 ... kSignalSlots - 1 of a white signal, then silence.
  void start(const phy::TddPattern& tdd = kDddsu, bool running = true) {
    time_ = std::make_unique<VirtualTime>(tdd);
    hub_->set_link(0, 0, {});
    radio::RadioEnv env;
    env.hub = hub_;
    env.time = SlotClock::Mode::stepped;
    radio_ =
        std::make_unique<StallingRadio>(radio::make_radio("loopback", env).value(), time_->clock);
    ASSERT_TRUE(radio_->open(radio_config()));
    ASSERT_TRUE(radio_->start(-300));
    time_->link->running = running;
    rx_ = std::make_unique<RadioRx>(time_->environment(*radio_));
    rx_->start(0);
  }

  // Sends ahead of the receiver, as radio-tx does.
  void send_slot() {
    const std::span<const cs16> samples =
        sent_ < kSignalSlots ? std::span(signal_).subspan(static_cast<size_t>(sent_ * kSlot), kSlot)
                             : std::span(silence_);
    ASSERT_EQ(radio_->transmit({sent_ * kSlot, samples, {{{0, kSlot}, {}}}, 1, true}),
              TxStatus::ok);
    ++sent_;
  }

  // Calls run_once() until `calls` calls were made and returns the ticks that came with them.
  Ticks run_to(int calls) {
    Ticks ticks;
    while (calls_ < calls) {
      while (sent_ < std::min<int64_t>(calls_ / 6 + 4, send_limit_)) send_slot();
      ++calls_;
      {
        const rt::RtScope scope;
        EXPECT_TRUE(rx_->run_once(time_->stop));
      }
      for (const phy::PhyIndication& tick : pop_all(time_->link->ind_slot)) {
        EXPECT_EQ(tick.type, phy::PhyIndication::Type::Slot);
        const int64_t slot = slot_index(tick.slot);
        EXPECT_EQ(tick.slot_tick.target, slot_point(slot + 3));  // dl_lead_slots + 1
        EXPECT_EQ(tick.slot_tick.air_start_sample, static_cast<uint64_t>(slot * kSlot));
        ticks.emplace_back(calls_, slot);
      }
      for (const phy::RxChunk& chunk : pop_all(time_->link->rx_chunk)) {
        chunks_.push_back(chunk);
        chunk_calls_.push_back(calls_);
      }
    }
    return ticks;
  }

  // One tick per call.
  static Ticks one_per_call(int call, int64_t slot, int count) {
    Ticks ticks;
    for (int i = 0; i < count; ++i) ticks.emplace_back(call + i, slot + i);
    return ticks;
  }
  static Ticks join(std::initializer_list<Ticks> parts) {
    Ticks all;
    for (const Ticks& part : parts) all.insert(all.end(), part.begin(), part.end());
    return all;
  }

  // The chunks are, in this order, whole packets and lost parts of the given slots.
  struct Part {
    int64_t slot;
    uint32_t first_sample, count, lost;
    friend bool operator==(const Part&, const Part&) = default;
  };
  static std::vector<Part> packets(int64_t slot, uint32_t from = 0) {
    std::vector<Part> parts;
    for (int64_t first = from; first < kSlot; first += kPacket) {
      parts.push_back({slot, static_cast<uint32_t>(first), kPacket, 0});
    }
    return parts;
  }
  static Part lost(int64_t slot, uint32_t from = 0) {
    const auto count = static_cast<uint32_t>(kSlot) - from;
    return {slot, from, count, count};
  }
  std::vector<Part> parts() const {
    std::vector<Part> parts;
    for (const phy::RxChunk& chunk : chunks_) {
      const int64_t slot = slot_index(chunk.slot);
      EXPECT_EQ(chunk.time, slot * kSlot - 300 + chunk.first_sample);
      parts.push_back({slot, chunk.first_sample, chunk.count, chunk.lost});
    }
    return parts;
  }
  static std::vector<Part> join(std::initializer_list<std::vector<Part>> lists) {
    std::vector<Part> all;
    for (const std::vector<Part>& list : lists) all.insert(all.end(), list.begin(), list.end());
    return all;
  }

  // The sample ring holds what was on air in the window of this slot.
  bool holds_signal(int64_t slot) const {
    const std::span<const cs16> samples = time_->link->rx_samples(slot);
    for (int64_t k = 0; k < kSlot; ++k) {
      const SampleTime t = slot * kSlot - 300 + k;
      const cs16 expected = t < 0 ? cs16{} : signal_[static_cast<size_t>(t)];
      if (samples[static_cast<size_t>(k)] != expected) return false;
    }
    return true;
  }

  RestartCause failure() const { return time_->shared.rx_failure.load(); }

  std::shared_ptr<ChannelHub> hub_ = ChannelHub::create(1, kRate, 1).value();
  std::unique_ptr<VirtualTime> time_;
  std::unique_ptr<StallingRadio> radio_;
  std::unique_ptr<RadioRx> rx_;
  std::vector<cs16> signal_ = radio::white_samples(kSlot * kSignalSlots, 10'000, 1);
  std::vector<cs16> silence_ = std::vector<cs16>(kSlot);
  int64_t sent_ = 0, send_limit_ = 1000;
  int calls_ = 0;
  std::vector<phy::RxChunk> chunks_;
  std::vector<int> chunk_calls_;
};

TEST_F(RadioRxTest, TicksComeWithTheLastSampleOfASlot) {
  start();
  EXPECT_EQ(run_to(33), (Ticks{{6, 1}, {12, 2}, {18, 3}, {24, 4}, {30, 5}}));
  // Only the slots with UL symbols, 3 and 4, are of interest to L1.
  EXPECT_EQ(parts(), join({packets(3), packets(4)}));
  for (int64_t slot = 0; slot < 5; ++slot) EXPECT_TRUE(holds_signal(slot)) << slot;
  EXPECT_EQ(failure(), RestartCause::none);
}

TEST_F(RadioRxTest, TickCarriesItsTime) {
  start();
  run_to(5);
  {
    const rt::RtScope scope;
    ASSERT_TRUE(rx_->run_once(time_->stop));
  }
  const std::vector<phy::PhyIndication> ticks = pop_all(time_->link->ind_slot);
  ASSERT_EQ(ticks.size(), 1U);
  EXPECT_EQ(ticks[0].slot_tick.mono_ns, 486'979U);  // 11 220 samples / 23.04 MHz
  EXPECT_EQ(time_->shared.first_target.load(), 4);
}

TEST_F(RadioRxTest, SampleRingWrapsAfter20Slots) {
  start();
  run_to(6 * 22);
  for (int64_t slot = 2; slot < 22; ++slot) EXPECT_TRUE(holds_signal(slot)) << slot;
}

TEST_F(RadioRxTest, GapIsReportedWithItsSamples) {
  const CounterDelta lost_samples(metrics::counter("lost_samples"));
  add(FaultType::rx_gap, 34'260 + kPacket, 2 * kPacket);  // packets 2 and 3 of slot 3
  start();
  EXPECT_EQ(run_to(24), (Ticks{{6, 1}, {12, 2}, {18, 3}, {24, 4}}));
  std::vector<Part> expected = packets(3);
  expected[1].lost = expected[2].lost = kPacket;
  EXPECT_EQ(parts(), expected);
  EXPECT_EQ(lost_samples(), uint64_t{2 * kPacket});
}

// Packet 7 ends at 0.570 ms and comes 2.2 ms late, at 2.770 ms: after the limits of the ticks 2 ...
// 5 (1.25 ... 2.75 ms), before that of tick 6. Then everything is there at once; tick 6 needs the
// samples up to 68 820, that is packet 36, which is call 40.
TEST_F(RadioRxTest, LateDataDoNotHoldUpTheTicks) {
  add(FaultType::rx_delay, 11'220, 1, 2'200'000);
  start();
  EXPECT_EQ(run_to(46), (Ticks{{6, 1}, {7, 2}, {8, 3}, {9, 4}, {10, 5}, {40, 6}, {46, 7}}));
  // The samples go to their own slots, and nothing is lost.
  EXPECT_EQ(parts(), join({packets(3), packets(4)}));
  EXPECT_GT(chunk_calls_.front(), 10);
  for (int64_t slot = 1; slot < 7; ++slot) EXPECT_TRUE(holds_signal(slot)) << slot;
  EXPECT_EQ(failure(), RestartCause::none);
}

// The first packet of slot 3 ends at 1.570 ms and comes 8 ms late, at 9.570 ms: the ticks 4 ... 18
// come at 2.25 ... 9.25 ms, in the calls 19 ... 33. L1 waits for 9 slots, so tick 13 gives up slot
// 3, tick 14 slot 4 and tick 18 slot 8.
TEST_F(RadioRxTest, SlotsThatAreTooLateCountAsLost) {
  add(FaultType::rx_delay, 34'260, 1, 8'000'000);
  start();
  EXPECT_EQ(run_to(33), join({{{6, 1}, {12, 2}, {18, 3}}, one_per_call(19, 4, 15)}));
  EXPECT_EQ(parts(), (std::vector<Part>{lost(3), lost(4), lost(8)}));
  EXPECT_EQ(chunk_calls_, (std::vector<int>{28, 29, 33}));
  // Tick 19 needs the samples up to 218 580: 96 packets from 34 260 on, the calls 34 ... 129.
  EXPECT_EQ(run_to(135), (Ticks{{129, 19}, {135, 20}}));
  // The samples of the slots 3, 4 and 8 came, but L1 has closed them.
  EXPECT_EQ(parts(), join({{lost(3), lost(4), lost(8)},
                           packets(9),
                           packets(13),
                           packets(14),
                           packets(18),
                           packets(19)}));
  for (int64_t slot = 3; slot < 20; ++slot) EXPECT_TRUE(holds_signal(slot)) << slot;
}

// Lost from packet 7 to sample 41 320. The stream goes on at the slot boundary 45 780, its first
// packet is complete at 2.070 ms: after the limits of the ticks 2 and 3, before that of tick 4.
TEST_F(RadioRxTest, OverflowReportsTheSlotsItCost) {
  const CounterDelta lost_samples(metrics::counter("lost_samples"));
  add(FaultType::rx_overflow, 11'320, 30'000);
  start();
  EXPECT_EQ(run_to(15), (Ticks{{6, 1}, {7, 2}, {8, 3}, {10, 4}, {15, 5}}));
  EXPECT_EQ(parts(), join({{lost(3)}, packets(4)}));
  EXPECT_EQ(chunk_calls_.front(), 9);
  EXPECT_EQ(lost_samples(), 45'780U - 11'220U);
  EXPECT_TRUE(holds_signal(4));
}

// The overflow begins in the third packet of slot 3; the stream goes on with slot 4.
TEST_F(RadioRxTest, OverflowInsideOfASlotLosesTheRest) {
  add(FaultType::rx_overflow, 38'200, 5000);
  start();
  EXPECT_EQ(run_to(27), (Ticks{{6, 1}, {12, 2}, {18, 3}, {22, 4}, {27, 5}}));
  std::vector<Part> expected{{3, 0, kPacket, 0}, {3, kPacket, kPacket, 0}, lost(3, 2 * kPacket)};
  EXPECT_EQ(parts(), join({expected, packets(4)}));
}

// 200 ticks without samples are 100 ms.
TEST_F(RadioRxTest, SilenceFor100MsGivesUpTheDevice) {
  add(FaultType::rx_delay, 11'220, 1, 500'000'000);
  send_limit_ = 10;  // the channel holds up a sender that is too far ahead
  start();
  EXPECT_EQ(run_to(205), join({{{6, 1}}, one_per_call(7, 2, 199)}));
  EXPECT_EQ(failure(), RestartCause::none);
  EXPECT_EQ(run_to(206), (Ticks{{206, 201}}));
  EXPECT_EQ(failure(), RestartCause::no_data);
  EXPECT_EQ(run_to(230), one_per_call(207, 202, 24));  // they go on for ran-slot
  std::vector<Part> expected;
  for (int64_t slot = 0; slot < 225; ++slot) {
    if (slot % 5 >= 3) expected.push_back(lost(slot));
  }
  EXPECT_EQ(parts(), expected);
}

TEST_F(RadioRxTest, SilenceForLessThan100MsDoesNot) {
  // Packet 7, 0.570 ms, comes at 100.670 ms: the ticks 2 ... 200 come at 1.25 ... 100.25 ms.
  add(FaultType::rx_delay, 11'220, 1, 100'100'000);
  send_limit_ = 30;
  start();
  EXPECT_EQ(run_to(206).size(), 200U);
  EXPECT_EQ(failure(), RestartCause::none);
  EXPECT_TRUE(run_to(300).empty());  // data of old slots
}

// Only silence without a pause counts: here every slot has one timeout, 250 in all.
TEST(RadioRxLoop, TimeoutsWithDataInBetweenAreHarmless) {
  VirtualTime time(kDddsu);
  InstantRadio radio;
  RadioRx rx(time.environment(radio));
  rx.start(0);
  for (int slot = 0; slot < 250; ++slot) {
    radio.timeouts = 1;
    for (int call = 0; call < 7; ++call) ASSERT_TRUE(rx.run_once(time.stop));
    pop_all(time.link->rx_chunk);
    ASSERT_EQ(time.shared.rx_failure.load(), RestartCause::none) << slot;
  }
}

// l1-rx sleeps through the DL slots and wakes up for every packet of a slot with UL symbols.
TEST_F(RadioRxTest, L1IsWokenForUlPacketsOnly) {
  start();
  Notifier& l1 = time_->l1.ul_notifier();
  uint32_t seen = l1.prepare();
  run_to(18);
  EXPECT_FALSE(l1.wait_until(seen, 0));
  for (int call = 19; call <= 30; ++call) {
    run_to(call);
    EXPECT_TRUE(l1.wait_until(seen, 0)) << call;
    seen = l1.prepare();
  }
  run_to(48);
  EXPECT_FALSE(l1.wait_until(seen, 0));
}

// More than 6 slots too late, in real time: the ticks go on in order, but one per slot. All at once
// they would not fit into ind_slot.
TEST(RadioRxLoop, LateTicksKeepTheirPace) {
  VirtualTime time(kDddsu, SlotClock::Mode::realtime);
  InstantRadio radio;
  int64_t end_of_stall = 0;
  radio.before_timeout = [&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));  // 10 slots
    end_of_stall = radio::monotonic_ns();
  };
  RadioRx rx(time.environment(radio));
  time.clock.observe(-300 + kPacket);
  rx.start(0);
  time.link->running = true;
  std::vector<phy::PhyIndication> ticks;
  while (ticks.empty()) {  // a tick that this thread makes too late does not start the cell
    ASSERT_TRUE(rx.run_once(time.stop));
    ticks = pop_all(time.link->ind_slot);
  }
  int64_t slot = slot_index(ticks[0].slot);
  radio.timeouts = 1;
  ASSERT_TRUE(rx.run_once(time.stop));
  ASSERT_EQ(time.shared.rx_failure.load(), RestartCause::rx_late);
  for (int64_t i = 0; i < 20; ++i) {
    ASSERT_TRUE(rx.run_once(time.stop));
    ticks = pop_all(time.link->ind_slot);
    ASSERT_EQ(ticks.size(), 1U);
    EXPECT_EQ(slot_index(ticks[0].slot), ++slot);
    // The first one comes 250 us after the next slot began.
    EXPECT_GE(static_cast<int64_t>(ticks[0].slot_tick.mono_ns), end_of_stall + i * 500'000);
  }
}

// The place of a slot in the sample ring is written again 20 slots later. The reader is done with
// it long before, but has to hand it back: only ThreadSanitizer sees if it does not.
TEST(RadioRxLoop, SampleRingIsHandedBack) {
  constexpr int64_t kSlots = 200;
  VirtualTime time(kDddsu);
  InstantRadio radio;
  RadioRx rx(time.environment(radio));
  rx.start(0);
  // relaxed: the test itself must not order the accesses.
  std::atomic<int64_t> read_to{0};
  radio.before_packet = [&] {
    const int64_t slot = time.timing.rx_slot(radio.next);
    while (read_to.load(std::memory_order_relaxed) < slot - 12) std::this_thread::yield();
  };
  int64_t wrong = 0;
  std::thread l1([&] {
    for (int64_t slot = 0; slot < kSlots - 1;) {
      phy::RxChunk chunk{};
      if (!time.link->rx_chunk.try_pop(chunk)) {
        std::this_thread::yield();
        continue;
      }
      slot = slot_index(chunk.slot);
      const cs16 expected{static_cast<int16_t>(chunk.time / kPacket), 1};
      for (const cs16 x : time.link->rx_samples(slot).subspan(chunk.first_sample, chunk.count)) {
        if (x != expected) ++wrong;
      }
      read_to.store(slot, std::memory_order_relaxed);
    }
  });
  for (int64_t packet = 0; packet < 6 * kSlots; ++packet) ASSERT_TRUE(rx.run_once(time.stop));
  l1.join();
  EXPECT_EQ(wrong, 0);
}

TEST_F(RadioRxTest, TicksGoOnWithoutTheDevice) {
  add(FaultType::device_error, 2 * kSlot + 7);  // in packet 13
  send_limit_ = 2;
  start();
  EXPECT_EQ(run_to(17), (Ticks{{6, 1}, {12, 2}, {14, 3}, {15, 4}, {16, 5}, {17, 6}}));
  EXPECT_EQ(failure(), RestartCause::device_error);
  EXPECT_EQ(parts(), (std::vector<Part>{lost(3), lost(4)}));
  EXPECT_EQ(rx_->resume_slot(), 6);
}

TEST_F(RadioRxTest, FailureOfTheTransmitterGivesUpTheDevice) {
  start();
  EXPECT_EQ(run_to(7), (Ticks{{6, 1}}));
  time_->shared.tx_failed = true;
  EXPECT_EQ(run_to(10), (Ticks{{9, 2}, {10, 3}}));
  EXPECT_EQ(failure(), RestartCause::device_error);
}

TEST_F(RadioRxTest, EndOfTheStreamGivesUpTheDevice) {
  start();
  EXPECT_EQ(run_to(6), (Ticks{{6, 1}}));
  radio_->stop();
  for (; calls_ < 9;) {
    ++calls_;
    EXPECT_TRUE(rx_->run_once(time_->stop));
  }
  EXPECT_EQ(failure(), RestartCause::stream_ended);
  EXPECT_EQ(pop_all(time_->link->ind_slot).size(), 2U);  // ticks 2 and 3
}

// Call 7 returns at the start of slot 8, exactly 6 slots after T(2).
TEST_F(RadioRxTest, SixSlotsOfDelayAreMadeUp) {
  start();
  run_to(6);
  radio_->stall_until(8 * kSlot);
  EXPECT_EQ(run_to(54),
            (Ticks{{12, 2}, {18, 3}, {24, 4}, {30, 5}, {36, 6}, {42, 7}, {48, 8}, {54, 9}}));
  EXPECT_EQ(failure(), RestartCause::none);
}

// The same delay without data in the buffers of the device: all overdue ticks come at once, in
// order, one per call.
TEST_F(RadioRxTest, OverdueTicksComeInOrder) {
  add(FaultType::rx_delay, 11'220, 1, 10'000'000);
  start();
  run_to(6);
  radio_->stall_until(8 * kSlot);
  EXPECT_EQ(run_to(13), one_per_call(7, 2, 7));
  EXPECT_EQ(failure(), RestartCause::none);
}

// One sample more: the ticks that are overdue are not made up in a hurry, but none is left out.
TEST_F(RadioRxTest, MoreThanSixSlotsOfDelayGiveUpTheDevice) {
  start();
  run_to(6);
  radio_->stall_until(8 * kSlot + 1);
  EXPECT_EQ(run_to(12), one_per_call(8, 2, 5));
  EXPECT_EQ(failure(), RestartCause::rx_late);
}

TEST_F(RadioRxTest, DelayWithoutACellOnlyMovesTheTicks) {
  start(kDddsu, false);
  run_to(6);
  radio_->stall_until(20 * kSlot + 5);
  EXPECT_TRUE(run_to(12).empty());
  EXPECT_EQ(failure(), RestartCause::none);
  time_->link->running = true;
  // The clock of the test goes back to the samples; the next tick is that of slot 21.
  EXPECT_EQ(run_to(6 * 21), (Ticks{{6 * 21, 21}}));
}

// The cell starts during the delay. Its first tick is the next one that is due, not an overdue one
// and not one of a slot that has not begun.
TEST_F(RadioRxTest, FirstTickOfACellIsOnTime) {
  add(FaultType::rx_delay, 11'220, 1, 100'000'000);
  start(kDddsu, false);
  run_to(6);
  time_->link->running = true;
  radio_->stall_until(20 * kSlot + 5);
  EXPECT_EQ(run_to(9), (Ticks{{8, 21}, {9, 22}}));
  EXPECT_EQ(time_->shared.first_target.load(), 24);
}

// The same with a delay that radio-rx may have: the clock is in slot 5 when tick 2 is made.
TEST_F(RadioRxTest, FirstTickOfACellIsNotOverdue) {
  add(FaultType::rx_delay, 11'220, 1, 100'000'000);
  start(kDddsu, false);
  run_to(6);
  time_->link->running = true;
  radio_->stall_until(5 * kSlot + 5);
  EXPECT_EQ(run_to(11), (Ticks{{10, 5}, {11, 6}}));
}

TEST_F(RadioRxTest, TicksOnlyWhileTheCellRuns) {
  start(kDddsu, false);
  EXPECT_TRUE(run_to(15).empty());
  EXPECT_EQ(time_->shared.first_target.load(), kNoSlot);
  time_->link->running = true;
  EXPECT_EQ(run_to(29), (Ticks{{18, 3}, {24, 4}}));
  EXPECT_EQ(time_->shared.first_target.load(), 6);
  time_->link->running = false;
  EXPECT_TRUE(run_to(36).empty());
  EXPECT_EQ(time_->shared.first_target.load(), kNoSlot);
  time_->link->running = true;
  EXPECT_EQ(run_to(42), (Ticks{{42, 7}}));
  EXPECT_EQ(time_->shared.first_target.load(), 10);
}

// L1 does not take its chunks for a while. When it does, it still hears of every sample once.
TEST_F(RadioRxTest, FullChunkRingHidesNothing) {
  start();
  for (int call = 1; call <= 6 * 70; ++call) {
    while (sent_ < call / 6 + 4) send_slot();
    ASSERT_TRUE(rx_->run_once(time_->stop));
    pop_all(time_->link->ind_slot);
  }
  chunks_ = pop_all(time_->link->rx_chunk);
  EXPECT_EQ(chunks_.size(), 128U);  // 10 periods of 12 packets and 8 of the next one
  calls_ = 6 * 70;
  run_to(6 * 75);

  std::vector<Part> expected;
  const auto append = [&](const std::vector<Part>& more) {
    expected.insert(expected.end(), more.begin(), more.end());
  };
  for (int64_t slot = 0; slot < 54; ++slot) {
    if (slot % 5 >= 3) append(packets(slot));
  }
  append({{54, 0, kPacket, 0}, {54, kPacket, kPacket, 0}, lost(54, 2 * kPacket)});
  append({lost(58), lost(59), lost(63), lost(64), lost(68), lost(69)});
  append(packets(73));
  append(packets(74));
  EXPECT_EQ(parts(), expected);
}

TEST_F(RadioRxTest, FullChunkRingWithoutACellIsNoLoss) {
  start(kDddsu, false);
  for (int call = 1; call <= 6 * 70; ++call) {
    while (sent_ < call / 6 + 4) send_slot();
    ASSERT_TRUE(rx_->run_once(time_->stop));
  }
  pop_all(time_->link->rx_chunk);
  calls_ = 6 * 70;
  run_to(6 * 75);
  EXPECT_EQ(parts(), join({packets(73), packets(74)}));
}

TEST_F(RadioRxTest, StopEndsTheLoop) {
  start();
  time_->stop = true;
  EXPECT_FALSE(rx_->run_once(time_->stop));
}

TEST_F(RadioRxTest, EventsAreCountedAndHandedOn) {
  add(FaultType::rx_overflow, 11'320, 100);
  add(FaultType::ref_unlocked, 100);
  add(FaultType::lo_unlocked, 200);
  add(FaultType::rx_gap, 23'000, 1);
  start();
  const RadioEnvironment env = time_->environment(*radio_);
  const CounterDelta overflow(env.metrics.rx_overflow), sequence(env.metrics.rx_seq_error),
      ref(env.metrics.ref_unlocked), lo(env.metrics.lo_unlocked);
  run_to(15);
  RadioEvt evt(env);
  {
    const rt::RtScope scope;
    for (int i = 0; i < 5; ++i) EXPECT_TRUE(evt.run_once(time_->stop));
  }
  EXPECT_EQ(overflow(), 1U);
  EXPECT_EQ(sequence(), 1U);
  EXPECT_EQ(ref(), 1U);
  EXPECT_EQ(lo(), 1U);
  // Only losses of slots and of the reception change the state of the radio.
  const std::vector<RadioEvent> events = pop_all(env.shared.events);
  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events[0].type, radio::RadioEventType::rx_overflow);
  time_->stop = true;
  EXPECT_FALSE(evt.run_once(time_->stop));
}

// --- Stepped mode ------------------------------------------------------------------------------

class CountingL1 final : public phy::L1 {
 public:
  Result<void> open(const phy::L1Ports&) override { return {}; }
  void close() noexcept override {}
  Notifier& dl_notifier() noexcept override { return notifier_; }
  Notifier& ul_notifier() noexcept override { return notifier_; }
  uint32_t dl_budget_us() const noexcept override { return 220; }
  void step(SlotPoint dl_due) noexcept override {
    due = slot_index(dl_due);
    if (due == start_with) running->store(true);
  }

  std::atomic<int64_t> due{-1};
  int64_t start_with = -1;
  std::atomic<bool>* running = nullptr;

 private:
  Notifier notifier_;
};

class SteppedRadioRx : public RadioRxTest {
 protected:
  void start_stepped(bool running) {
    start(kDddsu, running);
    time_->link->step_gate.close();  // there is no ran-slot
    RadioEnvironment env = time_->environment(*radio_, true);
    rx_ = std::make_unique<RadioRx>(RadioEnvironment{.radio = env.radio,
                                                     .clock = env.clock,
                                                     .timing = env.timing,
                                                     .link = env.link,
                                                     .l1 = l1_,
                                                     .shared = env.shared,
                                                     .metrics = env.metrics,
                                                     .stepped = true,
                                                     .packet_samples = env.packet_samples,
                                                     .tick_to_target = env.tick_to_target,
                                                     .tx_cutoff_ns = env.tx_cutoff_ns});
    rx_->start(0);
    time_->shared.tx_done = 1000;
  }

  CountingL1 l1_;
};

TEST_F(SteppedRadioRx, L1GetsWholeSlots) {
  add(FaultType::rx_gap, 34'260 + kPacket, 2 * kPacket);  // in slot 3
  add(FaultType::rx_overflow, 9 * kSlot + 100, 100);      // in slot 9, up to the start of slot 10
  start_stepped(true);
  EXPECT_EQ(run_to(18), (Ticks{{6, 1}, {12, 2}, {18, 3}}));
  EXPECT_EQ(l1_.due.load(), 6);
  EXPECT_EQ(time_->shared.stepped_to.load(), 6);
  EXPECT_EQ(time_->shared.cell_from[6].load(), 4);  // the target of the first tick
  run_to(6 * 9);
  EXPECT_EQ(parts(),
            (std::vector<Part>{{3, 0, kSlot, 2 * kPacket}, {4, 0, kSlot, 0}, {8, 0, kSlot, 0}}));
  run_to(6 * 10);
  EXPECT_EQ(parts().back(), lost(9));
}

// Tick 1 comes with packet 6. Until radio-tx is done with slot 0 it is not made.
TEST_F(SteppedRadioRx, TickWaitsForRadioTx) {
  start_stepped(true);
  time_->shared.tx_done = 0;
  run_to(5);
  std::thread rx([&] { EXPECT_TRUE(rx_->run_once(time_->stop)); });
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  EXPECT_EQ(l1_.due.load(), -1);
  time_->shared.tx_done = 1;
  time_->shared.rx_wake.notify();
  rx.join();
  EXPECT_EQ(l1_.due.load(), 4);

  calls_ = 6;
  run_to(11);
  std::thread stopped([&] { EXPECT_FALSE(rx_->run_once(time_->stop)); });
  time_->stop = true;
  time_->shared.rx_wake.notify();
  stopped.join();
  EXPECT_EQ(l1_.due.load(), 4);
}

// The cell starts in the step of slot 5. radio-tx learns with that step that slot 6 is the first
// one, so that slot 5 can bring the lead.
TEST_F(SteppedRadioRx, StepThatStartsTheCellTellsItsFirstSlot) {
  start_stepped(false);
  l1_.start_with = 5;
  l1_.running = &time_->link->running;
  EXPECT_EQ(run_to(18), (Ticks{{18, 3}}));
  EXPECT_EQ(time_->shared.cell_from[4].load(), kNoSlot);
  EXPECT_EQ(time_->shared.cell_from[5].load(), 6);
  EXPECT_EQ(time_->shared.cell_from[6].load(), 6);
}

// The device fails after tick 2, so radio-tx takes note with the target of tick 3. The ticks go on
// as long as the cell runs, and for 8 more; then the loop waits for its end.
TEST_F(SteppedRadioRx, TicksWithoutADeviceComeToAnEnd) {
  add(FaultType::device_error, 2 * kSlot + 7);
  send_limit_ = 2;
  start_stepped(true);
  run_to(13);
  EXPECT_EQ(failure(), RestartCause::device_error);
  EXPECT_EQ(time_->shared.rx_failed_from.load(), 6);
  EXPECT_EQ(run_to(33), one_per_call(14, 3, 20));
  EXPECT_EQ(time_->clock.sample_now(), 22 * kSlot - 300);
  time_->link->running = false;
  EXPECT_TRUE(run_to(41).empty());
  EXPECT_EQ(l1_.due.load(), 33);  // 22 + 8 + 3
  std::thread rx([&] { EXPECT_FALSE(rx_->run_once(time_->stop)); });
  std::this_thread::sleep_for(std::chrono::milliseconds(10));
  time_->stop = true;
  time_->shared.rx_wake.notify();
  rx.join();
  EXPECT_EQ(l1_.due.load(), 33);
  EXPECT_EQ(rx_->resume_slot(), 30);
}

}  // namespace
}  // namespace gstack::gnb
