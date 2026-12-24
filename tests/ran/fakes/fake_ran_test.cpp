#include "tests/ran/fakes/fake_ran.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace gstack::ran::fakes {
namespace {

constexpr std::array<uint8_t, 3> kBytes{1, 2, 3};
constexpr UeKey kUe{UeIndex{0}, 1};

TEST(FakeRanTest, RecordsCallsUntilToldNotTo) {
  FakeRan ran;
  ran.record("a");
  ran.stop_recording();
  ran.record("b");
  EXPECT_EQ(ran.calls, std::vector<std::string>{"a"});
}

TEST(FakeRanTest, GivesBuffersWithRoomAroundTheBytes) {
  FakeRan ran(1);
  BufferPtr buffer = ran.buffer(kBytes, 16);
  EXPECT_EQ(copy_of(buffer.bytes()), (std::vector<uint8_t>{1, 2, 3}));
  buffer.set_window(0, FakeRan::kBlockBytes);
  EXPECT_EQ(buffer.bytes()[16], 1);
  buffer.reset();
  EXPECT_TRUE(ran.buffer(kBytes));  // the only block again
}

TEST(FakeRanDeathTest, LostRightsAndOtherThreadsAbort) {
  EXPECT_DEATH(
      {
        FakeRan ran(1);
        const BufferRef lost = ran.buffer(kBytes).release();
        (void)lost;
      },
      "fatal");
  EXPECT_DEATH(
      {
        FakeRan ran(1);
        const BufferPtr held = ran.buffer(kBytes);
        (void)ran.buffer(kBytes);
      },
      "rights are not given back");
  EXPECT_DEATH(
      {
        FakeRan ran;
        std::thread([&] { ran.record("a"); }).join();
      },
      "belong to one thread");
}

TEST(FaultsTest, FailTheChosenCalls) {
  Faults faults;
  EXPECT_FALSE(faults.next());
  faults.fail(2, 1);
  faults.fail();
  EXPECT_FALSE(faults.next());
  EXPECT_TRUE(faults.next());
  EXPECT_TRUE(faults.next());
  EXPECT_TRUE(faults.next());
  EXPECT_FALSE(faults.next());
}

TEST(RingsTest, GiveBackWhatNobodyTook) {
  FakeRan ran;
  {
    const auto rings = std::make_unique<Rings>();
    const auto ref = [&] { return ran.buffer(kBytes).release(); };
    ASSERT_TRUE(
        rings->dl_sdu.try_push({.bearer = {}, .sdu = ref(), .pdcp_sn = 0, .arrival_us = 0}));
    ASSERT_TRUE(
        rings->dl_srb.try_push({.bearer = {}, .sdu = ref(), .pdcp_sn = 0, .arrival_us = 0}));
    ASSERT_TRUE(rings->ul_sdu.try_push({.bearer = {}, .sdu = ref(), .barrier = false}));
    ASSERT_TRUE(rings->ul_srb.try_push({.bearer = {}, .sdu = {}, .barrier = true}));
    L2Command command{};
    command.type = L2Command::Type::Page;
    command.page = {.sfn = 0, .pcch = ref()};
    ASSERT_TRUE(rings->l2_cmd.try_push(command));
    command.type = L2Command::Type::SetSystemInfo;
    command.system_info = {};
    command.system_info.sdu = ref();
    ASSERT_TRUE(rings->l2_cmd.try_push(command));
    command.type = L2Command::Type::CcchResponse;
    command.ccch = {.tc_rnti = 0, .release_rnti = true, .sdu = ref()};
    ASSERT_TRUE(rings->l2_cmd.try_push(command));
    command.type = L2Command::Type::RemoveUe;
    ASSERT_TRUE(rings->l2_cmd.try_push(command));
    L2Event event{};
    event.type = L2Event::Type::UlCcch;
    event.ul_ccch = {.tc_rnti = 0, .sdu = ref()};
    ASSERT_TRUE(rings->l2_evt.try_push(event));
  }
  // The pool of `ran` aborts if one of them is missing.
}

TEST(CommandOrderTest, TheFirstOneIsWrittenFirst) {
  CommandOrder order;
  order.add(kUe, 1, 10, true);
  order.add(kUe, 1, 11, true);  // two DRBs
  order.add(kUe, 1, 12, false);
  order.add(kUe, 2, 14, false);
  order.add(kUe, 2, 13, true);  // read later, written before
  order.add({UeIndex{0}, 2}, 2, 15, true);
  EXPECT_DEATH(order.add(kUe, 1, 13, true), "wrong order");
  EXPECT_DEATH(order.add(kUe, 2, 12, false), "wrong order");
}

TEST(BearerModesTest, RlcAndPdcpHaveTheSameMode) {
  BearerModes modes;
  modes.add(kUe, 1, 1, true);
  modes.add(kUe, 1, 1, true);
  modes.add(kUe, 2, 1, false);  // another DRB
  modes.add(kUe, 1, 2, false);  // the same identity later
  EXPECT_DEATH(modes.add(kUe, 1, 1, false), "do not agree on the RLC mode");
  EXPECT_DEATH(modes.add(kUe, 1, 2, true), "do not agree on the RLC mode");
}

TEST(EpochTest, IsComparedAcrossTheWrap) {
  EXPECT_TRUE(newer_epoch(2, 1));
  EXPECT_FALSE(newer_epoch(1, 1));
  EXPECT_FALSE(newer_epoch(1, 2));
  EXPECT_TRUE(newer_epoch(0, 0xFFFF));
  EXPECT_FALSE(newer_epoch(0xFFFF, 0));
}

}  // namespace
}  // namespace gstack::ran::fakes
