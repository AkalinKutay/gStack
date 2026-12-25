#include "ran/pdcp/reorder_window.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <random>
#include <set>
#include <vector>

#include "tests/ran/pdcp/support.h"

namespace gstack::ran::test {
namespace {

using pdcp::HeldBlocks;
using pdcp::ReorderPages;
using pdcp::ReorderWindow;

// Against a std::set, across the end of the ring and up to the last COUNT.
TEST(PdcpReorderWindow, FindsWhatASetFinds) {
  std::mt19937_64 random(1);
  Pool pool(16, 1);
  const BufferPtr block = (*pool).try_acquire();
  for (const uint32_t range : {1U << 12, 1U << 18}) {
    for (const uint32_t start : {0U, 1000U, range - 300, 3 * range - 1, UINT32_MAX - range}) {
      ReorderPages pages(1, 1024);
      ReorderWindow window(pages);
      window.open(range);
      std::set<uint32_t> set;
      const uint32_t span = std::min(range, 5000U);
      const uint32_t end = start + span - 1;
      for (int step = 0; step < 20'000; ++step) {
        const auto count = static_cast<uint32_t>(start + random() % (span - 1));
        ASSERT_EQ(window.contains(count), set.count(count) != 0);
        if (step % 10'000 < 6000) {  // fills up, then empties
          if (set.insert(count).second) {
            BufferPtr sdu = BufferPtr::adopt(block.share());
            ASSERT_TRUE(window.insert(count, sdu));
          }
        } else {
          ASSERT_EQ(static_cast<bool>(window.take(count)), set.erase(count) != 0);
        }
        ASSERT_EQ(window.empty(), set.empty());
        const auto next = set.lower_bound(count);
        ASSERT_EQ(window.find(count, end), next != set.end() ? *next : end);
        uint32_t gap = count;
        while (gap < end && set.count(gap) != 0) {
          ++gap;
        }
        ASSERT_EQ(window.find_gap(count, end), gap);
        if (count - start + 64 <= range) {
          uint64_t presence = 0;
          for (uint32_t i = 0; i < 64; ++i) {
            presence |= uint64_t{set.count(count + i)} << i;
          }
          ASSERT_EQ(window.presence(count), presence);
        }
      }
      for (const uint32_t count : set) {
        window.take(count);
      }
      EXPECT_TRUE(window.empty());
    }
  }
}

TEST(PdcpHeldBlocks, HasALimitAndAReserve) {
  Pool pool(16, HeldBlocks::kUrgentMax + 1);
  const std::vector<BufferPtr> blocks = pool.drain();
  HeldBlocks held;
  for (size_t i = 0; i < HeldBlocks::kMax; ++i) {
    EXPECT_TRUE(held.hold(blocks[i].block(), false));
  }
  EXPECT_FALSE(held.hold(blocks[HeldBlocks::kMax].block(), false));
  EXPECT_TRUE(held.hold(blocks[3].block(), false));  // has a place already
  for (size_t i = HeldBlocks::kMax; i < HeldBlocks::kUrgentMax; ++i) {
    EXPECT_TRUE(held.hold(blocks[i].block(), true));
  }
  EXPECT_FALSE(held.hold(blocks.back().block(), true));
  EXPECT_EQ(held.size(), HeldBlocks::kUrgentMax);
  held.drop(blocks[3].block());
  EXPECT_EQ(held.size(), HeldBlocks::kUrgentMax);
  held.drop(blocks[3].block());
  EXPECT_EQ(held.size(), HeldBlocks::kUrgentMax - 1);
  EXPECT_DEATH(held.drop(blocks[3].block()), "not held");
}

}  // namespace
}  // namespace gstack::ran::test
