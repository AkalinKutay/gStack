#include "ran/rrc/cell/frequency.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <vector>

namespace gstack::ran::rrc::test {
namespace {

constexpr std::array<uint16_t, 2> kBandwidthsMhz{20, 40};
constexpr std::array<uint8_t, 3> kIndices{10, 11, 12};

struct Example {
  uint32_t center;
  uint16_t mhz;
  uint32_t point_a;
  uint16_t gscn;
  uint32_t ssb;
  uint16_t offset_to_point_a;
  uint8_t k_ssb;
  std::vector<uint8_t> indices;
};

// The table of examples in phy.md 1.3
TEST(RrcFrequency, Examples) {
  const std::vector<Example> examples = {
      {632628, 20, 632016, 7839, 632640, 32, 0, {11, 12}},
      {632628, 40, 631356, 7839, 632640, 86, 12, {10, 11, 12}},
      {640000, 20, 639388, 7915, 639936, 24, 20, {10}},
      {640000, 20, 639388, 7916, 640032, 32, 20, {11, 12}},
      {640000, 40, 638728, 7908, 639264, 24, 8, {10}},
      {640000, 40, 638728, 7923, 640704, 144, 8, {11, 12}},
  };
  for (const Example& example : examples) {
    for (const uint8_t index : kIndices) {
      const auto plan = plan_frequencies(example.center, example.mhz, example.gscn, index);
      const bool allowed =
          std::find(example.indices.begin(), example.indices.end(), index) != example.indices.end();
      ASSERT_EQ(static_cast<bool>(plan), allowed) << example.center << ' ' << int{index};
      if (!plan) continue;
      EXPECT_EQ(plan.value().point_a_arfcn, example.point_a);
      EXPECT_EQ(plan.value().ssb_arfcn, example.ssb);
      EXPECT_EQ(plan.value().offset_to_point_a, example.offset_to_point_a);
      EXPECT_EQ(plan.value().k_ssb, example.k_ssb);
      EXPECT_EQ(plan.value().carrier_n_rb, example.mhz == 20 ? 51 : 106);
      // c - offset: 12, 14, 16 RBs for 10, 11, 12
      EXPECT_EQ(plan.value().coreset0_start_rb,
                example.offset_to_point_a / 2 - (12 + 2 * (index - 10)));
    }
    const auto best = plan_frequencies(example.center, example.mhz, example.gscn, std::nullopt);
    ASSERT_TRUE(best);
    EXPECT_EQ(best.value().coreset0_index, example.indices.back());
  }
}

// The three rules of phy.md 1.3 in Hz: SSB and CORESET 0 lie inside the carrier, on its RB grid.
bool allowed_in_hz(uint32_t center, uint16_t mhz, uint16_t gscn, uint8_t index) {
  constexpr int64_t kRbHz = 360'000;
  const int64_t n_rb = mhz == 20 ? 51 : 106;
  const int64_t center_hz = 3'000'000'000 + 15'000 * (int64_t{center} - 600'000);
  const int64_t low = center_hz - n_rb * kRbHz / 2;  // edge of the first subcarrier's centre
  const int64_t ssb_low = 3'000'000'000 + 1'440'000 * (int64_t{gscn} - 7499) - 3'600'000;
  if (ssb_low < low || ssb_low + 20 * kRbHz > low + n_rb * kRbHz) return false;
  const int64_t ssb_rb = (ssb_low - low) / kRbHz;
  const int64_t coreset_rb = ssb_rb - (index == 10 ? 12 : index == 11 ? 14 : 16);
  return coreset_rb >= 0 && coreset_rb + 48 <= n_rb;
}

// Every GSCN and index on every 7th carrier of the raster
TEST(RrcFrequency, RulesInHz) {
  for (const uint16_t mhz : kBandwidthsMhz) {
    size_t n_allowed = 0;
    for (uint32_t center = 620668 + (mhz == 40 ? 668 : 0); center <= 652664 - (mhz == 40 ? 668 : 0);
         center += 14) {
      const auto middle = static_cast<uint16_t>(7499 + (center - 600000) / 96);
      for (int step = -8; step <= 9; ++step) {
        const auto gscn = static_cast<uint16_t>(middle + step);
        if (gscn < 7711 || gscn > 8051) continue;
        for (const uint8_t index : kIndices) {
          const auto plan = plan_frequencies(center, mhz, gscn, index);
          ASSERT_EQ(static_cast<bool>(plan), allowed_in_hz(center, mhz, gscn, index))
              << center << ' ' << gscn << ' ' << int{index};
          if (!plan) continue;
          ++n_allowed;
          // TS 38.211 V17.11.0 7.4.3.1: k_SSB and the common RB give the first subcarrier.
          EXPECT_EQ(plan.value().point_a_arfcn + 12U * plan.value().offset_to_point_a +
                        plan.value().k_ssb + 240,
                    plan.value().ssb_arfcn);
          EXPECT_EQ(plan.value().offset_to_point_a % 2, 0);
          EXPECT_LT(plan.value().k_ssb, 24);
        }
      }
    }
    EXPECT_GT(n_allowed, 1000U);
  }
}

// phy.md 1.3: at least 2 raster points for 20 MHz and 15 for 40 MHz; the nearest one is taken.
TEST(RrcFrequency, SearchTakesTheNearest) {
  for (const uint16_t mhz : kBandwidthsMhz) {
    for (uint32_t center = mhz == 20 ? 620668 : 621334; center <= (mhz == 20 ? 652666U : 652000U);
         center += 2) {
      std::vector<uint16_t> allowed;
      for (uint16_t gscn = 7711; gscn <= 8051; ++gscn) {
        for (const uint8_t index : kIndices) {
          if (allowed_in_hz(center, mhz, gscn, index)) {
            allowed.push_back(gscn);
            break;
          }
        }
      }
      ASSERT_GE(allowed.size(), mhz == 20 ? 2U : 15U) << center;
      const auto distance = [&](uint16_t gscn) {
        return std::abs(600'000 + 96 * (int{gscn} - 7499) - static_cast<int>(center));
      };
      uint16_t nearest = allowed.front();
      for (const uint16_t gscn : allowed) {
        if (distance(gscn) < distance(nearest)) nearest = gscn;
      }
      const auto plan = plan_frequencies(center, mhz, std::nullopt, std::nullopt);
      ASSERT_TRUE(plan) << center;
      ASSERT_EQ(plan.value().gscn, nearest) << center;
    }
  }
}

TEST(RrcFrequency, SearchForAGivenCoreset0) {
  for (const uint8_t index : kIndices) {
    const auto plan = plan_frequencies(640000, 20, std::nullopt, index);
    ASSERT_TRUE(plan);
    EXPECT_EQ(plan.value().coreset0_index, index);
    EXPECT_EQ(plan.value().gscn, index == 10 ? 7915 : 7916);
  }
}

TEST(RrcFrequency, NotOnTheRasterOrOutsideTheBand) {
  EXPECT_FALSE(plan_frequencies(632629, 20, 7839, 12));  // odd
  EXPECT_FALSE(plan_frequencies(620000, 20, std::nullopt, std::nullopt));
  EXPECT_FALSE(plan_frequencies(620666, 20, std::nullopt, std::nullopt));  // 3309.99 - 10 MHz
  EXPECT_TRUE(plan_frequencies(620668, 20, std::nullopt, std::nullopt));
  EXPECT_TRUE(plan_frequencies(652666, 20, std::nullopt, std::nullopt));
  EXPECT_FALSE(plan_frequencies(652668, 20, std::nullopt, std::nullopt));  // 3790.02 + 10 MHz
  EXPECT_FALSE(plan_frequencies(700000, 20, std::nullopt, std::nullopt));
  EXPECT_FALSE(plan_frequencies(632628, 30, 7839, 12));
  EXPECT_FALSE(plan_frequencies(632628, 20, 7710, 12));
  EXPECT_FALSE(plan_frequencies(632628, 20, 7839, 9));
  EXPECT_FALSE(plan_frequencies(632628, 20, 7839, 13));
  EXPECT_FALSE(plan_frequencies(632628, 20, 7843, std::nullopt));  // SSB too high in the carrier
}

}  // namespace
}  // namespace gstack::ran::rrc::test
