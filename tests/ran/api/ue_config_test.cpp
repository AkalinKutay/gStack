#include "ran/api/ue_config.h"

#include <gtest/gtest.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <set>
#include <thread>

#include "common/buffer/spsc_ring.h"
#include "common/rt/guard.h"
#include "tests/common/rt_guard/require.h"

namespace gstack::ran {
namespace {

GSTACK_REQUIRE_RT_GUARD();

TEST(UeConfigPool, GivesEveryEntryOnceAndCleared) {
  const auto pool = std::make_unique<UeConfigPool>();
  std::set<uint16_t> taken;
  for (size_t i = 0; i < kUeConfigs; ++i) {
    const uint16_t index = pool->acquire();
    ASSERT_LT(index, kUeConfigs);
    EXPECT_TRUE(taken.insert(index).second);
    EXPECT_TRUE(pool->view(index).channels.empty());
    UeL2Config& config = pool->edit(index);
    config.channels.push_back({});
    config.sr.enabled = true;
    config.pucch.pucch_index = static_cast<uint8_t>(i);
  }
  EXPECT_EQ(pool->acquire(), kNoUeConfig);
  EXPECT_EQ(pool->view(17).channels.size(), 1U);

  // Nothing of the last UE is left in a returned entry.
  pool->release(17);
  ASSERT_EQ(pool->acquire(), 17);
  EXPECT_TRUE(pool->view(17).channels.empty());
  EXPECT_FALSE(pool->view(17).sr.enabled);
  EXPECT_EQ(pool->acquire(), kNoUeConfig);
}

TEST(UeConfigPoolDeathTest, WrongUseAborts) {
  const auto pool = std::make_unique<UeConfigPool>();
  EXPECT_DEATH(pool->release(0), "released twice");
  EXPECT_DEATH(pool->edit(0), "not acquired");
  const uint16_t index = pool->acquire();
  pool->release(index);
  EXPECT_DEATH(pool->release(index), "released twice");
  EXPECT_DEATH(pool->edit(index), "not acquired");
  EXPECT_DEATH(pool->release(kNoUeConfig), "index < kUeConfigs");
  EXPECT_DEATH((void)pool->view(kUeConfigs), "index < kUeConfigs");
}

// ran-slot reads an entry while ran-cp writes its neighbour.
TEST(UeConfigPool, SharesNoCacheLineBetweenEntries) {
  const auto pool = std::make_unique<UeConfigPool>();
  for (uint16_t index = 0; index < kUeConfigs; ++index) {
    EXPECT_EQ(reinterpret_cast<uintptr_t>(&pool->view(index)) % kCacheLine, 0U) << index;
  }
}

// ran-cp and ran-slot with the two rings in between: a configuration is never written while
// ran-slot may read it. TSan sees a race if the hand-over does not order the accesses.
TEST(UeConfigPool, HandsEntriesOverBetweenThreads) {
  constexpr uint32_t kConfigs = 20'000;
  const auto pool = std::make_unique<UeConfigPool>();
  const auto commands = std::make_unique<SpscRing<uint16_t, 256>>();
  const auto released = std::make_unique<SpscRing<uint16_t, 1024>>();
  std::atomic<uint32_t> torn{0};

  std::thread slot([&] {
    const rt::RtScope real_time;
    uint16_t active = kNoUeConfig;
    for (uint32_t i = 0; i < kConfigs;) {
      uint16_t next = 0;
      if (!commands->try_pop(next)) {
        std::this_thread::yield();
        continue;
      }
      const UeL2Config& config = pool->view(next);
      if (config.sched.ambr_dl != i || config.srs.sequence_id != static_cast<uint16_t>(i) ||
          config.channels.size() != 1 + i % kMaxLc) {
        torn.fetch_add(1);
      }
      if (active != kNoUeConfig) {
        while (!released->try_push(active)) {
          std::this_thread::yield();
        }
      }
      active = next;
      ++i;
    }
  });
  for (uint32_t i = 0; i < kConfigs;) {
    uint16_t back = 0;
    while (released->try_pop(back)) {
      pool->release(back);
    }
    const uint16_t index = pool->acquire();
    if (index == kNoUeConfig) {
      std::this_thread::yield();
      continue;
    }
    UeL2Config& config = pool->edit(index);
    config.sched.ambr_dl = i;
    config.srs.sequence_id = static_cast<uint16_t>(i);
    config.channels.resize(1 + i % kMaxLc);
    while (!commands->try_push(index)) {
      std::this_thread::yield();
    }
    ++i;
  }
  slot.join();
  EXPECT_EQ(torn.load(), 0U);
}

}  // namespace
}  // namespace gstack::ran
