// Expected positions are worked out by hand from phy.md 1.1, 1.2 and platform.md 1.3, 2.5.

#include "gnb/front_end/cell_timing.h"

#include <gtest/gtest.h>

#include <tuple>
#include <vector>

namespace gstack::gnb {

static bool operator==(const SlotPlan& a, const SlotPlan& b) {
  return a.dl_symbols == b.dl_symbols && a.ul_symbols == b.ul_symbols &&
         a.burst_end == b.burst_end && a.burst_continues == b.burst_continues;
}

namespace {

constexpr uint16_t kAll = 0x3FFF;

CellTiming::Config config_20mhz(const phy::TddPattern& tdd) {
  return {.sample_rate_hz = 23'040'000,
          .slot_samples = 11'520,
          .n_ta_offset_tc = 25'600,
          .tx_lead_samples = 230,
          .tx_tail_samples = 230,
          .tdd = tdd};
}

void expect_plans(const CellTiming::Config& config, const std::vector<SlotPlan>& expected) {
  const Result<CellTiming> timing = CellTiming::create(config);
  ASSERT_TRUE(timing) << timing.error().message;
  const auto period = static_cast<int64_t>(expected.size());
  for (const int64_t first : {int64_t{0}, 20 * period, -period, kSlotPointPeriod}) {
    for (int64_t s = 0; s < period; ++s) {
      EXPECT_TRUE(timing.value().plan(first + s) == expected[static_cast<size_t>(s)])
          << "slot " << first << " + " << s;
    }
  }
}

const SlotPlan kDlSlot{.dl_symbols = kAll, .burst_end = 11'520, .burst_continues = true};
const SlotPlan kUlSlot{.ul_symbols = kAll};

// 768-point FFT: prefixes of 54, first 66 samples, so symbol 6 begins at 66 - 54 + 6 * 822 = 4944.
TEST(CellTiming, Burst7D1S2UAt20MHz) {
  const SlotPlan special{.dl_symbols = 0x003F, .ul_symbols = 0x3C00, .burst_end = 5174};
  expect_plans(config_20mhz({10, 7, 6, 2, 4}), {kDlSlot, kDlSlot, kDlSlot, kDlSlot, kDlSlot,
                                                kDlSlot, kDlSlot, special, kUlSlot, kUlSlot});
}

// 1536-point FFT: prefixes of 108, first 132 samples: 24 + 6 * 1644 = 9888.
TEST(CellTiming, Burst7D1S2UAt40MHz) {
  CellTiming::Config config = config_20mhz({10, 7, 6, 2, 4});
  config.sample_rate_hz = 46'080'000;
  config.slot_samples = 23'040;
  config.tx_lead_samples = config.tx_tail_samples = 460;
  const Result<CellTiming> timing = CellTiming::create(config);
  ASSERT_TRUE(timing) << timing.error().message;
  EXPECT_EQ(timing.value().plan(7).burst_end, 10'348U);
  EXPECT_EQ(timing.value().tx_lead_samples(), 460U);
  EXPECT_EQ(timing.value().rx_start(0), -600);
}

// Symbol 10 begins at 12 + 10 * 822 = 8232.
TEST(CellTiming, BurstDddsu) {
  const SlotPlan special{.dl_symbols = 0x03FF, .ul_symbols = 0x3000, .burst_end = 8462};
  expect_plans(config_20mhz({5, 3, 10, 1, 2}), {kDlSlot, kDlSlot, kDlSlot, special, kUlSlot});
}

TEST(CellTiming, TailReachesIntoASlotWithoutDl) {
  const SlotPlan tail{.burst_end = 230};
  expect_plans(config_20mhz({4, 2, 0, 1, 0}), {kDlSlot, kDlSlot, tail, kUlSlot});
}

TEST(CellTiming, BurstInEverySlot) {
  // Symbol 3 begins at 12 + 3 * 822 = 2478.
  expect_plans(config_20mhz({1, 0, 3, 0, 5}),
               {{.dl_symbols = 0x0007, .ul_symbols = 0x3E00, .burst_end = 2708}});
}

TEST(CellTiming, WithoutUlTheBurstNeverEnds) {
  expect_plans(config_20mhz({2, 2, 0, 0, 0}), {kDlSlot, kDlSlot});
}

// In S symbol 9 is between DL and UL: 7410 to 8232. The UL window begins at 8232 - 300 = 7932.
TEST(CellTiming, BurstEndsBeforeTheUlWindow) {
  CellTiming::Config config = config_20mhz({10, 7, 9, 2, 4});
  config.tx_tail_samples = 522;
  const Result<CellTiming> timing = CellTiming::create(config);
  ASSERT_TRUE(timing) << timing.error().message;
  EXPECT_EQ(timing.value().plan(7).burst_end, 7932U);
  config.tx_tail_samples = 523;
  EXPECT_FALSE(CellTiming::create(config));
}

TEST(CellTiming, UlWindowsBeginEarly) {
  const CellTiming timing = CellTiming::create(config_20mhz({10, 7, 6, 2, 4})).value();
  EXPECT_EQ(timing.rx_start(0), -300);
  EXPECT_EQ(timing.rx_start(3), 34'260);
  EXPECT_EQ(timing.rx_slot(-301), -1);
  EXPECT_EQ(timing.rx_slot(-300), 0);
  EXPECT_EQ(timing.rx_slot(11'219), 0);
  EXPECT_EQ(timing.rx_slot(11'220), 1);
}

TEST(CellTiming, RejectsWhatDoesNotFit) {
  const CellTiming::Config good = config_20mhz({10, 7, 6, 2, 4});
  EXPECT_TRUE(CellTiming::create(good));
  const auto rejects = [&](auto change) {
    CellTiming::Config config = good;
    change(config);
    return !CellTiming::create(config);
  };
  EXPECT_TRUE(rejects([](auto& c) { c.slot_samples = 0; }));
  EXPECT_TRUE(rejects([](auto& c) { c.slot_samples = 23'040; }));  // 1 ms
  EXPECT_TRUE(rejects([](auto& c) { c.sample_rate_hz = 20'000'000, c.slot_samples = 10'000; }));
  EXPECT_TRUE(rejects([](auto& c) { c.n_ta_offset_tc = 25'601; }));
  EXPECT_TRUE(rejects([](auto& c) { c.tdd.period_slots = 0; }));
  EXPECT_TRUE(rejects([](auto& c) { c.tdd = {3, 1, 0, 1, 0}; }));   // not in a frame
  EXPECT_TRUE(rejects([](auto& c) { c.tdd = {10, 0, 0, 2, 4}; }));  // no DL
  EXPECT_TRUE(rejects([](auto& c) { c.tdd = {10, 7, 14, 1, 0}; }));
  EXPECT_TRUE(rejects([](auto& c) { c.tdd = {10, 7, 0, 1, 14}; }));
  EXPECT_TRUE(rejects([](auto& c) { c.tdd = {10, 7, 8, 2, 7}; }));  // 15 symbols in S
  EXPECT_TRUE(rejects([](auto& c) { c.tdd = {10, 10, 1, 0, 0}; }));
  EXPECT_TRUE(rejects([](auto& c) { c.tdd = {10, 1, 0, 10, 1}; }));
  EXPECT_TRUE(rejects([](auto& c) { c.tdd = {10, 7, 10, 2, 4}; }));  // no room to switch
  EXPECT_TRUE(rejects([](auto& c) { c.tx_lead_samples = 301; }));    // on air in the UL
  EXPECT_TRUE(rejects([](auto& c) { c.tdd = {1, 0, 13, 0, 0}, c.tx_tail_samples = 600; }));
  EXPECT_TRUE(rejects([](auto& c) { c.tdd = {4, 1, 0, 0, 0}, c.tx_lead_samples = 11'521; }));
}

}  // namespace
}  // namespace gstack::gnb
