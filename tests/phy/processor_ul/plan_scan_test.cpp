// The joint plan of docs/phy.md 5.4 with everything that takes time: the tables of the document
// again, and its scan over loads, delays, wake-ups and slow cores. See virtual_decoder.h.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "tests/common/rt_guard/require.h"
#include "tests/phy/processor_ul/virtual_decoder.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::phy::test {
namespace {

constexpr Speeds e_cores(double factor) { return {1, factor, factor, factor, factor}; }
constexpr Speeds cpu_10_11(double factor) { return {1, 1, 1, factor, factor}; }
constexpr Speeds kMemcpy = {1.03, 1.49, 1.49, 2.1, 2.1};
constexpr double kStep = 1;  // of the time, us

Load make_load(bool is_wide, uint8_t first, uint8_t second, uint32_t n_uci, double wake,
               const Speeds& known, const Speeds& real) {
  Load load{.is_wide = is_wide, .slots = {}, .wake = wake, .known = known, .real = real};
  load.slots[0] = {.tbs = full_band(is_wide, first), .n_uci = n_uci};
  load.slots[1] = {.tbs = full_band(is_wide, second), .n_uci = n_uci};
  return load;
}

// --- The tables ----------------------------------------------------------------------------------

struct Row {
  const char* name;
  bool is_wide;
  uint8_t transmission;  // of both slots
  uint32_t n_uci;
  double wake;
  Speeds speeds;
  std::array<double, 2> end;  // after the arrival of the samples, us; 0: not in the document
  std::array<int, 2> limit;
  std::array<int, 2> cut;  // code blocks
};

// "Sonuç: 8 tam yineleme sığar" and "Dört E işçisi birden yavaşlarsa". The document reports of a
// slot 1850 us - margin.
const std::vector<Row>& rows() {
  static const std::vector<Row> all = {
      {"20 MHz, first", false, 1, 4, 37, e_cores(1), {368, 353}, {8, 8}, {0, 0}},
      {"40 MHz, first", true, 1, 4, 37, e_cores(1), {759, 546}, {8, 8}, {0, 0}},
      {"20 MHz, 4th", false, 4, 4, 37, e_cores(1), {672, 594}, {8, 8}, {0, 0}},
      {"40 MHz, 4th", true, 4, 4, 37, e_cores(1), {1119, 1259}, {8, 8}, {0, 0}},
      {"20 MHz, 4th, heavy", false, 4, 32, 37, e_cores(1), {1110, 985}, {8, 8}, {0, 0}},
      {"40 MHz, 4th, heavy", true, 4, 32, 37, e_cores(1), {1455, 1563}, {8, 8}, {0, 0}},
      {"40 MHz, heavy, CPU 10-11 1.11",
       true,
       4,
       32,
       37,
       cpu_10_11(1.11),
       {1556, 1604},
       {8, 7},
       {0, 0}},
      {"40 MHz, heavy, CPU 10-11 1.20",
       true,
       4,
       32,
       37,
       cpu_10_11(1.2),
       {1568, 1618},
       {8, 7},
       {0, 0}},
      {"20 MHz, 4th, late", false, 4, 4, 150, e_cores(1), {967, 877}, {8, 8}, {0, 0}},
      {"40 MHz, 4th, late", true, 4, 4, 150, e_cores(1), {1392, 1598}, {8, 8}, {0, 0}},
      {"20 MHz, heavy, late", false, 4, 32, 150, e_cores(1), {1449, 1241}, {8, 8}, {0, 0}},
      {"40 MHz, heavy, late", true, 4, 32, 150, e_cores(1), {1794, 1844}, {8, 8}, {0, 3}},
      {"E 1.11, heavy", true, 4, 32, 37, e_cores(1.11), {0, 1629}, {8, 7}, {0, 0}},
      {"E 1.20, heavy", true, 4, 32, 37, e_cores(1.2), {0, 1652}, {7, 7}, {0, 0}},
      {"E 1.20, heavy, late", true, 4, 32, 150, e_cores(1.2), {1813, 0}, {7, 6}, {1, 1}},
      {"E 1.24, heavy", true, 4, 32, 37, e_cores(1.24), {0, 1572}, {7, 6}, {0, 0}},
      {"memcpy", true, 4, 4, 37, kMemcpy, {0, 1671}, {8, 7}, {0, 0}},
      {"memcpy, heavy", true, 4, 32, 37, kMemcpy, {0, 1617}, {6, 5}, {0, 0}},
      {"memcpy, late", true, 4, 4, 150, kMemcpy, {0, 1781}, {7, 7}, {0, 0}},
      {"memcpy, heavy, late", true, 4, 32, 150, kMemcpy, {0, 1841}, {5, 5}, {0, 0}},
  };
  return all;
}

TEST(PlanScan, ReproducesTheTables) {
  std::array<UplinkTimeline, 2> timelines{UplinkTimeline(false), UplinkTimeline(true)};
  for (const Row& row : rows()) {
    SCOPED_TRACE(row.name);
    const Outcome outcome = timelines.at(row.is_wide ? 1 : 0)
                                .run(make_load(row.is_wide, row.transmission, row.transmission,
                                               row.n_uci, row.wake, row.speeds, row.speeds));
    std::printf("%-32s %5.0f / %5.0f  margin %5.0f  planned %d / %d  limit %d / %d  cut %d / %d\n",
                row.name, outcome[0].end, outcome[1].end,
                std::min(outcome[0].margin, outcome[1].margin), outcome[0].planned,
                outcome[1].planned, outcome[0].limit, outcome[1].limit, outcome[0].cut,
                outcome[1].cut);
    for (size_t s = 0; s < 2; ++s) {
      EXPECT_EQ(outcome.at(s).planned, row.limit.at(s)) << "slot " << 8 + s;
      EXPECT_EQ(outcome.at(s).cut, row.cut.at(s)) << "slot " << 8 + s;
      if (row.end.at(s) != 0) {
        EXPECT_NEAR(outcome.at(s).end, row.end.at(s), 5) << "slot " << 8 + s;
      }
    }
  }
}

// The same loads with the cycles of the decoder that L1 has: always all of the 8 iterations.
TEST(PlanScan, MarginsOfTheProductionDecoder) {
  std::array<UplinkTimeline, 2> timelines{UplinkTimeline(false), UplinkTimeline(true)};
  std::printf("both slots, us to pusch_due     n 4, 37  n 32, 37  n 32, 150\n");
  for (const bool is_wide : {false, true}) {
    for (const uint8_t transmission : {uint8_t{1}, uint8_t{4}}) {
      std::printf("%s, transmission %d        ", is_wide ? "40 MHz" : "20 MHz", transmission);
      for (const auto& [n_uci, wake] :
           {std::pair{4U, 37.0}, std::pair{32U, 37.0}, std::pair{32U, 150.0}}) {
        Load load =
            make_load(is_wide, transmission, transmission, n_uci, wake, e_cores(1), e_cores(1));
        load.with_draft_decoder = false;
        const Outcome outcome = timelines.at(is_wide ? 1 : 0).run(load);
        double margin = 1e9;
        for (const SlotOutcome& slot : outcome) {
          EXPECT_EQ(slot.planned, 8);
          EXPECT_EQ(slot.cut, 0);
          margin = std::min(margin, slot.margin);
        }
        // The worst load of the document leaves 6 us, with blocks cut off.
        EXPECT_GE(margin, 250);
        std::printf(" %9.0f", margin);
      }
      std::printf("\n");
    }
  }
}

// --- Other requests than two in time -------------------------------------------------------------

// docs/phy.md 5.4, below the table "istek elde ...": 40 MHz, 4th transmission twice, n = 32.
TEST(PlanScan, GivesTimeThatNobodyNeeds) {
  UplinkTimeline timeline(true);
  Load load = make_load(true, 4, 4, 32, 37, kMemcpy, kMemcpy);
  Outcome outcome = timeline.run(load);
  EXPECT_EQ(outcome[0].planned, 6);
  EXPECT_EQ(outcome[1].planned, 5);
  // No share for a request that is late or never comes.
  load.slots[1].is_requested = false;
  outcome = timeline.run(load);
  EXPECT_EQ(outcome[0].planned, 8);
  EXPECT_GE(outcome[0].margin, 0);
  // The CRC of the first slot holds after 3 iterations: the second one gets its time.
  load.slots[1].is_requested = true;
  load.slots[0].right_after = 3;
  outcome = timeline.run(load);
  EXPECT_EQ(outcome[1].planned, 5);
  EXPECT_EQ(outcome[1].limit, 7);
  EXPECT_GE(outcome[1].margin, 0);
  // The samples of the second one are lost: its front end leaves the calendar first.
  load = make_load(true, 4, 4, 32, 37, e_cores(1.2), e_cores(1.2));
  load.slots[1].is_lost = true;
  outcome = timeline.run(load);
  EXPECT_EQ(outcome[0].planned, 7);
  EXPECT_EQ(outcome[0].limit, 8);
  EXPECT_GE(outcome[0].margin, 0);
}

// --- The scan ------------------------------------------------------------------------------------

std::string describe(const Load& load, const Outcome& outcome) {
  std::ostringstream text;
  text << "wake " << load.wake;
  for (size_t s = 0; s < 2; ++s) {
    const SlotLoad& slot = load.slots.at(s);
    text << "; slot " << 8 + s << ": n " << slot.n_uci << ", delay " << slot.delay << ", TBs";
    for (const TbLoad& tb : slot.tbs) {
      text << ' ' << tb.n_rb << 'x' << int{tb.transmission};
    }
    text << ", planned " << outcome.at(s).planned << ", limit " << outcome.at(s).limit << ", cut "
         << outcome.at(s).cut << ", end " << outcome.at(s).end << ", margin "
         << outcome.at(s).margin;
  }
  return text.str();
}

struct Total {
  int cases = 0, tbs_below_four = 0, most_blocks_below_four = 0, not_accepted = 0;
  double least_margin = 1e9;
  std::string worst;  // the load with that margin

  void add(const Load& load, const Outcome& outcome) {
    ++cases;
    for (const SlotOutcome& slot : outcome) {
      if (slot.margin < least_margin) {
        worst = describe(load, outcome);
      }
      tbs_below_four += slot.tbs_below_four;
      not_accepted += slot.not_accepted;
      most_blocks_below_four = std::max(most_blocks_below_four, slot.blocks_below_four);
      least_margin = std::min(least_margin, slot.margin);
    }
  }
  void print(const std::string& name) const {
    std::printf(
        "%s: %d cases, %d TBs with a block below 4 iterations, at most %d such blocks in a "
        "slot, least margin %.1f us\n",
        name.c_str(), cases, tbs_below_four, most_blocks_below_four, least_margin);
    std::printf("  %s\n", worst.c_str());
  }
};

constexpr std::array<Speeds, 5> kSpeeds = {e_cores(1), e_cores(1.11), e_cores(1.2), e_cores(1.24),
                                           kMemcpy};
constexpr std::array<const char*, 5> kSpeedNames = {"even", "e111", "e120", "e124", "memcpy"};

// 16 pairs of transmissions, 16 pairs of delays, n = 4 and 32, wake-ups of 37 and 150 us.
template <class Visit>
void for_each_load(bool is_wide, const Speeds& known, const Speeds& real, const Visit& visit) {
  for (uint32_t i = 0; i < 16 * 16 * 4; ++i) {
    Load load = make_load(is_wide, static_cast<uint8_t>(1 + (i & 3)),
                          static_cast<uint8_t>(1 + (i >> 2 & 3)), (i >> 8 & 1) != 0 ? 32 : 4,
                          (i >> 9 & 1) != 0 ? 150 : 37, known, real);
    load.slots[0].delay = 50 * (i >> 4 & 3);
    load.slots[1].delay = 50 * (i >> 6 & 3);
    visit(load);
  }
}

class PlanScan : public testing::TestWithParam<std::tuple<bool, size_t>> {};
INSTANTIATE_TEST_SUITE_P(Loads, PlanScan,
                         testing::Combine(testing::Bool(), testing::Range(size_t{0}, size_t{5})),
                         [](const auto& test) {
                           return std::string(std::get<0>(test.param) ? "40mhz_" : "20mhz_") +
                                  kSpeedNames.at(std::get<1>(test.param));
                         });

// 10 240 cases in all: with the speeds known every code block gets at least 4 iterations.
TEST_P(PlanScan, SpeedIsKnown) {
  const auto& [is_wide, speed] = GetParam();
  UplinkTimeline timeline(is_wide);
  Total total;
  for_each_load(is_wide, kSpeeds.at(speed), kSpeeds.at(speed), [&](const Load& load) {
    const Outcome outcome = timeline.run(load);
    total.add(load, outcome);
    // The limit of a first transmission is always 8.
    for (size_t s = 0; s < 2; ++s) {
      if (load.slots.at(s).tbs[0].transmission == 1) {
        EXPECT_EQ(outcome.at(s).planned, 8);
      }
    }
  });
  total.print("known");
  EXPECT_EQ(total.cases, 1'024);
  EXPECT_EQ(total.tbs_below_four, 0);
  EXPECT_EQ(total.not_accepted, 0);
  EXPECT_GE(total.least_margin, -kStep);
}

// 8192 cases: the cores have become slow when slot 8 is planned, and nobody knows it yet. Some
// blocks do not get their 4 iterations, but no result misses its tick.
TEST_P(PlanScan, SlowdownHasJustBegun) {
  const auto& [is_wide, speed] = GetParam();
  if (speed == 0) {
    return;  // nothing has slowed down
  }
  UplinkTimeline timeline(is_wide);
  Total total;
  for_each_load(is_wide, e_cores(1), kSpeeds.at(speed),
                [&](const Load& load) { total.add(load, timeline.run(load)); });
  total.print("not known");
  EXPECT_EQ(total.cases, 1'024);
  EXPECT_GE(total.least_margin, -kStep);
  // docs/phy.md 5.4: 192 TBs in all, most of them with the slowest cores; at most 6 blocks of a
  // slot.
  constexpr std::array<int, 5> kTbs = {0, 2, 13, 17, 160};
  EXPECT_LE(total.tbs_below_four, is_wide ? kTbs.at(speed) : 0);
  EXPECT_LE(total.most_blocks_below_four, 6);
}

// Several TBs of all kinds per slot, delays and numbers of UCI results as they come.
TEST_P(PlanScan, ManyTransportBlocks) {
  const auto& [is_wide, speed] = GetParam();
  UplinkTimeline timeline(is_wide);
  std::mt19937 random(static_cast<uint32_t>(speed));
  const auto pick = [&](int from, int to) {
    return std::uniform_int_distribution<int>(from, to)(random);
  };
  Total total;
  for (int i = 0; i < 400; ++i) {
    Load load{.is_wide = is_wide,
              .slots = {},
              .wake = pick(0, 1) == 0 ? 37.0 : 150.0,
              .known = kSpeeds.at(speed),
              .real = kSpeeds.at(speed)};
    for (SlotLoad& slot : load.slots) {
      const int n_rb = is_wide ? 106 : 51;
      const int n = pick(1, 8);
      int first = 0;
      for (int t = 0; t < n; ++t) {
        const int width = std::max(4, (n_rb - first) / (n - t) + pick(-3, 0));
        slot.tbs.push_back({.start_rb = static_cast<uint16_t>(first),
                            .n_rb = static_cast<uint16_t>(width),
                            .transmission = static_cast<uint8_t>(pick(1, 4))});
        first += width;
      }
      slot.n_uci = static_cast<uint32_t>(pick(0, 32));
      slot.delay = pick(0, 150);
      slot.right_after = pick(0, 3) == 0 ? pick(1, 8) : 99;
    }
    total.add(load, timeline.run(load));
  }
  total.print("many TBs");
  EXPECT_EQ(total.not_accepted, 0);
  EXPECT_EQ(total.tbs_below_four, 0);
  EXPECT_GE(total.least_margin, -kStep);
}

}  // namespace
}  // namespace gstack::phy::test
