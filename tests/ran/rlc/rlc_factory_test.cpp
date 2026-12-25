#include "ran/rlc/rlc_factory.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <set>
#include <utility>
#include <vector>

#include "tests/ran/rlc/am_test_bench.h"

namespace gstack::ran {
namespace {

RlcConfig um_config() {
  RlcConfig config = drb_config();
  config.mode = RlcConfig::Mode::Um;
  config.sn_bits = 6;
  return config;
}

class RlcFactoryTest : public testing::Test {
 protected:
  IRlcEntity* open(RlcFactory& factory, const BearerId& bearer = kBearer,
                   const RlcConfig& config = drb_config()) {
    const rt::RtScope scope;
    return factory.open(bearer, config, sink);
  }
  static void tick(IRlcEntity& entity, SlotPoint slot) {
    const rt::RtScope scope;
    entity.tick(slot);
  }
  void push(IRlcEntity& entity, int n, BearerId bearer = kBearer) {
    for (int i = 0; i < n; ++i) {
      BufferPtr block = data->try_acquire();
      ASSERT_TRUE(block);
      block.set_window(0, 20);
      const rt::RtScope scope;
      entity.push_sdu({.bearer = bearer,
                       .sdu = block.release(),
                       .pdcp_sn = static_cast<uint32_t>(i),
                       .arrival_us = 0});
    }
  }

  fakes::FakeRan ran;
  fakes::FakeRlcSink sink{ran};
  TestPool small{"small", 2304, RlcSizes{}.assembly_blocks},
      large{"large", 9344, RlcSizes{}.assembly_large_blocks}, data{"data", 128, 1000};
};

TEST_F(RlcFactoryTest, OpensAsManyAsThereAre) {
  RlcFactory factory({.entities = 3, .am_window = 64, .dl_sdus = 10}, *small, *large);
  std::set<IRlcEntity*> entities;
  for (int i = 0; i < 3; ++i) {
    entities.insert(open(factory));
  }
  EXPECT_EQ(entities.size(), 3U);
  EXPECT_FALSE(entities.contains(nullptr));
  EXPECT_EQ(open(factory), nullptr);
  {
    const rt::RtScope scope;
    factory.close(*entities.begin());
  }
  EXPECT_EQ(open(factory), *entities.begin());
}

TEST_F(RlcFactoryTest, AClosedEntityLeavesNothingToTheNextBearer) {
  RlcFactory factory({.entities = 1, .am_window = 64, .dl_sdus = 1000}, *small, *large);
  IRlcEntity* entity = open(factory);
  push(*entity, 3);
  Bytes out(100);
  EXPECT_EQ(entity->pull_pdu(out, SlotPoint{}), 23U);
  {
    const BufferPtr first = ran.buffer(amd(18, {.sn = 1, .poll = true, .last = false}, Bytes(5)));
    entity->on_pdu(BufferView(first, 0, 8), SlotPoint{});
  }
  EXPECT_EQ(small.used_blocks(), 1U);
  {
    const rt::RtScope scope;
    factory.close(entity);
  }
  EXPECT_EQ(small.used_blocks(), 0U);

  const BearerId next{{UeIndex{5}, 1}, 1, 40};
  entity = open(factory, next, srb_config());
  EXPECT_EQ(entity->pending_bytes(SlotPoint{}), 0U);
  EXPECT_EQ(entity->pull_pdu(out, SlotPoint{}), 0U);
  tick(*entity, slot_point(200));
  EXPECT_EQ(data.free_blocks(), 1000U);
  EXPECT_TRUE(sink.statuses.empty());
  push(*entity, 1, next);
  EXPECT_EQ(entity->pull_pdu(out, slot_point(200)), 22U);
  EXPECT_EQ(Bytes(out.begin(), out.begin() + 2), Bytes({0xC0, 0x00}));
}

// The rights of many SDUs are dropped over several slots, whichever entity has the ticks.
TEST_F(RlcFactoryTest, RightsAreDroppedInPortions) {
  RlcFactory factory({.entities = 2, .am_window = 1024, .dl_sdus = 1000}, *small, *large);
  IRlcEntity* const first = open(factory);
  IRlcEntity* const second = open(factory);
  push(*first, 600);
  {
    const rt::RtScope scope;
    first->reestablish(2);
  }
  push(*second, 100);
  {
    const rt::RtScope scope;
    factory.close(second);
  }
  EXPECT_EQ(data.free_blocks(), 300U);
  constexpr size_t kPortion = rlc::TxSduPool::kDropsPerSlot;
  IRlcEntity* const third = open(factory);
  for (uint32_t slot = 0; slot < 3; ++slot) {
    tick(*first, slot_point(slot));
    tick(*third, slot_point(slot));
    EXPECT_EQ(data.free_blocks(), std::min<size_t>(1000, 300 + (slot + 1) * kPortion));
  }
}

// ran-protocols.md 9.4 and 9.5: PDCP has a right of its own to every block and gives the SDUs that
// were not acknowledged again, long before RLC has dropped all its rights of before.
TEST_F(RlcFactoryTest, SdusComeAgainBeforeTheirRightsAreDropped) {
  constexpr uint32_t kBlocks = 1000;
  RlcFactory factory({.entities = 1, .am_window = 1024, .dl_sdus = kBlocks}, *small, *large);
  IRlcEntity* const entity = open(factory);
  std::vector<BufferPtr> pdcp;
  for (uint32_t i = 0; i < kBlocks; ++i) {
    pdcp.push_back(data->try_acquire());
    ASSERT_TRUE(pdcp.back());
    pdcp.back().set_window(0, 20);
  }
  BearerId bearer = kBearer;
  const auto push_all = [&] {
    for (uint32_t i = 0; i < kBlocks; ++i) {
      const RlcSdu sdu{.bearer = bearer, .sdu = pdcp[i].share(), .pdcp_sn = i, .arrival_us = 0};
      const rt::RtScope scope;
      entity->push_sdu(sdu);
    }
  };
  push_all();
  for (uint32_t slot = 0; slot < 3; ++slot) {
    ++bearer.epoch;
    {
      const rt::RtScope scope;
      entity->reestablish(bearer.epoch);
    }
    tick(*entity, slot_point(slot));
    push_all();
  }
  pdcp.clear();
  EXPECT_EQ(data.free_blocks(), 0U);
  Bytes out(100);
  EXPECT_EQ(entity->pull_pdu(out, slot_point(3)), 23U);
  {
    const rt::RtScope scope;
    factory.close(entity);
  }
  IRlcEntity* const next = open(factory);
  for (uint32_t slot = 3; slot < 7; ++slot) {
    tick(*next, slot_point(slot));
  }
  EXPECT_EQ(data.free_blocks(), kBlocks) << "every right was dropped once";
}

TEST_F(RlcFactoryTest, EntitiesOfTheTwoModesAreCountedApart) {
  RlcFactory factory({.entities = 1, .um_entities = 2, .am_window = 64, .dl_sdus = 10}, *small,
                     *large);
  IRlcEntity* const am = open(factory);
  IRlcEntity* const um = open(factory, kBearer, um_config());
  const std::set<IRlcEntity*> entities = {am, um, open(factory, kBearer, um_config())};
  EXPECT_EQ(entities.size(), 3U);
  EXPECT_FALSE(entities.contains(nullptr));
  EXPECT_EQ(open(factory), nullptr);
  EXPECT_EQ(open(factory, kBearer, um_config()), nullptr);
  factory.close(um);
  EXPECT_EQ(open(factory), nullptr);
  EXPECT_EQ(open(factory, kBearer, um_config()), um);
  factory.close(am);
  EXPECT_EQ(open(factory), am);
}

// ran-protocols.md 3.5, 9.1
TEST_F(RlcFactoryTest, DefaultSizesAreThoseOfTheDesign) {
  constexpr RlcSizes kSizes{};
  EXPECT_EQ(kSizes.assembly_share, 4096U);
  EXPECT_EQ(kSizes.assembly_blocks, 6672U);
  EXPECT_EQ(kSizes.assembly_large_share, 128U);
  EXPECT_EQ(kSizes.assembly_large_blocks, 472U);
  RlcFactory factory({}, *small, *large);
  std::vector<IRlcEntity*> entities;
  for (IRlcEntity* entity = open(factory); entity != nullptr; entity = open(factory)) {
    entities.push_back(entity);
  }
  EXPECT_EQ(entities.size(), kMaxUe * kMaxLc);
  EXPECT_EQ(kSizes.um_entities, kMaxUe * kMaxDrb);
  EXPECT_EQ(kSizes.dl_sdus, 18048U);
  for (IRlcEntity* entity : entities) {
    factory.close(entity);
  }
}

using RlcFactoryDeathTest = RlcFactoryTest;

TEST_F(RlcFactoryDeathTest, ClosesOnlyWhatIsOpen) {
  RlcFactory factory({.entities = 2, .am_window = 64, .dl_sdus = 10}, *small, *large);
  RlcFactory other({.entities = 1, .am_window = 64, .dl_sdus = 10}, *small, *large);
  IRlcEntity* const entity = open(factory);
  IRlcEntity* const foreign = open(other);
  factory.close(entity);
  EXPECT_DEATH(factory.close(entity), "not open");
  EXPECT_DEATH(factory.close(foreign), "has not returned");
  EXPECT_DEATH(factory.close(nullptr), "has not returned");
}

TEST_F(RlcFactoryDeathTest, KnowsHowManyBlocksThePoolsHave) {
  const auto make = [&](uint32_t blocks, uint32_t large_blocks) {
    RlcFactory({.entities = 1,
                .am_window = 64,
                .dl_sdus = 10,
                .assembly_blocks = blocks,
                .assembly_large_blocks = large_blocks},
               *small, *large);
  };
  constexpr uint32_t kSmall = RlcSizes{}.assembly_blocks;
  constexpr uint32_t kLarge = RlcSizes{}.assembly_large_blocks;
  make(kSmall, kLarge);
  EXPECT_DEATH(make(kSmall + 1, kLarge), "more blocks than the pools have");
  EXPECT_DEATH(make(kSmall, kLarge + 1), "more blocks than the pools have");
  EXPECT_DEATH(make(0, kLarge), "more blocks than the pools have");
  EXPECT_DEATH(make(kSmall, 0), "more blocks than the pools have");
}

}  // namespace
}  // namespace gstack::ran
