#include "tests/ran/fakes/fake_rlc.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <numeric>
#include <optional>
#include <span>
#include <vector>

#include "common/buffer/pool.h"

namespace gstack::ran::fakes {
namespace {

constexpr UeKey kUe{UeIndex{3}, 7};
constexpr BearerId kDrb{.ue = kUe, .lcid = 4, .epoch = 2};
constexpr SlotPoint kSlot{.hsfn = 0, .sfn = 5, .slot = 0};

RlcConfig am() {
  RlcConfig config{};
  config.mode = RlcConfig::Mode::Am;
  config.sn_bits = 18;
  return config;
}
RlcConfig um(uint16_t discard_ms) {
  RlcConfig config{};
  config.mode = RlcConfig::Mode::Um;
  config.sn_bits = 6;
  config.discard_ms = discard_ms;
  return config;
}

std::vector<uint8_t> numbers(size_t count) {
  std::vector<uint8_t> bytes(count);
  std::iota(bytes.begin(), bytes.end(), uint8_t{0});
  return bytes;
}

class FakeRlcTest : public testing::Test {
 protected:
  RlcSdu sdu(size_t bytes, uint32_t pdcp_sn, uint32_t arrival_us = 0) {
    return {.bearer = kDrb,
            .sdu = ran_.buffer(numbers(bytes)).release(),
            .pdcp_sn = pdcp_sn,
            .arrival_us = arrival_us};
  }
  static std::vector<uint8_t> pull(IRlcEntity& entity, size_t room) {
    std::vector<uint8_t> pdu(room);
    pdu.resize(entity.pull_pdu(pdu, kSlot));
    return pdu;
  }
  void receive(IRlcEntity& entity, std::span<const uint8_t> pdu) {
    const BufferPtr tb = ran_.buffer(pdu);
    entity.on_pdu(BufferView(tb, 0, static_cast<uint32_t>(pdu.size())), kSlot);
  }

  FakeRan ran_;
  FakeRlcSink sink_{ran_};
  FakeRlc rlc_{ran_, 2};
};
using FakeRlcDeathTest = FakeRlcTest;

TEST_F(FakeRlcTest, SegmentsToTheRoomThatMacGives) {
  IRlcEntity* const entity = rlc_.open(kDrb, am(), sink_);
  ASSERT_NE(entity, nullptr);
  EXPECT_EQ(entity->pending_bytes(kSlot), 0U);
  EXPECT_EQ(entity->head_arrival_us(), std::nullopt);
  EXPECT_TRUE(pull(*entity, 100).empty());

  entity->push_sdu(sdu(10, 5, 1000));
  entity->push_sdu(sdu(4, 6, 2000));
  EXPECT_EQ(entity->pending_bytes(kSlot), 14 + 2 * kToyRlcHeader);
  EXPECT_EQ(entity->head_arrival_us(), 1000U);
  EXPECT_TRUE(pull(*entity, kToyRlcHeader).empty());  // no room for a byte of data
  EXPECT_EQ(pull(*entity, 7), (std::vector<uint8_t>{1, 0, 0, 0, 1, 2, 3}));
  EXPECT_EQ(pull(*entity, 5), (std::vector<uint8_t>{3, 0, 0, 4, 5}));
  EXPECT_EQ(entity->head_arrival_us(), 1000U);
  EXPECT_EQ(pull(*entity, 100), (std::vector<uint8_t>{2, 0, 0, 6, 7, 8, 9}));
  EXPECT_EQ(entity->head_arrival_us(), 2000U);
  EXPECT_EQ(pull(*entity, 100), (std::vector<uint8_t>{0, 0, 1, 0, 1, 2, 3}));
  EXPECT_EQ(entity->pending_bytes(kSlot), 0U);

  // AM: nothing is delivered before the peer says so.
  EXPECT_TRUE(sink_.statuses.empty());
  rlc_.entity(kUe.index, kDrb.lcid).acknowledge();
  ASSERT_EQ(sink_.statuses.size(), 1U);
  EXPECT_EQ(sink_.statuses[0].type, RlcStatus::Type::Delivered);
  EXPECT_EQ(sink_.statuses[0].value, 6U);
  EXPECT_EQ(sink_.statuses[0].bearer.epoch, kDrb.epoch);
  rlc_.entity(kUe.index, kDrb.lcid).fail_link();
  EXPECT_EQ(sink_.max_retx.size(), 1U);
}

TEST_F(FakeRlcTest, ReassemblesWhatTheUeSends) {
  IRlcEntity* const entity = rlc_.open(kDrb, am(), sink_);
  const std::vector<uint8_t> data = numbers(20);
  for (const std::vector<uint8_t>& pdu : toy_rlc_pdus(data, 1, 10)) {
    receive(*entity, pdu);
  }
  receive(*entity, toy_rlc_pdus(numbers(3), 2, 100).at(0));
  receive(*entity, toy_rlc_pdus(data, 3, 10).at(1));  // the first segment was lost
  receive(*entity, std::array<uint8_t, 3>{0, 0, 4});
  receive(*entity, std::array<uint8_t, 4>{9, 0, 4, 1});
  ASSERT_EQ(sink_.sdus.size(), 2U);
  EXPECT_EQ(sink_.sdus[0].bytes, data);
  EXPECT_EQ(sink_.sdus[1].bytes, numbers(3));
}

// interfaces.h, IRlcSink::on_sdu: a full ring costs nothing in AM and the SDU in UM.
TEST_F(FakeRlcTest, AmDoesNotAcknowledgeWhatTheRingRefused) {
  IRlcEntity* entity = rlc_.open(kDrb, am(), sink_);
  const std::vector<uint8_t> data = numbers(20);
  const std::vector<std::vector<uint8_t>> pdus = toy_rlc_pdus(data, 5, 10);
  ASSERT_EQ(pdus.size(), 3U);
  sink_.sdu_faults.fail(2);
  for (const std::vector<uint8_t>& pdu : pdus) {
    receive(*entity, pdu);
  }
  EXPECT_EQ(rlc_.entity(kUe.index, kDrb.lcid).acknowledged_ul(), std::nullopt);
  receive(*entity, pdus[2]);  // refused once more
  EXPECT_EQ(rlc_.entity(kUe.index, kDrb.lcid).acknowledged_ul(), std::nullopt);
  receive(*entity, pdus[2]);
  EXPECT_EQ(rlc_.entity(kUe.index, kDrb.lcid).acknowledged_ul(), 5);
  ASSERT_EQ(sink_.sdus.size(), 1U);
  EXPECT_EQ(sink_.sdus[0].bytes, data);

  rlc_.close(entity);
  entity = rlc_.open(kDrb, um(75), sink_);
  sink_.sdu_faults.fail();
  for (const std::vector<uint8_t>& pdu : pdus) {
    receive(*entity, pdu);
  }
  receive(*entity, pdus[2]);
  EXPECT_EQ(sink_.sdus.size(), 1U);
}

TEST_F(FakeRlcTest, ReportsAgainWhenTheRingWasFull) {
  IRlcEntity* const entity = rlc_.open(kDrb, um(75), sink_);
  entity->push_sdu(sdu(5, 9));
  entity->tick(kSlot);
  ASSERT_EQ(sink_.statuses.size(), 1U);
  EXPECT_EQ(sink_.statuses[0].type, RlcStatus::Type::TxFill);
  EXPECT_EQ(sink_.statuses[0].value, 5U);
  sink_.status_faults.fail(2);
  pull(*entity, 100);  // UM: sent means delivered
  EXPECT_EQ(sink_.statuses.size(), 1U);
  entity->tick(kSlot + 1);
  EXPECT_EQ(sink_.statuses.size(), 2U);
  EXPECT_EQ(sink_.statuses[1].type, RlcStatus::Type::TxFill);
  EXPECT_EQ(sink_.statuses[1].value, 0U);
  entity->tick(kSlot + 2);
  ASSERT_EQ(sink_.statuses.size(), 3U);
  EXPECT_EQ(sink_.statuses[2].type, RlcStatus::Type::Delivered);
  EXPECT_EQ(sink_.statuses[2].value, 9U);
  entity->tick(kSlot + 3);
  EXPECT_EQ(sink_.statuses.size(), 3U);
}

TEST_F(FakeRlcTest, UmDiscardsWhatIsTooOldAndNotStarted) {
  IRlcEntity* const entity = rlc_.open(kDrb, um(75), sink_);
  constexpr uint32_t kBeforeWrap = 0xFFFF'FF00;
  entity->push_sdu(sdu(10, 0, kBeforeWrap));
  entity->push_sdu(sdu(10, 1, kBeforeWrap));
  entity->push_sdu(sdu(10, 2, kBeforeWrap + 50'000));
  pull(*entity, 8);
  EXPECT_EQ(entity->discard_expired(kBeforeWrap + 75'000), 0U);
  EXPECT_EQ(entity->discard_expired(kBeforeWrap + 75'001), 1U);  // not the one that was begun
  EXPECT_EQ(entity->discard_expired(kBeforeWrap + 75'001), 0U);
  EXPECT_EQ(rlc_.entity(kUe.index, kDrb.lcid).queued_bytes(), 15U);
  EXPECT_EQ(entity->pending_bytes(kSlot), 15U + 2 * kToyRlcHeader);
  EXPECT_EQ(entity->discard_expired(kBeforeWrap + 200'000), 1U);
  EXPECT_EQ(rlc_.entity(kUe.index, kDrb.lcid).queued_bytes(), 5U);
  // PDCP gives the buffers back with Delivered, but not before SDU 0 is sent.
  EXPECT_TRUE(sink_.statuses.empty());
  pull(*entity, 100);
  ASSERT_FALSE(sink_.statuses.empty());
  EXPECT_EQ(sink_.statuses.back().type, RlcStatus::Type::Delivered);
  EXPECT_EQ(sink_.statuses.back().value, 2U);
  // With nothing before it that waits, a discarded SDU is reported at once.
  entity->push_sdu(sdu(10, 3, kBeforeWrap));
  EXPECT_EQ(entity->discard_expired(kBeforeWrap + 200'000), 1U);
  EXPECT_EQ(sink_.statuses.back().value, 3U);
  EXPECT_EQ(entity->pending_bytes(kSlot), 0U);

  entity->reconfigure(um(kInf16));
  entity->push_sdu(sdu(10, 4, 0));
  EXPECT_EQ(entity->discard_expired(0x7000'0000), 0U);
}

TEST_F(FakeRlcTest, ReestablishmentDropsEverythingAndStartsTheEpoch) {
  IRlcEntity* const entity = rlc_.open(kDrb, am(), sink_);
  entity->push_sdu(sdu(10, 1));
  entity->push_sdu(sdu(10, 2));
  pull(*entity, 100);
  sink_.status_faults.fail();
  rlc_.entity(kUe.index, kDrb.lcid).acknowledge();
  receive(*entity, toy_rlc_pdus(numbers(20), 1, 10).at(0));
  entity->reestablish(3);
  // The last report of the old epoch comes first.
  ASSERT_EQ(sink_.statuses.size(), 1U);
  EXPECT_EQ(sink_.statuses[0].bearer.epoch, 2);
  EXPECT_EQ(sink_.statuses[0].value, 1U);
  EXPECT_EQ(entity->pending_bytes(kSlot), 0U);
  receive(*entity, toy_rlc_pdus(numbers(20), 1, 10).at(1));
  EXPECT_TRUE(sink_.sdus.empty());

  RlcSdu next = sdu(3, 0);
  next.bearer.epoch = 3;
  entity->push_sdu(next);
  EXPECT_EQ(pull(*entity, 100).at(2), 0);  // the SN starts again
  receive(*entity, toy_rlc_pdus(numbers(3), 0, 100).at(0));
  ASSERT_EQ(sink_.sdus.size(), 1U);
  EXPECT_EQ(sink_.sdus[0].bearer.epoch, 3);
}

TEST_F(FakeRlcTest, OpensWhatFitsAndGivesRightsBackOnClose) {
  IRlcEntity* const entity = rlc_.open(kDrb, am(), sink_);
  BearerId other = kDrb;
  other.lcid = 5;
  rlc_.open_faults.fail();
  EXPECT_EQ(rlc_.open(other, am(), sink_), nullptr);
  EXPECT_NE(rlc_.open(other, am(), sink_), nullptr);
  other.lcid = 6;
  EXPECT_EQ(rlc_.open(other, am(), sink_), nullptr) << "more than max_entities";
  entity->push_sdu(sdu(10, 1));
  pull(*entity, 5);
  rlc_.close(entity);
  EXPECT_EQ(rlc_.open_count(), 1U);
  EXPECT_NE(rlc_.open(kDrb, am(), sink_), nullptr);
}

TEST_F(FakeRlcTest, IsUsableOnTheRealTimePath) {
  IRlcEntity* const entity = rlc_.open(kDrb, um(75), sink_);
  const RlcSdu first = sdu(10, 1);
  std::array<uint8_t, 50> pdu{};
  const rt::RtScope real_time;
  entity->push_sdu(first);
  entity->tick(kSlot);
  EXPECT_EQ(entity->pending_bytes(kSlot), 13U);
  EXPECT_EQ(entity->head_arrival_us(), 0U);
  EXPECT_EQ(entity->discard_expired(0), 0U);
  EXPECT_EQ(entity->pull_pdu(pdu, kSlot), 13U);
  entity->reestablish(3);
  rlc_.close(entity);
  EXPECT_NE(rlc_.open(kDrb, am(), sink_), nullptr);
}

TEST_F(FakeRlcDeathTest, MisuseAborts) {
  IRlcEntity* const entity = rlc_.open(kDrb, am(), sink_);
  EXPECT_DEATH(rlc_.open(kDrb, am(), sink_), "open already");
  BearerId next_ue = kDrb;
  next_ue.ue.generation = 8;
  EXPECT_DEATH(rlc_.open(next_ue, am(), sink_), "last UE with this index");
  BearerId bad = kDrb;
  bad.lcid = 0;
  EXPECT_DEATH(rlc_.open(bad, am(), sink_), "bearer");
  RlcConfig config = am();
  config.sn_bits = 6;
  bad.lcid = 5;
  EXPECT_DEATH(rlc_.open(bad, config, sink_), "sn_bits");

  RlcSdu wrong{.bearer = kDrb, .sdu = {}, .pdcp_sn = 0, .arrival_us = 0};
  EXPECT_DEATH(entity->push_sdu(wrong), "without data");
  wrong.bearer.epoch = 1;
  EXPECT_DEATH(entity->push_sdu(wrong), "another epoch");
  wrong.bearer = kDrb;
  wrong.bearer.ue.generation = 6;
  EXPECT_DEATH(entity->push_sdu(wrong), "another bearer");
  EXPECT_DEATH(entity->reconfigure(um(75)), "cannot change");
  EXPECT_DEATH(entity->reestablish(2), "twice");
  EXPECT_DEATH(
      {
        entity->tick(kSlot);
        entity->tick(kSlot);
      },
      "two ticks");
  EXPECT_DEATH(rlc_.close(nullptr), "not open");
  EXPECT_DEATH(
      {
        rlc_.close(entity);
        entity->tick(kSlot);
      },
      "after close");
  EXPECT_DEATH(
      {
        rlc_.close(entity);
        rlc_.close(entity);
      },
      "not open");
}

// A MAC that calls RLC from inside its own sink would break the real entity.
TEST_F(FakeRlcDeathTest, CallsFromInsideACallbackAbort) {
  class Sink final : public IRlcSink {
   public:
    bool on_sdu(const RlcRxSdu& sdu) noexcept override {
      BufferPtr::adopt(sdu.sdu);
      return true;
    }
    bool on_status(const RlcStatus&) noexcept override {
      std::array<uint8_t, 10> pdu{};
      entity->pull_pdu(pdu, kSlot);
      return true;
    }
    void on_max_retx(const BearerId&) noexcept override {}
    IRlcEntity* entity = nullptr;
  } sink;
  sink.entity = rlc_.open(kDrb, am(), sink);
  sink.entity->push_sdu(sdu(5, 1));
  EXPECT_DEATH(sink.entity->tick(kSlot), "inside a callback");
}

}  // namespace
}  // namespace gstack::ran::fakes
