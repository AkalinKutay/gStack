#include "phy/common/resource_grid.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>

#include "common/rt/guard.h"
#include "common/types.h"
#include "tests/common/rt_guard/require.h"

// For all files of phy_api_test.
GSTACK_REQUIRE_RT_GUARD();

namespace gstack::phy {
namespace {

TEST(ResourceGrid, HasTheLayoutOfTheDocument) {  // phy.md 6.1: 142 464 bytes for 40 MHz, 1 RX
  ResourceGrid grid(1, 106);
  EXPECT_EQ(grid.n_subcarriers(), 1272U);
  const cf32* begin = grid.symbol(0, 0).data();
  const std::span<cf32> last = grid.symbol(0, 13);
  EXPECT_EQ(static_cast<size_t>(last.data() + last.size() - begin) * sizeof(cf32), 142'464U);
  EXPECT_EQ(reinterpret_cast<uintptr_t>(begin) % kCacheLine, 0U);
}

TEST(ResourceGrid, IsContiguousInEveryWidth) {
  ResourceGrid grid(2, 106);
  for (const size_t n_rb : {106U, 51U}) {
    grid.resize(2, n_rb);
    const cf32* next = grid.symbol(0, 0).data();
    for (size_t antenna = 0; antenna < 2; ++antenna) {
      for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
        const std::span<cf32> symbol = grid.symbol(antenna, l);
        EXPECT_EQ(symbol.data(), next);
        EXPECT_EQ(symbol.size(), 12 * n_rb);
        next += symbol.size();
      }
    }
  }
}

TEST(ResourceGrid, ClearsTheWidthInUse) {
  ResourceGrid grid(1, 106);
  const ResourceGrid& view = grid;
  {
    const rt::RtScope real_time;
    for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
      std::ranges::fill(grid.symbol(0, l), cf32{1, 2});
    }
    grid.resize(1, 51);
    grid.clear();
  }
  for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
    EXPECT_TRUE(std::ranges::all_of(view.symbol(0, l), [](cf32 re) { return re == cf32{}; }));
  }
  grid.resize(1, 106);
  EXPECT_EQ(view.symbol(0, 13)[1271], (cf32{1, 2}));
}

TEST(ResourceGrid, ClearsEveryAntenna) {
  ResourceGrid grid(2, 51);
  for (size_t antenna = 0; antenna < 2; ++antenna) {
    std::ranges::fill(grid.symbol(antenna, 13), cf32{1, 2});
  }
  grid.clear();
  for (size_t antenna = 0; antenna < 2; ++antenna) {
    const std::span<const cf32> symbol = grid.symbol(antenna, 13);
    EXPECT_TRUE(std::ranges::all_of(symbol, [](cf32 re) { return re == cf32{}; })) << antenna;
  }
}

TEST(ResourceGridDeathTest, StaysInsideItsMemory) {
  ResourceGrid grid(1, 51);
  EXPECT_DEATH(grid.resize(1, 52), "fatal");
  EXPECT_DEATH(grid.resize(2, 51), "fatal");
  EXPECT_DEATH(static_cast<void>(grid.symbol(1, 0)), "fatal");
  EXPECT_DEATH(static_cast<void>(grid.symbol(0, 14)), "fatal");
}

}  // namespace
}  // namespace gstack::phy
