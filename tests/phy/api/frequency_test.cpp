#include "phy/common/frequency.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <tuple>
#include <vector>

namespace gstack::phy {
namespace {

constexpr uint16_t kNarrow = 51, kWide = 106;  // 20 and 40 MHz

std::vector<uint8_t> valid_indices(const CarrierLayout& carrier, const SsbPlacement& ssb) {
  std::vector<uint8_t> result;
  for (uint8_t index = 0; index < 16; ++index) {
    if (coreset0_first_prb(carrier, ssb, index)) {
      result.push_back(index);
    }
  }
  return result;
}

std::vector<uint32_t> usable_gscn(const CarrierLayout& carrier) {
  std::vector<uint32_t> result;
  for (uint32_t gscn = 7711; gscn <= 8051; ++gscn) {
    const std::optional<SsbPlacement> ssb = place_ssb(carrier, gscn_to_arfcn(gscn));
    if (ssb && !valid_indices(carrier, *ssb).empty()) {
      result.push_back(gscn);
    }
  }
  return result;
}

TEST(Frequency, MatchesTheExamples) {  // the table of phy.md 1.3
  struct Row {
    uint32_t center;
    uint16_t n_rb;
    uint32_t point_a, gscn, ssb, offset;
    uint16_t first_rb, offset_to_point_a;
    uint8_t k_ssb;
    std::vector<uint8_t> indices;
  };
  const std::vector<Row> rows{
      {632628, kNarrow, 632016, 7839, 632640, 384, 16, 32, 0, {11, 12}},
      {632628, kWide, 631356, 7839, 632640, 1044, 43, 86, 12, {10, 11, 12}},
      {640000, kNarrow, 639388, 7915, 639936, 308, 12, 24, 20, {10}},
      {640000, kNarrow, 639388, 7916, 640032, 404, 16, 32, 20, {11, 12}},
      {640000, kWide, 638728, 7908, 639264, 296, 12, 24, 8, {10}},
      {640000, kWide, 638728, 7923, 640704, 1736, 72, 144, 8, {11, 12}},
  };
  for (const Row& row : rows) {
    SCOPED_TRACE(testing::Message() << row.center << ", " << row.n_rb << " RB, " << row.gscn);
    const CarrierLayout carrier{row.center, 0, row.n_rb};
    EXPECT_EQ(point_a_arfcn(carrier), row.point_a);
    EXPECT_EQ(gscn_to_arfcn(row.gscn), row.ssb);
    EXPECT_EQ(arfcn_to_gscn(row.ssb), row.gscn);
    const std::optional<SsbPlacement> ssb = place_ssb(carrier, row.ssb);
    ASSERT_TRUE(ssb);
    EXPECT_EQ(ssb->offset, row.offset);
    EXPECT_EQ(ssb->first_rb, row.first_rb);
    EXPECT_EQ(ssb->offset_to_point_a, row.offset_to_point_a);
    EXPECT_EQ(ssb->k_ssb, row.k_ssb);
    EXPECT_EQ(valid_indices(carrier, *ssb), row.indices);
  }
}

TEST(Frequency, FindsTheUsableSyncPositions) {  // the text below the table of phy.md 1.3
  EXPECT_EQ(usable_gscn({640000, 0, kNarrow}), (std::vector<uint32_t>{7915, 7916}));
  std::vector<uint32_t> wide(7923 - 7908 + 1);
  std::generate(wide.begin(), wide.end(), [gscn = 7908U]() mutable { return gscn++; });
  EXPECT_EQ(usable_gscn({640000, 0, kWide}), wide);

  // Every even center of n78 that keeps the carrier inside 3300 to 3800 MHz.
  for (const auto& [n_rb, half_mhz, fewest] :
       {std::tuple{kNarrow, 10, size_t{2}}, std::tuple{kWide, 20, size_t{15}}}) {
    const uint32_t margin = static_cast<uint32_t>(half_mhz) * 1000 / 15;
    size_t least = SIZE_MAX;
    for (uint32_t center = 620000 + margin + margin % 2; center <= 653332 - margin; center += 2) {
      least = std::min(least, usable_gscn({center, 0, n_rb}).size());
    }
    EXPECT_EQ(least, fewest) << n_rb;
  }
}

// The table of phy.md 1.3 with the range of c for each index.
TEST(Frequency, KeepsCoreset0InsideTheCarrier) {
  struct Range {
    uint16_t n_rb;
    uint8_t index;
    uint16_t first, last;
  };
  for (const Range& range :
       {Range{kNarrow, 10, 12, 15}, Range{kNarrow, 11, 14, 17}, Range{kNarrow, 12, 16, 19},
        Range{kWide, 10, 12, 70}, Range{kWide, 11, 14, 72}, Range{kWide, 12, 16, 74}}) {
    for (const uint16_t start : {uint16_t{0}, uint16_t{5}}) {
      const CarrierLayout carrier{640000, start, range.n_rb};
      for (uint16_t rb = 0; rb < range.n_rb; ++rb) {
        SsbPlacement ssb{};
        ssb.first_rb = static_cast<uint16_t>(start + rb);
        const std::optional<uint16_t> prb = coreset0_first_prb(carrier, ssb, range.index);
        ASSERT_EQ(prb.has_value(), rb >= range.first && rb <= range.last)
            << range.n_rb << " " << int{range.index} << " " << rb;
        if (prb) {
          EXPECT_EQ(*prb, rb - range.first);
        }
      }
    }
  }
}

TEST(Frequency, HandlesTheOffsetToCarrier) {
  // By hand: 5 RBs are 60 subcarriers, 120 steps, so Point A lies that much lower and everything
  // counted from it grows by 5 RBs.
  const CarrierLayout carrier{632628, 5, kNarrow};
  EXPECT_EQ(point_a_arfcn(carrier), 632016U - 120);
  const std::optional<SsbPlacement> ssb = place_ssb(carrier, 632640);
  ASSERT_TRUE(ssb);
  EXPECT_EQ(ssb->offset, 384U + 120);
  EXPECT_EQ(ssb->first_rb, 21);
  EXPECT_EQ(ssb->offset_to_point_a, 42);
  EXPECT_EQ(coreset0_first_prb(carrier, *ssb, 12), 0);
}

TEST(Frequency, RejectsWhatLeavesTheCarrier) {
  // 20 RBs of the SSB fill 480 steps: with 51 RBs, 1224 steps, the last start is at 744.
  const CarrierLayout carrier{640000, 0, kNarrow};
  const uint32_t lowest = point_a_arfcn(carrier) + 240;
  EXPECT_TRUE(place_ssb(carrier, lowest));
  EXPECT_FALSE(place_ssb(carrier, lowest - 2));
  EXPECT_TRUE(place_ssb(carrier, lowest + 744));
  EXPECT_FALSE(place_ssb(carrier, lowest + 746));
  // Off the 30 kHz grid: an odd distance, which is also what an odd carrier center gives.
  EXPECT_FALSE(place_ssb(carrier, lowest + 301));
  EXPECT_FALSE(place_ssb({640001, 0, kNarrow}, 639936));
  EXPECT_FALSE(place_ssb(carrier, 0));
}

TEST(Frequency, ConvertsRasters) {
  // TS 38.104 V17.23.0 Tables 5.4.2.1-1 and 5.4.3.1-1; the band edges of n78.
  static_assert(arfcn_to_hz(600000) == 3'000'000'000);
  static_assert(arfcn_to_hz(620000) == 3'300'000'000);
  static_assert(arfcn_to_hz(653332) == 3'799'980'000);
  static_assert(arfcn_to_hz(632628) == 3'489'420'000);  // ran-protocols.md 6.1
  static_assert(arfcn_to_hz(gscn_to_arfcn(7711)) == 3'000'000'000 + 212 * int64_t{1'440'000});
  EXPECT_FALSE(arfcn_to_gscn(gscn_to_arfcn(7710)));
  EXPECT_EQ(arfcn_to_gscn(gscn_to_arfcn(7711)), 7711U);
  EXPECT_FALSE(arfcn_to_gscn(gscn_to_arfcn(7711) + 1));
  EXPECT_EQ(arfcn_to_gscn(gscn_to_arfcn(8051)), 8051U);
  EXPECT_FALSE(arfcn_to_gscn(gscn_to_arfcn(8052)));
}

}  // namespace
}  // namespace gstack::phy
