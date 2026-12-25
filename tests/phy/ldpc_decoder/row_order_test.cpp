// The order of the rows, the offsets and the iterations they belong to.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "phy/ldpc/cpu/kernels.h"

namespace gstack::phy {
namespace {

// Every row once; first those that can recover a column that was never sent.
TEST(LdpcRowOrder, BeginsWithTheRowsThatMissOneBit) {
  for (size_t g = 0; g < 2; ++g) {
    const BaseGraph& graph = kBaseGraphs[g];
    const auto& order = detail::kRowOrder.at(g);
    std::vector<uint8_t> sorted(order.begin(), order.begin() + graph.rows);
    std::sort(sorted.begin(), sorted.end());
    std::array<int, 3> last_place{-1, -1, -1};
    for (uint8_t row = 0; row < graph.rows; ++row) {
      EXPECT_EQ(sorted[row], row);
    }
    for (int place = 0; place < graph.rows; ++place) {
      const uint8_t row = order.at(static_cast<size_t>(place));
      const auto unsent = static_cast<size_t>(std::count_if(
          graph.column + graph.row_begin[row], graph.column + graph.row_begin[row + 1],
          [](uint8_t column) { return column < 2; }));
      last_place.at(unsent) = place;
      if (unsent != 1) {
        EXPECT_GT(place, last_place[1]);
      }
      EXPECT_LT(last_place[0], place + (unsent == 2 ? 0 : 1));
    }
    EXPECT_GT(last_place[2], last_place[1]);
  }
}

}  // namespace
}  // namespace gstack::phy
