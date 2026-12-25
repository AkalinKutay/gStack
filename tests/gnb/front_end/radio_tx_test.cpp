// radio-tx in virtual time: what is in tx_slot when a slot is due came in time, all else is too
// late (platform.md 2.6, 3.5).

#include "gnb/front_end/radio_tx.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "tests/gnb/front_end/front_end_test_util.h"

namespace gstack::gnb {
namespace {

using radio::RadioEventType;
using radio::TxChunk;
using radio::TxStatus;

// Writes down what it gets and answers as planned.
class ScriptedRadio final : public radio::Radio {
 public:
  struct Sent {
    SampleTime time;
    std::vector<std::pair<uint32_t, uint32_t>> active;
    bool burst_continues;
    int16_t level;  // of all samples, as the tests write them; -1: they differ
    friend bool operator==(const Sent&, const Sent&) = default;
  };

  Result<radio::RadioCaps> open(const radio::RadioConfig&) override { return radio::RadioCaps{}; }
  Result<void> start(SampleTime) override { return {}; }
  void stop() noexcept override { stopped = true; }
  radio::RxResult receive(std::span<cs16>, int64_t) noexcept override {
    return {radio::RxStatus::stopped, 0, 0};
  }
  TxStatus transmit(const TxChunk& chunk) noexcept override {
    const rt::RtExemption test_code;
    EXPECT_EQ(chunk.samples.size(), static_cast<size_t>(kSlot));
    Sent sent{chunk.time, {}, chunk.burst_continues, chunk.samples[0].i};
    for (size_t i = 0; i < chunk.n_active; ++i) {
      sent.active.emplace_back(chunk.active[i].begin, chunk.active[i].end);
    }
    for (const cs16 x : chunk.samples) {
      if (x != cs16{sent.level, 0}) sent.level = -1;
    }
    slots.push_back(sent);
    const auto planned = answers.find(chunk.time / kSlot);
    const TxStatus status = planned == answers.end() ? TxStatus::ok : planned->second;
    leads.sent(chunk, status);
    if (tx_slot != nullptr) waiting.push_back(tx_slot->size());
    return status;
  }
  bool wait_event(radio::RadioEvent&, uint32_t) noexcept override { return false; }

  std::map<int64_t, TxStatus> answers;  // by slot, else ok
  std::vector<Sent> slots;
  LeadCheck leads;
  // If set: what is in there during each call. transmit() runs in radio-tx, the consumer.
  const phy::TxSlotRing* tx_slot = nullptr;
  std::vector<size_t> waiting;
  std::atomic<bool> stopped{false};
};

class RadioTxTest : public testing::Test {
 protected:
  using Active = std::vector<std::pair<uint32_t, uint32_t>>;

  void start(const phy::TddPattern& tdd = kDddsu, int64_t slot = 0) {
    time_ = std::make_unique<VirtualTime>(tdd);
    tx_ = std::make_unique<RadioTx>(time_->environment(radio_));
    tx_->start(slot);
    next_ = slot;
  }
  // Slot 0 is the first one of the cell, and its lead has been sent.
  void start_cell(const phy::TddPattern& tdd = kDddsu) {
    start(tdd, -1);
    run_cell(0);
    send(1);
    EXPECT_EQ(radio_.slots, (std::vector<Sent>{sent(-1, lead_, true, 0)}));
    radio_.slots.clear();
  }
  void TearDown() override { EXPECT_EQ(radio_.leads.without_lead.load(), 0); }
  // The cell runs and its first tick was that of slot first - 3.
  void run_cell(int64_t first) {
    time_->link->running = true;
    time_->shared.first_target = first;
  }

  // L1 delivers a slot whose samples all have the level `slot + 1`.
  void deliver(int64_t slot) {
    const std::span<cs16> samples = time_->link->tx_samples(slot);
    std::fill(samples.begin(), samples.end(), cs16{static_cast<int16_t>(slot + 1), 0});
    ASSERT_TRUE(time_->link->tx_slot.try_push(
        {slot_point(slot), slot * kSlot, time_->timing.plan(slot).dl_symbols}));
  }
  void send(int count) {
    for (int i = 0; i < count; ++i) {
      const rt::RtScope scope;
      EXPECT_TRUE(tx_->run_once(time_->stop));
      ++next_;
    }
  }
  // The cell in good order: every DL slot is there.
  void send_delivered(int count) {
    for (int i = 0; i < count; ++i) {
      if (time_->timing.plan(next_).dl_symbols != 0) deliver(next_);
      send(1);
    }
  }

  // The slots for which ran-slot got SlotMissed since the last call.
  std::vector<int64_t> missed() {
    std::vector<int64_t> slots;
    for (const phy::PhyIndication& indication : pop_all(time_->link->ind_tx)) {
      EXPECT_EQ(indication.type, phy::PhyIndication::Type::Error);
      EXPECT_EQ(indication.error.message, phy::MessageId::DlTti);
      EXPECT_EQ(indication.error.code, phy::ErrorCode::SlotMissed);
      EXPECT_EQ(indication.error.pdu_type, phy::PduType::None);
      slots.push_back(slot_index(indication.slot));
    }
    return slots;
  }
  RadioStatus status() const { return time_->shared.status.load(); }

  using Sent = ScriptedRadio::Sent;
  static Sent sent(int64_t slot, Active active, bool goes_on, int16_t level) {
    return {slot * kSlot, std::move(active), goes_on, level};
  }
  static Sent silent(int64_t slot) { return sent(slot, {}, false, 0); }

  const Active full_{{0, 11'520}}, special_{{0, 8462}}, lead_{{11'290, 11'520}};

  ScriptedRadio radio_;
  std::unique_ptr<VirtualTime> time_;
  std::unique_ptr<RadioTx> tx_;
  int64_t next_ = 0;
  const CounterDelta slot_missed_{metrics::counter("dl_slot_missed")},
      slot_lost_{metrics::counter("slot_lost_tx")}, host_late_{metrics::counter("tx_host_late")},
      dropped_{metrics::counter("ind_tx_dropped")};
};

TEST_F(RadioTxTest, SendsTheSlotsOfL1InOrder) {
  start_cell();
  send_delivered(10);
  EXPECT_EQ(
      radio_.slots,
      (std::vector<Sent>{sent(0, full_, true, 1), sent(1, full_, true, 2), sent(2, full_, true, 3),
                         sent(3, special_, false, 4), sent(4, lead_, true, 0),
                         sent(5, full_, true, 6), sent(6, full_, true, 7), sent(7, full_, true, 8),
                         sent(8, special_, false, 9), sent(9, lead_, true, 0)}));
  EXPECT_TRUE(missed().empty());
  EXPECT_EQ(slot_missed_() + slot_lost_(), 0U);
}

TEST_F(RadioTxTest, WithoutACellEverySlotIsSilentAndNoneIsMissed) {
  start();
  send(10);
  for (int64_t slot = 0; slot < 10; ++slot) {
    EXPECT_EQ(radio_.slots[static_cast<size_t>(slot)], silent(slot));
  }
  EXPECT_TRUE(missed().empty());
  EXPECT_EQ(slot_missed_(), 0U);
}

TEST_F(RadioTxTest, CellBeginsWithTheTargetOfItsFirstTick) {
  start();
  run_cell(6);
  deliver(6);
  send(8);
  EXPECT_EQ(radio_.slots,
            (std::vector<Sent>{silent(0), silent(1), silent(2), silent(3), silent(4),
                               // In the middle of the DL, but with a lead as every burst.
                               sent(5, lead_, true, 0), sent(6, full_, true, 7),
                               sent(7, full_, true, 0)}));
  EXPECT_EQ(missed(), (std::vector<int64_t>{7}));
  EXPECT_EQ(slot_lost_(), 0U);
}

// The slot before the first one was sent when the cell was not known yet.
TEST_F(RadioTxTest, WithoutTimeForTheLeadTheCellBeginsOneSlotLater) {
  start();
  send(6);
  run_cell(6);
  send_delivered(2);
  EXPECT_EQ(radio_.slots[6], sent(6, lead_, true, 0));
  EXPECT_EQ(radio_.slots[7], sent(7, full_, true, 8));
  EXPECT_EQ(missed(), (std::vector<int64_t>{6}));
  EXPECT_EQ(slot_lost_(), 1U);
  EXPECT_EQ(slot_missed_(), 0U);  // L1 was in time
}

TEST_F(RadioTxTest, LateLeadCostsTheSlotBehindIt) {
  start();
  run_cell(5);
  radio_.answers = {{4, TxStatus::late}};
  send(5);
  send_delivered(2);
  EXPECT_EQ(radio_.slots[5], sent(5, lead_, true, 0));
  EXPECT_EQ(radio_.slots[6], sent(6, full_, true, 7));
  EXPECT_EQ(missed(), (std::vector<int64_t>{5}));
  EXPECT_EQ(slot_lost_(), 2U);
}

// Inside of a burst the radio adds the lead (platform.md 1.3): a late slot costs itself only.
TEST_F(RadioTxTest, SlotAfterALateOneIsSentFromItsFirstSample) {
  start_cell();
  radio_.answers = {{0, TxStatus::late}, {1, TxStatus::late}};
  send_delivered(4);
  EXPECT_EQ(radio_.slots[2], sent(2, full_, true, 3));
  EXPECT_EQ(radio_.slots[3], sent(3, special_, false, 4));
  EXPECT_EQ(missed(), (std::vector<int64_t>{0, 1}));
}

TEST_F(RadioTxTest, WithoutALeadInTheConfigurationABurstBeginsWithItsSlot) {
  time_ = std::make_unique<VirtualTime>(kDddsu, SlotClock::Mode::stepped, 0);
  tx_ = std::make_unique<RadioTx>(time_->environment(radio_));
  tx_->start(4);
  next_ = 4;
  run_cell(5);
  send_delivered(2);
  EXPECT_EQ(radio_.slots, (std::vector<Sent>{silent(4), sent(5, full_, true, 6)}));
  EXPECT_EQ(radio_.leads.without_lead.exchange(0), 1);
}

TEST_F(RadioTxTest, CellThatBeginsAfterUlGetsItsLead) {
  start();
  run_cell(5);
  send(5);
  EXPECT_EQ(radio_.slots.back(), sent(4, lead_, true, 0));
  EXPECT_TRUE(missed().empty());
}

TEST_F(RadioTxTest, SlotAfterTheCutoffIsMissedOnce) {
  start_cell();
  send_delivered(1);
  send(1);
  // As zeros, so that burst and antenna stay as they are.
  EXPECT_EQ(radio_.slots.back(), sent(1, full_, true, 0));
  EXPECT_EQ(missed(), (std::vector<int64_t>{1}));
  EXPECT_EQ(slot_missed_(), 1U);

  deliver(1);  // comes in the end, too late
  deliver(2);
  send(1);
  EXPECT_EQ(radio_.slots.back(), sent(2, full_, true, 3));
  EXPECT_TRUE(missed().empty());
  EXPECT_EQ(slot_missed_(), 1U);
  EXPECT_EQ(slot_lost_(), 0U);  // it was on air, as zeros
}

TEST_F(RadioTxTest, SlotThatL1LeavesOutIsMissedAndTheNextOneKept) {
  start_cell();
  deliver(2);
  deliver(3);
  send(4);
  EXPECT_EQ(radio_.slots,
            (std::vector<Sent>{sent(0, full_, true, 0), sent(1, full_, true, 0),
                               sent(2, full_, true, 3), sent(3, special_, false, 4)}));
  EXPECT_EQ(missed(), (std::vector<int64_t>{0, 1}));
  EXPECT_EQ(slot_missed_(), 2U);
}

// L1 may write to the samples again as soon as their slot has left the ring: not before transmit()
// has returned, whatever it says. Slots that are not sent do not stay.
TEST_F(RadioTxTest, SlotStaysInTheRingUntilItIsSent) {
  start_cell();
  radio_.tx_slot = &time_->link->tx_slot;
  radio_.answers = {{1, TxStatus::late}};
  deliver(0);
  deliver(1);
  deliver(3);
  send(4);  // slot 2 is missing
  EXPECT_EQ(radio_.waiting, (std::vector<size_t>{3, 2, 1, 1}));
  EXPECT_EQ(radio_.tx_slot->size(), 0U);
  deliver(3);  // too late
  deliver(5);
  send(2);  // slot 4 is an UL slot
  EXPECT_EQ(radio_.waiting, (std::vector<size_t>{3, 2, 1, 1, 2, 1}));
  EXPECT_EQ(radio_.tx_slot->size(), 0U);
}

TEST_F(RadioTxTest, LateSlotIsReportedOnce) {
  start_cell();
  radio_.answers = {{1, TxStatus::late}, {2, TxStatus::late}, {4, TxStatus::late}};
  send_delivered(2);  // slot 1 came in time from L1, but the radio did not take it
  send(1);            // slot 2 did neither
  EXPECT_EQ(missed(), (std::vector<int64_t>{1, 2}));
  EXPECT_EQ(slot_missed_(), 1U);
  EXPECT_EQ(host_late_(), 2U);
  EXPECT_EQ(slot_lost_(), 2U);
  send_delivered(2);  // slot 4 has a lead, but nothing that ran-slot knows of
  EXPECT_TRUE(missed().empty());
  EXPECT_EQ(host_late_(), 3U);
  EXPECT_EQ(slot_lost_(), 3U);
}

TEST_F(RadioTxTest, LateSilenceIsNoLoss) {
  start();
  radio_.answers = {{0, TxStatus::late}, {4, TxStatus::late}};
  send(5);
  EXPECT_EQ(host_late_() + slot_lost_(), 0U);
  EXPECT_EQ(status().state, RadioState::running);
}

TEST_F(RadioTxTest, CellThatStopsInABurstEndsIt) {
  start_cell();
  send_delivered(2);
  time_->link->running = false;
  time_->shared.first_target = kNoSlot;
  send(5);
  EXPECT_EQ(std::vector<Sent>(radio_.slots.begin() + 2, radio_.slots.end()),
            (std::vector<Sent>{sent(2, full_, true, 0), sent(3, special_, false, 0), silent(4),
                               silent(5), silent(6)}));
  EXPECT_TRUE(missed().empty());
}

// The cell stops when L1 has delivered its last slot, but before that one is sent.
TEST_F(RadioTxTest, LastSlotOfTheCellIsReportedToo) {
  start_cell();
  radio_.answers = {{2, TxStatus::late}};
  send_delivered(2);
  deliver(2);
  time_->link->running = false;
  send(2);
  EXPECT_EQ(radio_.slots[2], sent(2, full_, true, 3));
  EXPECT_EQ(radio_.slots[3], silent(3));
  EXPECT_EQ(missed(), (std::vector<int64_t>{2}));
}

TEST_F(RadioTxTest, AfterALateSlotNoBurstIsOpen) {
  start_cell();
  radio_.answers = {{1, TxStatus::late}};
  send_delivered(2);
  time_->link->running = false;
  send(1);
  EXPECT_EQ(radio_.slots.back(), silent(2));
}

TEST_F(RadioTxTest, FullRingDropsTheIndication) {
  start_cell({1, 1, 0, 0, 0});
  send(20);
  EXPECT_EQ(missed().size(), 16U);
  EXPECT_EQ(dropped_(), 4U);
  EXPECT_EQ(slot_missed_(), 20U);
}

TEST_F(RadioTxTest, SlotNumbersWrap) {
  start(kDddsu, kSlotPointPeriod - 6);  // slot 4 of the pattern
  run_cell(kSlotPointPeriod - 5);
  send_delivered(6);
  deliver(kSlotPointPeriod + 1);  // slot 0 of the new count is left out
  send(2);
  EXPECT_EQ(missed(), (std::vector<int64_t>{0}));
  EXPECT_EQ(radio_.slots.back().active, full_);
  EXPECT_NE(radio_.slots.back().level, 0);
}

TEST_F(RadioTxTest, ManyLossesChangeTheState) {
  start_cell();
  for (int64_t slot = 0; slot < 100; ++slot) radio_.answers[slot] = TxStatus::late;
  send_delivered(2);
  EXPECT_EQ(status().state, RadioState::running);
  send_delivered(1);
  EXPECT_EQ(status().state, RadioState::degraded);
  EXPECT_EQ(time_->metrics.radio_state.value(), 1);
  send_delivered(46);
  EXPECT_EQ(status().state, RadioState::degraded);
  send_delivered(1);  // the 50th
  EXPECT_EQ(status(), (RadioStatus{RadioState::restart, RestartCause::tx_losses}));
  EXPECT_EQ(time_->metrics.radio_state.value(), 2);
  EXPECT_FALSE(radio_.stopped.load());
  tx_->start(200);
  EXPECT_EQ(status(), RadioStatus{});
  EXPECT_EQ(time_->metrics.radio_state.value(), 0);
}

TEST_F(RadioTxTest, DeviceErrorEndsTheCalls) {
  start_cell();
  radio_.answers = {{1, TxStatus::device_error}};
  send_delivered(4);
  send(1);
  EXPECT_EQ(radio_.slots.size(), 2U);
  EXPECT_TRUE(time_->shared.tx_failed.load());
  EXPECT_FALSE(radio_.stopped.load());  // in realtime mode only the set-up thread does that
  EXPECT_EQ(status(), (RadioStatus{RadioState::restart, RestartCause::device_error}));
  EXPECT_EQ(missed(), (std::vector<int64_t>{1, 2, 3}));  // ran-slot sends on until the cell stops
}

TEST_F(RadioTxTest, FailureOfTheReceiverEndsTheCalls) {
  start_cell();
  send_delivered(1);
  time_->shared.rx_failed_from = 0;
  time_->shared.rx_failure = RestartCause::no_data;
  send_delivered(2);
  EXPECT_EQ(radio_.slots.size(), 1U);
  EXPECT_FALSE(time_->shared.tx_failed.load());
  EXPECT_EQ(status(), (RadioStatus{RadioState::restart, RestartCause::no_data}));
  EXPECT_EQ(missed(), (std::vector<int64_t>{1, 2}));
}

TEST_F(RadioTxTest, TimeoutOfTheDeviceLosesTheSlot) {
  start_cell();
  radio_.answers = {{1, TxStatus::timeout}};
  send_delivered(3);
  // The contract of `late` does not hold here, so the next burst begins with a lead.
  EXPECT_EQ(radio_.slots[2], sent(2, lead_, true, 0));
  EXPECT_EQ(missed(), (std::vector<int64_t>{1, 2}));
  EXPECT_EQ(slot_lost_(), 2U);
  EXPECT_EQ(host_late_(), 0U);
  EXPECT_EQ(radio_.slots.size(), 3U);
}

// The unit of loss is the slot (platform.md 1.3): 6 late packets, the underrun before them and the
// slot that transmit() refused.
TEST_F(RadioTxTest, EventsOfOneSlotCountOnce) {
  start_cell();
  radio_.answers = {{2, TxStatus::late}};
  send_delivered(3);
  EXPECT_EQ(slot_lost_(), 1U);
  auto& events = time_->shared.events;
  ASSERT_TRUE(events.try_push({RadioEventType::tx_underflow, 2 * kSlot}));
  ASSERT_TRUE(events.try_push({RadioEventType::tx_underflow, 1 * kSlot + 5}));
  for (int64_t packet = 0; packet < 6; ++packet) {
    ASSERT_TRUE(events.try_push({RadioEventType::tx_late, kSlot + packet * kPacket}));
  }
  send_delivered(1);
  EXPECT_EQ(slot_lost_(), 2U);
  EXPECT_EQ(status().state, RadioState::running);
  ASSERT_TRUE(events.try_push({RadioEventType::tx_sequence_error, 0}));
  send_delivered(1);
  EXPECT_EQ(slot_lost_(), 3U);
  EXPECT_EQ(status().state, RadioState::degraded);
  EXPECT_TRUE(missed().size() == 1);  // events come too late for ran-slot
}

TEST_F(RadioTxTest, OverflowIsAStateButNoLostSlot) {
  start_cell();
  ASSERT_TRUE(time_->shared.events.try_push({RadioEventType::rx_overflow, 5}));
  send_delivered(1);
  EXPECT_EQ(slot_lost_(), 0U);
  EXPECT_EQ(status().state, RadioState::degraded);
}

TEST_F(RadioTxTest, EventsOfTheStreamBeforeAreIgnored) {
  start(kDddsu, 100);
  run_cell(100);
  ASSERT_TRUE(time_->shared.events.try_push({RadioEventType::rx_overflow, 100 * kSlot - 1}));
  send_delivered(1);
  EXPECT_EQ(status().state, RadioState::running);
}

TEST_F(RadioTxTest, StopEndsTheLoop) {
  start();
  time_->stop = true;
  EXPECT_FALSE(tx_->run_once(time_->stop));
  EXPECT_TRUE(radio_.slots.empty());
}

// --- Stepped mode ------------------------------------------------------------------------------

class SteppedRadioTx : public RadioTxTest {
 protected:
  void start_stepped() {
    time_ = std::make_unique<VirtualTime>(kDddsu);
    for (auto& from : time_->shared.cell_from) from = kNoSlot;
    time_->shared.stepped_to = 3;  // the target of the first tick is slot 4
    tx_ = std::make_unique<RadioTx>(time_->environment(radio_, true));
    tx_->start(0);
  }
  void step(int64_t due, int64_t cell) {
    time_->shared.cell_from[static_cast<size_t>(due % 32)] = cell;
    time_->shared.stepped_to = due;
    time_->link->radio_tx.notify();
  }
};

TEST_F(SteppedRadioTx, SlotsBeforeTheFirstTargetDoNotWait) {
  start_stepped();
  send(4);  // would wait for ever
  EXPECT_EQ(radio_.slots, (std::vector<Sent>{silent(0), silent(1), silent(2), silent(3)}));
  EXPECT_EQ(time_->shared.tx_done.load(), 4);
}

TEST_F(SteppedRadioTx, SeesTheCellAsOfTheStepOfItsSlot) {
  start_stepped();
  send(4);
  // The driver is ahead: the cell starts with slot 5 and has stopped again after slot 6.
  step(4, 5);
  deliver(5);
  step(5, 5);
  deliver(6);
  step(6, 5);
  step(7, kNoSlot);
  time_->link->running = false;
  send(4);
  EXPECT_EQ(std::vector<Sent>(radio_.slots.begin() + 4, radio_.slots.end()),
            (std::vector<Sent>{sent(4, lead_, true, 0), sent(5, full_, true, 6),
                               sent(6, full_, true, 7), sent(7, full_, true, 0)}));
  EXPECT_TRUE(missed().empty());
}

// An event counts from the same slot on, whether it was there early or late: tick 7 was made when
// radio-tx was done with slot 6, so only the events up to slot 5 are complete then.
TEST_F(SteppedRadioTx, EventsCountFromAFixedSlotOn) {
  start_stepped();
  send(4);
  auto& events = time_->shared.events;
  ASSERT_TRUE(events.try_push({RadioEventType::rx_overflow, 5 * kSlot + 9}));
  for (int64_t slot = 4; slot < 10; ++slot) {
    step(slot, kNoSlot);
    send(1);
    EXPECT_EQ(status().state, RadioState::running) << slot;
  }
  step(10, kNoSlot);
  send(1);
  EXPECT_EQ(status().state, RadioState::degraded);
}

TEST_F(SteppedRadioTx, FailureOfTheReceiverCountsFromItsStepOn) {
  start_stepped();
  send(4);
  time_->shared.rx_failed_from = 6;
  time_->shared.rx_failure = RestartCause::device_error;
  step(6, kNoSlot);
  send(2);
  EXPECT_EQ(status().state, RadioState::running);
  send(1);
  EXPECT_EQ(status().state, RadioState::restart);
  EXPECT_EQ(radio_.slots.size(), 6U);
}

TEST_F(SteppedRadioTx, DeviceErrorEndsTheReception) {
  start_stepped();
  send(4);
  radio_.answers = {{4, TxStatus::device_error}};
  step(7, kNoSlot);  // tick 4: radio-rx has taken all that was sent
  send(1);
  EXPECT_TRUE(time_->shared.tx_failed.load());
  EXPECT_TRUE(radio_.stopped.load());
  EXPECT_EQ(time_->shared.tx_done.load(), 5);
}

}  // namespace
}  // namespace gstack::gnb
