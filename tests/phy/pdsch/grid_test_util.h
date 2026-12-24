#pragma once

#include <algorithm>
#include <cstddef>

#include "common/types.h"
#include "phy/common/resource_grid.h"

namespace gstack::phy::test {

// What no channel writes: shows which REs were touched.
inline constexpr cf32 kUntouched{77, -77};

inline ResourceGrid untouched_grid(size_t n_rb) {
  ResourceGrid grid(1, n_rb);
  for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
    std::ranges::fill(grid.symbol(0, l), kUntouched);
  }
  return grid;
}

inline size_t count_written(const ResourceGrid& grid) {
  size_t count = 0;
  for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
    count += static_cast<size_t>(
        std::ranges::count_if(grid.symbol(0, l), [](cf32 x) { return x != kUntouched; }));
  }
  return count;
}

}  // namespace gstack::phy::test
