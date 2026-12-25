// Which slot is sent when, and from what (docs/phy.md 6.4), with the clock in the hands of the
// test. The times are those of the 20 MHz cell: a message is waited for until T(n) - 370 us, a slot
// is not begun behind T(n) - 270 us.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "common/metrics/metrics.h"
#include "common/rt/guard.h"
#include "phy/processor/control_cell.h"
#include "phy/processor/dl_indications.h"
#include "phy/processor/dl_message.h"
#include "phy/processor/dl_transmitter.h"
#include "tests/common/rt_guard/require.h"
#include "tests/phy/backend/downlink_cell.h"
#include "tests/phy/processor_dl/rig.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::phy {
namespace {

using test::Rig;

constexpr int64_t kLead = 3;              // dl_lead_slots + 1: tick k is for slot k + 3
constexpr int64_t kLastMessageUs = -370;  // T(n) - (250 + 120) us
constexpr int64_t kLastStartUs = -270;    // T(n) - 270 us
constexpr int64_t kPeriod = 1'000'000;    // a slot with number 0 of the TDD period, 7D1S2U

struct Seen {
  int64_t slot;
  ErrorCode code;
  friend bool operator==(const Seen&, const Seen&) = default;
};
std::ostream& operator<<(std::ostream& out, const Seen& seen) {
  return out << "{slot " << seen.slot << ", code " << static_cast<int>(seen.code) << '}';
}

// What has been added to a counter since the test began.
class Count {
 public:
  explicit Count(const char* name) : counter_(metrics::counter(name)), before_(counter_.value()) {}
  uint64_t operator()() const { return counter_.value() - before_; }

 private:
  const metrics::Counter& counter_;
  uint64_t before_;
};

class Transmitter : public testing::Test {
 protected:
  explicit Transmitter(const char* cell_name = "20mhz", bool realtime = true)
      : cell_name_(cell_name),
        rig(backend::DownlinkCell(cell_name).config()),
        context_(std::make_unique<CellContext>(rig.cell)),
        ports_(rig.ports()),
        indications_(ports_),
        transmitter(rig.options(realtime), ports_, indications_) {
    transmitter.configure(*context_);
  }

  // Start and the first message: slot kPeriod is the next one afterwards.
  void run_to_period() {
    // Slot 7 of a period is the special one, 8 and 9 are UL slots.
    rig.set_time(kPeriod - 3 - kLead, 100);
    transmitter.start();
    rig.set_time(kPeriod - 3 - kLead, 200);
    rig.write(rig.message(kPeriod - 3));
    serve();
    ASSERT_EQ(sent(), std::vector<int64_t>{kPeriod - 3});
    ASSERT_EQ(errors(), std::vector<Seen>{});
  }

  bool serve() {
    const rt::RtScope scope;
    return transmitter.serve();
  }
  // As in tick k: the message for slot k + 3, 200 us after the slot k has begun.
  void run_tick(int64_t slot) {
    rig.set_time(slot, 200);
    if (context_->symbols.dl[slot_point(slot + kLead).slot] != 0) {
      rig.write(rig.message(slot + kLead));
    }
    serve();
  }

  // Slots in tx_slot, counted as in the test. Checks what has to hold for each of them.
  std::vector<int64_t> sent() {
    std::vector<int64_t> slots;
    for (const TxSlot& slot : rig.take_tx_slots()) {
      const int64_t count = slot_count_at(slot.time, rig.slot_samples());
      EXPECT_EQ(slot.time, slot_start_sample(count, rig.slot_samples()));
      EXPECT_EQ(slot.slot, slot_point(count));
      EXPECT_EQ(slot.tx_active_mask & ~context_->symbols.dl[slot.slot.slot], 0);
      slots.push_back(count);
    }
    return slots;
  }
  std::vector<Seen> errors() {
    std::vector<Seen> seen;
    for (const PhyIndication& indication : rig.take_dl_indications()) {
      EXPECT_EQ(indication.type, PhyIndication::Type::Error);
      EXPECT_EQ(indication.error.message, MessageId::DlTti);
      EXPECT_EQ(indication.error.pdu_type, PduType::None);
      seen.push_back(
          {kPeriod + slot_distance(indication.slot, slot_point(kPeriod)), indication.error.code});
    }
    return seen;
  }

  const char* cell_name_;
  Rig rig;
  std::unique_ptr<CellContext> context_;
  L1Ports ports_;
  DlIndications indications_;
  DlTransmitter transmitter;
};

// --- The first slot -----------------------------------------------------------------------------

// In slot s, the tick of slot s may still be missing; its message is for s + 3.
TEST_F(Transmitter, BeginsWithTheTickOfTheSlotOnAir) {
  rig.set_time(kPeriod, 100);
  transmitter.start();
  rig.write(rig.message(kPeriod + 3));
  EXPECT_TRUE(serve());
  EXPECT_EQ(sent(), std::vector<int64_t>{kPeriod + 3});
  EXPECT_EQ(errors(), std::vector<Seen>{});
}

TEST_F(Transmitter, BeginsWithALaterTick) {
  rig.set_time(kPeriod, 100);
  transmitter.start();
  EXPECT_FALSE(serve());
  rig.set_time(kPeriod + 1, 200);
  rig.write(rig.message(kPeriod + 4));
  EXPECT_TRUE(serve());
  EXPECT_EQ(sent(), std::vector<int64_t>{kPeriod + 4});
  EXPECT_EQ(errors(), std::vector<Seen>{});
}

// Its targets are UL slots until slot 10.
TEST_F(Transmitter, BeginsBehindTheUplinkSlots) {
  rig.set_time(kPeriod + 4, 400);
  transmitter.start();
  EXPECT_EQ(transmitter.wake_ns(), rig.clock.slot_start_ns(kPeriod + 10) + 1'000 * kLastMessageUs);
  run_tick(kPeriod + 5);
  run_tick(kPeriod + 6);
  EXPECT_EQ(sent(), std::vector<int64_t>{});
  run_tick(kPeriod + 7);
  EXPECT_EQ(sent(), std::vector<int64_t>{kPeriod + 10});
  EXPECT_EQ(errors(), std::vector<Seen>{});
}

TEST_F(Transmitter, BeginsWithoutAMessage) {
  rig.set_time(kPeriod, 100);
  transmitter.start();
  rig.set_time(kPeriod + 4, kLastMessageUs - 1);
  EXPECT_FALSE(serve());
  rig.set_time(kPeriod + 4, kLastMessageUs);
  EXPECT_TRUE(serve());
  EXPECT_EQ(sent(), std::vector<int64_t>{kPeriod + 4});
  EXPECT_EQ(errors(), (std::vector<Seen>{{kPeriod + 4, ErrorCode::LateRequest}}));
}

TEST_F(Transmitter, SleepsWhileTheCellIsOff) {
  EXPECT_EQ(transmitter.wake_ns(), std::numeric_limits<int64_t>::max());
  rig.set_time(kPeriod, 0);
  EXPECT_FALSE(serve());
  transmitter.start();
  transmitter.stop();
  EXPECT_EQ(transmitter.wake_ns(), std::numeric_limits<int64_t>::max());
  rig.set_time(kPeriod + 20, 0);
  EXPECT_FALSE(serve());
  EXPECT_EQ(sent(), std::vector<int64_t>{});
}

// --- Messages in time, late and missing ---------------------------------------------------------

TEST_F(Transmitter, SendsAtOnceWhatIsInTime) {
  run_to_period();
  std::vector<int64_t> expected;
  for (int64_t slot = kPeriod; slot < kPeriod + 40; ++slot) {
    run_tick(slot - kLead);
    if (slot % 10 < 8) {
      expected.push_back(slot);
    }
    EXPECT_EQ(sent(), expected) << slot;
    EXPECT_EQ(rig.blocks_in_use(), 0U);
    expected.clear();
  }
  EXPECT_EQ(errors(), std::vector<Seen>{});
}

TEST_F(Transmitter, WaitsForAMessageUntilTheLastMoment) {
  run_to_period();
  EXPECT_EQ(transmitter.wake_ns(), rig.clock.slot_start_ns(kPeriod) + 1'000 * kLastMessageUs);
  rig.set_time(kPeriod, kLastMessageUs - 1);
  EXPECT_FALSE(serve());
  // In time, however late it is.
  rig.write(rig.message(kPeriod));
  EXPECT_TRUE(serve());
  EXPECT_EQ(sent(), std::vector<int64_t>{kPeriod});
  EXPECT_EQ(errors(), std::vector<Seen>{});
}

TEST_F(Transmitter, GoesOnWithoutAMessage) {
  const Count late("sched_late");
  run_to_period();
  EXPECT_EQ(late(), 0U);
  rig.set_time(kPeriod, kLastMessageUs);
  EXPECT_TRUE(serve());
  EXPECT_EQ(late(), 1U);
  EXPECT_EQ(sent(), std::vector<int64_t>{kPeriod});
  EXPECT_EQ(errors(), (std::vector<Seen>{{kPeriod, ErrorCode::LateRequest}}));
  // The message comes after all: LateRequest is not repeated, the TB is given back.
  rig.write(rig.message(kPeriod));
  EXPECT_EQ(rig.blocks_in_use(), 1U);
  EXPECT_TRUE(serve());
  EXPECT_EQ(rig.blocks_in_use(), 0U);
  EXPECT_EQ(sent(), std::vector<int64_t>{});
  EXPECT_EQ(errors(), std::vector<Seen>{});
  run_tick(kPeriod + 1 - kLead);
  EXPECT_EQ(sent(), std::vector<int64_t>{kPeriod + 1});
  EXPECT_EQ(errors(), std::vector<Seen>{});
}

// For a slot that L2 has left out, no message comes behind the one of the next slot.
TEST_F(Transmitter, DoesNotWaitForAMessageThatIsLeftOut) {
  run_to_period();
  rig.set_time(kPeriod - 1, 200);
  rig.write(rig.message(kPeriod + 2));
  EXPECT_TRUE(serve());
  EXPECT_EQ(sent(), (std::vector<int64_t>{kPeriod, kPeriod + 1, kPeriod + 2}));
  EXPECT_EQ(errors(), (std::vector<Seen>{{kPeriod, ErrorCode::LateRequest},
                                         {kPeriod + 1, ErrorCode::LateRequest}}));
}

TEST_F(Transmitter, CountsLateMessagesAcrossTheUplink) {
  run_to_period();
  for (int64_t slot = kPeriod; slot < kPeriod + 10; ++slot) {
    rig.set_time(slot, kLastMessageUs);
    serve();
  }
  EXPECT_EQ(sent().size(), 8U);
  EXPECT_EQ(errors().size(), 8U);
  // All of them are too late now, and none is a surprise.
  for (int64_t slot = kPeriod; slot < kPeriod + 8; ++slot) {
    rig.write(rig.message(slot));
  }
  serve();
  EXPECT_EQ(rig.blocks_in_use(), 0U);
  EXPECT_EQ(sent(), std::vector<int64_t>{});
  EXPECT_EQ(errors(), std::vector<Seen>{});
}

// --- l1-dl itself is late -----------------------------------------------------------------------

TEST_F(Transmitter, LeavesASlotOutThatCannotBeInTime) {
  const Count late("dl_start_late");
  run_to_period();
  rig.write(rig.message(kPeriod));
  EXPECT_EQ(late(), 0U);
  rig.set_time(kPeriod, kLastStartUs + 1);
  EXPECT_TRUE(serve());
  EXPECT_EQ(late(), 1U);
  EXPECT_EQ(rig.blocks_in_use(), 0U);
  EXPECT_EQ(sent(), std::vector<int64_t>{});
  EXPECT_EQ(errors(), std::vector<Seen>{});  // SlotMissed comes from radio-tx
  // The delay does not go on to the next one.
  rig.write(rig.message(kPeriod + 1));
  EXPECT_TRUE(serve());
  EXPECT_EQ(sent(), std::vector<int64_t>{kPeriod + 1});
}

TEST_F(Transmitter, BeginsASlotUntilTheLastMoment) {
  run_to_period();
  rig.write(rig.message(kPeriod));
  rig.set_time(kPeriod, kLastStartUs - 1);
  EXPECT_TRUE(serve());
  EXPECT_EQ(sent(), std::vector<int64_t>{kPeriod});
}

TEST_F(Transmitter, CatchesUpAfterAStall) {
  run_to_period();
  rig.set_time(kPeriod + 100, 0);
  EXPECT_TRUE(serve());
  EXPECT_FALSE(serve());
  // 80 DL slots without a message until slot 100. None of them can still be sent.
  EXPECT_EQ(sent(), std::vector<int64_t>{});
  const std::vector<Seen> seen = errors();
  ASSERT_EQ(seen.size(), 63U) << "the last place is that of a ControlResponse";
  EXPECT_TRUE(std::ranges::all_of(
      seen, [](const Seen& error) { return error.code == ErrorCode::LateRequest; }));
  EXPECT_EQ(transmitter.wake_ns(), rig.clock.slot_start_ns(kPeriod + 101) + 1'000 * kLastMessageUs);
}

TEST_F(Transmitter, DropsASlotForWhichThereIsNoRoom) {
  const Count dropped("tx_slot_dropped");
  run_to_period();
  for (int64_t slot = kPeriod; slot < kPeriod + 20; ++slot) {
    EXPECT_EQ(dropped(), static_cast<uint64_t>(std::clamp<int64_t>(slot - kPeriod - 10, 0, 8)));
    run_tick(slot - kLead);
  }
  EXPECT_EQ(dropped(), 8U);  // the second period
  EXPECT_EQ(rig.blocks_in_use(), 0U);
  EXPECT_EQ(sent(), (std::vector<int64_t>{kPeriod, kPeriod + 1, kPeriod + 2, kPeriod + 3,
                                          kPeriod + 4, kPeriod + 5, kPeriod + 6, kPeriod + 7}));
  run_tick(kPeriod + 20 - kLead);
  EXPECT_EQ(sent(), std::vector<int64_t>{kPeriod + 20});
}

// tx_samples has 20 places, and radio-tx holds a slot in tx_slot while it reads the samples. If it
// stands still that long and L1 has left out the slots in between, the ring is not full, but the
// place is in use.
TEST_F(Transmitter, LeavesTheSamplesAloneThatAreStillSent) {
  static_assert(Rig::kRingSlots == 20);
  const Count dropped("tx_slot_dropped");
  run_to_period();
  run_tick(kPeriod - kLead);  // stays in tx_slot
  rig.set_time(kPeriod + 20 - kLead, 200);
  EXPECT_TRUE(serve());  // all of them too late to begin
  EXPECT_EQ(dropped(), 0U);
  rig.write(rig.message(kPeriod + 20));
  EXPECT_TRUE(serve());
  EXPECT_EQ(dropped(), 1U);
  EXPECT_EQ(rig.blocks_in_use(), 0U);
  // The next place is free.
  run_tick(kPeriod + 21 - kLead);
  EXPECT_EQ(sent(), (std::vector<int64_t>{kPeriod, kPeriod + 21}));
  run_tick(kPeriod + 22 - kLead);
  EXPECT_EQ(sent(), std::vector<int64_t>{kPeriod + 22});
  EXPECT_EQ(dropped(), 1U);
}

// --- Messages of other slots --------------------------------------------------------------------

// Whatever such a message says, the next slot still gets its own one.
TEST_F(Transmitter, IgnoresMessagesOfOtherSlots) {
  run_to_period();
  rig.set_time(kPeriod - kLead, 200);
  const auto expect_ignored = [&](DlSlotRequest message, SlotPoint slot) {
    message.dl_tti.slot = slot;
    rig.write(message);
    EXPECT_TRUE(serve());
    EXPECT_EQ(rig.blocks_in_use(), 0U);
    EXPECT_EQ(sent(), std::vector<int64_t>{});
    const std::vector<PhyIndication> seen = rig.take_dl_indications();
    ASSERT_EQ(seen.size(), 1U);
    EXPECT_EQ(seen[0].slot, slot);
    EXPECT_EQ(seen[0].error.message, MessageId::DlTti);
    EXPECT_EQ(seen[0].error.code, ErrorCode::SfnOutOfSync);
  };
  const SlotPoint next = slot_point(kPeriod);
  expect_ignored(rig.message(kPeriod - 3), slot_point(kPeriod - 3));  // sent before
  expect_ignored(rig.message(kPeriod), slot_point(kPeriod - 2));      // an UL slot of the past
  expect_ignored(rig.message(kPeriod), slot_point(kPeriod + 8));      // and one to come
  expect_ignored(rig.message(kPeriod), slot_point(kPeriod + 2));      // no tick has asked for it
  expect_ignored(rig.message(kPeriod), slot_point(kPeriod + 20));
  expect_ignored(rig.message(kPeriod), slot_point(kPeriod - 100));
  expect_ignored(rig.message(kPeriod), {.hsfn = next.hsfn, .sfn = next.sfn, .slot = 20});
  expect_ignored(rig.message(kPeriod), {.hsfn = next.hsfn, .sfn = 1'024, .slot = 0});
  expect_ignored(rig.message(kPeriod), {.hsfn = 1'024, .sfn = next.sfn, .slot = 0});
  rig.write(rig.message(kPeriod));
  EXPECT_TRUE(serve());
  EXPECT_EQ(sent(), std::vector<int64_t>{kPeriod});
  EXPECT_EQ(errors(), std::vector<Seen>{});
}

// The tick may come up to N_TA,offset before its slot begins, 13 us.
TEST_F(Transmitter, TakesTheMessageOfAnEarlyTick) {
  run_to_period();
  rig.write(rig.message(kPeriod));
  rig.set_time(kPeriod + 1 - kLead, -13);
  rig.write(rig.message(kPeriod + 1));
  serve();
  EXPECT_EQ(sent(), (std::vector<int64_t>{kPeriod, kPeriod + 1}));
  EXPECT_EQ(errors(), std::vector<Seen>{});
}

// --- Stop ---------------------------------------------------------------------------------------

TEST_F(Transmitter, StopDropsWhatIsLeft) {
  run_to_period();
  for (int64_t slot = kPeriod; slot < kPeriod + 8; ++slot) {
    rig.write(rig.message(slot));
  }
  EXPECT_EQ(rig.blocks_in_use(), 8U);
  {
    const rt::RtScope scope;
    transmitter.stop();
  }
  EXPECT_EQ(rig.blocks_in_use(), 0U);
  EXPECT_FALSE(serve());
  EXPECT_EQ(sent(), std::vector<int64_t>{});
  // Now it is an error of L2.
  rig.write(rig.message(kPeriod + 10));
  EXPECT_TRUE(serve());
  EXPECT_EQ(rig.blocks_in_use(), 0U);
  EXPECT_EQ(errors(), (std::vector<Seen>{{kPeriod + 10, ErrorCode::InvalidState}}));
}

// The LateRequests of the cell before say nothing of this one: its slots have had none.
TEST_F(Transmitter, StartForgetsTheLateMessages) {
  run_to_period();
  for (const int64_t slot : {kPeriod, kPeriod + 1}) {
    rig.set_time(slot, kLastMessageUs);
    EXPECT_TRUE(serve());
  }
  EXPECT_EQ(sent(), (std::vector<int64_t>{kPeriod, kPeriod + 1}));
  EXPECT_EQ(errors().size(), 2U);
  transmitter.stop();
  transmitter.start();
  // The first slot can be kPeriod + 3.
  rig.write(rig.message(kPeriod + 2));
  EXPECT_TRUE(serve());
  EXPECT_EQ(sent(), std::vector<int64_t>{});
  EXPECT_EQ(errors(), (std::vector<Seen>{{kPeriod + 2, ErrorCode::SfnOutOfSync}}));
}

// The numbers begin again at 0, the sample time goes on.
TEST_F(Transmitter, GoesOnBehindTheLastHyperframe) {
  constexpr int64_t kWrap = kSlotPointPeriod;
  rig.set_time(kWrap - 10, 100);
  transmitter.start();
  std::vector<int64_t> expected;
  for (int64_t slot = kWrap - 10 + kLead; slot < kWrap + 5; ++slot) {
    run_tick(slot - kLead);
    if (slot % 10 < 8) {
      expected.push_back(slot);
    }
  }
  expected.resize(8);  // tx_slot is not emptied in between
  EXPECT_EQ(sent(), expected);
  EXPECT_TRUE(rig.take_dl_indications().empty());
}

// --- What a message brings ---------------------------------------------------------------------

// Whatever L2 says of the place of a TB, L1 reads nothing outside of the block.
TEST(DlMessageTest, TbsLieWithinTheirBlocks) {
  Rig rig(backend::DownlinkCell("20mhz").config());
  constexpr uint32_t kBlock = 16'384;  // docs/phy.md 6.1
  struct Window {
    uint32_t offset, length;
    bool is_inside;
  };
  for (const Window& window : {Window{0, kBlock, true}, Window{kBlock - 100, 100, true},
                               Window{1, kBlock, false}, Window{kBlock - 99, 100, false},
                               Window{0, kBlock + 1, false}, Window{kBlock + 1, 100, false},
                               Window{UINT32_MAX - 49, 100, false}, Window{0, UINT32_MAX, false}}) {
    DlSlotRequest request = rig.message(kPeriod);
    BufferRef& tb = request.tx_data.tbs[0].tb;
    ASSERT_EQ(tb.block->capacity, kBlock);
    const uint8_t* const begin = tb.block->data();
    tb.offset = window.offset;
    tb.len = window.length;
    rig.write(request);
    DlMessage message;
    ASSERT_TRUE(message.take(rig.phy_dl));
    const std::span<const uint8_t> bytes = message.tb(0);
    EXPECT_EQ(bytes.size(), window.is_inside ? window.length : 0) << window.offset;
    if (window.is_inside) {
      EXPECT_EQ(bytes.data(), begin + window.offset);
    }
  }
}

TEST_F(Transmitter, SendsNoTbFromOutsideOfItsBlock) {
  run_to_period();
  rig.set_time(kPeriod - kLead, 200);
  DlSlotRequest message = rig.message(kPeriod);
  BufferRef& tb = message.tx_data.tbs[0].tb;
  tb.offset = tb.block->capacity - tb.len + 1;
  rig.write(message);
  EXPECT_TRUE(serve());
  EXPECT_EQ(sent(), std::vector<int64_t>{kPeriod});
  const std::vector<PhyIndication> seen = rig.take_dl_indications();
  ASSERT_EQ(seen.size(), 1U);
  EXPECT_EQ(seen[0].error.message, MessageId::TxData);
  EXPECT_EQ(seen[0].error.code, ErrorCode::TxErr);
}

// Full scale is 0 dBFS: at -14 dBFS no peak gets there, at -1 dBFS many do.
TEST_F(Transmitter, CountsTheClippedSamples) {
  const Count clipped("tx_clipped");
  run_to_period();
  EXPECT_EQ(clipped(), 0U);
  transmitter.stop();
  ConfigRequest loud = rig.cell;
  ASSERT_EQ(loud.dl_rms_dbfs, -14);
  loud.dl_rms_dbfs = -1;
  const std::unique_ptr<CellContext> before =
      std::exchange(context_, std::make_unique<CellContext>(loud));
  transmitter.configure(*context_);
  run_to_period();
  EXPECT_GT(clipped(), 0U);
}

// --- 40 MHz, stepped mode -----------------------------------------------------------------------

class Transmitter40Mhz : public Transmitter {
 protected:
  Transmitter40Mhz() : Transmitter("40mhz") {}
};

TEST_F(Transmitter40Mhz, HasALargerBudget) {
  rig.set_time(kPeriod, 100);
  transmitter.start();
  EXPECT_EQ(transmitter.wake_ns(), rig.clock.slot_start_ns(kPeriod + 4) - 470'000);
}

class SteppedTransmitter : public Transmitter {
 protected:
  SteppedTransmitter() : Transmitter("20mhz", false) {}
  void step(int64_t due) {
    const rt::RtScope scope;
    transmitter.send_until(slot_point(due));
  }
};

TEST_F(SteppedTransmitter, StepIsTheLastMoment) {
  rig.set_time(kPeriod - kLead - 1, 0);
  step(kPeriod - 1);
  transmitter.start();
  EXPECT_EQ(sent(), std::vector<int64_t>{});
  rig.write(rig.message(kPeriod));
  // The time does not matter: this one would be far too late.
  rig.set_time(kPeriod + 1, 0);
  step(kPeriod);
  EXPECT_EQ(sent(), std::vector<int64_t>{kPeriod});
  EXPECT_EQ(errors(), std::vector<Seen>{});
  // A message in between and one for a slot behind dl_due.
  rig.write(rig.message(kPeriod + 2));
  rig.write(rig.message(kPeriod + 4));
  step(kPeriod + 3);
  EXPECT_EQ(rig.blocks_in_use(), 0U);
  EXPECT_EQ(sent(), (std::vector<int64_t>{kPeriod + 1, kPeriod + 2, kPeriod + 3}));
  EXPECT_EQ(errors(), (std::vector<Seen>{{kPeriod + 1, ErrorCode::LateRequest},
                                         {kPeriod + 4, ErrorCode::SfnOutOfSync},
                                         {kPeriod + 3, ErrorCode::LateRequest}}));
  step(kPeriod + 3);
  EXPECT_EQ(sent(), std::vector<int64_t>{});
}

}  // namespace
}  // namespace gstack::phy
