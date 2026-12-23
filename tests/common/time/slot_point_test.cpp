#include "common/time/slot_point.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <limits>

namespace gstack {
namespace {

constexpr int64_t kPeriod = 20'971'520;  // 20 * 1024 * 1024

// Constant expressions reject overflow and other undefined behaviour at compile time.
static_assert(slot_point(0) == SlotPoint{0, 0, 0});
static_assert(slot_point(19) == SlotPoint{0, 0, 19});
static_assert(slot_point(20) == SlotPoint{0, 1, 0});
static_assert(slot_point(20'479) == SlotPoint{0, 1023, 19});
static_assert(slot_point(20'480) == SlotPoint{1, 0, 0});
static_assert(slot_point(kPeriod - 1) == SlotPoint{1023, 1023, 19});
static_assert(slot_point(kPeriod) == SlotPoint{0, 0, 0});
static_assert(slot_point(-1) == SlotPoint{1023, 1023, 19});
static_assert(slot_point(-20) == SlotPoint{1023, 1023, 0});
static_assert(slot_point(-20'480) == SlotPoint{1023, 0, 0});
static_assert(slot_point(-kPeriod) == SlotPoint{0, 0, 0});
// 2^63 mod 20 971 520 = 8 388 608; 8 388 607 = 409 * 20 480 + 614 * 20 + 7.
static_assert(slot_point(std::numeric_limits<int64_t>::max()) == SlotPoint{409, 614, 7});
static_assert(slot_point(std::numeric_limits<int64_t>::min()) == slot_point(kPeriod - 8'388'608));

static_assert(slot_index({0, 0, 0}) == 0);
static_assert(slot_index({1, 0, 0}) == 20'480);
static_assert(slot_index({1023, 1023, 19}) == kPeriod - 1);

static_assert(SlotPoint{0, 1023, 19} + 1 == SlotPoint{1, 0, 0});
static_assert(SlotPoint{1023, 1023, 19} + 1 == SlotPoint{0, 0, 0});
static_assert(SlotPoint{0, 0, 0} + -1 == SlotPoint{1023, 1023, 19});
static_assert(SlotPoint{0, 0, 0} + std::numeric_limits<int32_t>::min() ==
              slot_point(std::numeric_limits<int32_t>::min()));
static_assert(SlotPoint{1023, 1023, 19} + std::numeric_limits<int32_t>::max() ==
              slot_point(kPeriod - 1 + std::numeric_limits<int32_t>::max()));

static_assert(slot_distance({0, 0, 3}, {0, 0, 0}) == 3);
static_assert(slot_distance({0, 0, 0}, {0, 0, 3}) == -3);
static_assert(slot_distance({0, 0, 1}, {1023, 1023, 19}) == 2);
static_assert(slot_distance({1023, 1023, 19}, {0, 0, 1}) == -2);
static_assert(slot_distance({1, 0, 0}, {0, 1023, 19}) == 1);
static_assert(slot_distance({511, 1023, 19}, {0, 0, 0}) == kPeriod / 2 - 1);
static_assert(slot_distance({512, 0, 0}, {0, 0, 0}) == -kPeriod / 2);
static_assert(slot_distance({0, 0, 0}, {512, 0, 0}) == -kPeriod / 2);
static_assert(slot_distance({512, 0, 1}, {0, 0, 0}) == -(kPeriod / 2 - 1));

// Slot lengths of platform.md 2.5: 11 520 samples at 23.04 MS/s, 23 040 at 46.08 MS/s.
static_assert(slot_start_sample(0, 23'040) == 0);
static_assert(slot_start_sample(-1, 11'520) == -11'520);
static_assert(slot_start_sample(kPeriod, 23'040) == 483'183'820'800);
static_assert(slot_count_at(0, 11'520) == 0);
static_assert(slot_count_at(11'519, 11'520) == 0);
static_assert(slot_count_at(11'520, 11'520) == 1);
static_assert(slot_count_at(-1, 11'520) == -1);
static_assert(slot_count_at(-11'520, 11'520) == -1);
static_assert(slot_count_at(-11'521, 11'520) == -2);
static_assert(slot_count_at(23'039, 23'040) == 0);
static_assert(slot_count_at(std::numeric_limits<int64_t>::min(), 1) ==
              std::numeric_limits<int64_t>::min());

TEST(SlotPoint, CountsLikeNestedCountersOverTheWholePeriod) {
  SlotPoint expected{1023, 1023, 18};
  int64_t errors = 0;
  for (int64_t count = -2; count < kPeriod + 2; ++count) {
    const SlotPoint p = slot_point(count);
    errors += p == expected ? 0 : 1;
    if (count >= 0 && count < kPeriod) errors += slot_index(p) == count ? 0 : 1;
    if (++expected.slot == 20) {
      expected.slot = 0;
      if (++expected.sfn == 1024) {
        expected.sfn = 0;
        if (++expected.hsfn == 1024) expected.hsfn = 0;
      }
    }
  }
  EXPECT_EQ(errors, 0);
}

TEST(SlotPoint, DistanceInvertsAdditionAcrossEveryWrap) {
  constexpr int32_t kSteps[] = {0, 1, -1, 5, 19, -20, 20'479, -20'480, 10'485'759, -10'485'760};
  for (const int64_t base : {int64_t{0}, int64_t{19}, int64_t{20'479}, kPeriod / 2, kPeriod - 1}) {
    for (const int32_t step : kSteps) {
      const SlotPoint from = slot_point(base);
      EXPECT_EQ(slot_distance(from + step, from), step) << base << " + " << step;
    }
  }
}

TEST(SlotPoint, SampleToSlotIsExactAtBothRates) {
  for (const uint32_t slot_samples : {11'520U, 23'040U}) {
    // The last count is about ten years.
    for (const int64_t count :
         {int64_t{-3}, int64_t{-1}, int64_t{0}, int64_t{1}, kPeriod, int64_t{630'000'000'000}}) {
      const SampleTime start = slot_start_sample(count, slot_samples);
      EXPECT_EQ(slot_count_at(start - 1, slot_samples), count - 1);
      EXPECT_EQ(slot_count_at(start, slot_samples), count);
      EXPECT_EQ(slot_count_at(start + slot_samples - 1, slot_samples), count);
      EXPECT_EQ(slot_count_at(start + slot_samples, slot_samples), count + 1);
    }
  }
}

}  // namespace
}  // namespace gstack
