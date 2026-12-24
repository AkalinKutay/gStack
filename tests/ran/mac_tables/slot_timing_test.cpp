#include "ran/mac/tables/slot_timing.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <numeric>
#include <vector>

#include "common/rt/guard.h"

namespace gstack::ran {
namespace {

using Values = std::vector<int>;

// The lists of SIB1 (ran-protocols.md 2.2): PDSCH {1, 13} and {1, 5}; PUSCH K2 = 1 ... 8, whole
// slot
std::unique_ptr<CellConfig> cell(phy::TddPattern tdd, uint8_t dl_lead_slots = 2,
                                 uint8_t first_k2 = 1) {
  auto config = std::make_unique<CellConfig>();
  config->phy.tdd = tdd;
  config->phy.dl_lead_slots = dl_lead_slots;
  config->phy.n_ta_offset_tc = 25600;
  config->pdsch_alloc.push_back({0, 1, 13});
  config->pdsch_alloc.push_back({0, 1, 5});
  for (uint8_t i = 0; i < 8; ++i) {
    config->pusch_alloc.push_back({static_cast<uint8_t>(first_k2 + i), 0, 14});
  }
  return config;
}

constexpr phy::TddPattern k7D1S2U{10, 7, 6, 2, 4};
constexpr phy::TddPattern kDddsu{5, 3, 10, 1, 2};

Values values(const StaticVector<uint8_t, 8>& list) { return {list.begin(), list.end()}; }
Values k2_of(const CellConfig& config, const StaticVector<uint8_t, 8>& rows) {
  Values k2;
  for (const uint8_t row : rows) {
    k2.push_back(config.pusch_alloc[row].k);
  }
  return k2;
}

struct Row {  // of the table in 2.2
  Values k1, k1_msg4, k2, msg3_k2;
  int k1_used;
};

void expect_rows(const CellConfig& config, const std::vector<Row>& rows) {
  const auto timing = make_slot_timing(config);
  ASSERT_TRUE(timing) << timing.error().message;
  ASSERT_EQ(timing.value().period_slots, config.phy.tdd.period_slots);
  for (size_t slot = 0; slot < config.phy.tdd.period_slots; ++slot) {
    const DlSlotTiming& dl = timing.value().dl[slot];
    const Row row = slot < rows.size() ? rows[slot] : Row{};  // UL slots
    EXPECT_EQ(values(dl.k1_values), row.k1) << slot;
    EXPECT_EQ(values(dl.k1_values_msg4), row.k1_msg4) << slot;
    EXPECT_EQ(k2_of(config, dl.pusch_rows), row.k2) << slot;
    EXPECT_EQ(k2_of(config, dl.msg3_rows), row.msg3_k2) << slot;
    EXPECT_EQ(dl.k1, row.k1_used) << slot;
  }
}

TEST(SlotTiming, SevenDlOneSpecialTwoUl) {
  // The table of ran-protocols.md 2.2 and the K1 decided there. Slot 6 to 8 leaves 487 us, enough
  // for the 463.8 us of a PUCCH alone but not for the 499.5 us of one that overlaps CSI, SR or a
  // PUSCH.
  expect_rows(*cell(k7D1S2U), {{{8}, {8}, {8}, {5, 6}, 8},
                               {{7, 8}, {7, 8}, {7, 8}, {4, 5}, 7},
                               {{6, 7}, {6, 7}, {6, 7}, {3, 4}, 6},
                               {{5, 6}, {5, 6}, {5, 6}, {2, 3}, 5},
                               {{4, 5}, {4, 5}, {4, 5}, {1, 2}, 5},
                               {{3, 4}, {3, 4}, {3, 4}, {1}, 4},
                               {{3}, {3}, {2, 3}, {}, 3},
                               {{2}, {}, {2}, {8}, 2}});
}

TEST(SlotTiming, Msg3InTheNextPeriod) {
  const auto config = cell(k7D1S2U, 2, 2);  // K2 = 2 ... 9
  const auto timing = make_slot_timing(*config);
  ASSERT_TRUE(timing);
  EXPECT_EQ(k2_of(*config, timing.value().dl[6].msg3_rows), Values{9});
  EXPECT_EQ(k2_of(*config, timing.value().dl[7].msg3_rows), (Values{8, 9}));
}

// Slot 5 to 8 and slot 6 to 9 leave 987 us: enough without the 0.5 ms of TS 38.213 V17.14.0 8.3,
// not for the 1391.9 us with them.
TEST(SlotTiming, Msg3NeedsHalfAMillisecondMore) {
  const auto config = cell(k7D1S2U, 2, 0);  // K2 = 0 ... 7
  const auto timing = make_slot_timing(*config);
  ASSERT_TRUE(timing);
  EXPECT_EQ(k2_of(*config, timing.value().dl[5].msg3_rows), Values{1});
  EXPECT_EQ(k2_of(*config, timing.value().dl[6].msg3_rows), Values{});
}

// By hand: UL slot 4 of 5; the special slot has 10 DL symbols, so the short PDSCH, symbols 1 to 5.
// Slot 2 to 4 leaves 487 us, too little for 499.5 us, so slot 2 has to wait for slot 9 with slot 3.
TEST(SlotTiming, ThreeDlOneSpecialOneUl) {
  expect_rows(*cell(kDddsu), {{{4}, {4}, {4}, {1, 6}, 4},
                              {{3, 8}, {3, 8}, {3, 8}, {5}, 3},
                              {{7}, {7}, {2, 7}, {4}, 7},
                              {{6}, {6}, {6}, {3, 8}, 6}});
}

TEST(SlotTiming, PdschRowBySlot) {
  const auto timing = make_slot_timing(*cell(k7D1S2U));
  ASSERT_TRUE(timing);
  for (size_t slot = 0; slot < 10; ++slot) {
    EXPECT_EQ(timing.value().dl[slot].pdsch_row, slot < 7 ? 0 : slot == 7 ? 1 : kNoRow) << slot;
  }
}

// The table of ran-protocols.md 2.3 and the sentence on L = 1 and 3
TEST(SlotTiming, PuschDue) {
  const struct {
    phy::TddPattern tdd;
    uint8_t dl_lead_slots;
    int due_lead;
  } cases[] = {{k7D1S2U, 1, 6},
               {k7D1S2U, 2, 5},
               {k7D1S2U, 3, 4},
               // 2.5 ms: the grant for the next UL slot would have to leave in tick u, so k* is
               // that of the one after it.
               {kDddsu, 1, 6},
               {kDddsu, 2, 5},
               {kDddsu, 3, 4}};
  for (const auto& test : cases) {
    const auto timing = make_slot_timing(*cell(test.tdd, test.dl_lead_slots));
    ASSERT_TRUE(timing);
    for (size_t slot = 0; slot < test.tdd.period_slots; ++slot) {
      const bool ul = slot >= size_t{test.tdd.period_slots} - test.tdd.ul_slots;
      EXPECT_EQ(timing.value().ul[slot].last_grant_lead, ul ? 2 : 0) << slot;
      EXPECT_EQ(timing.value().ul[slot].pusch_due_lead, ul ? test.due_lead : 0) << slot;
    }
  }
}

// 14 symbols from the end of the PDCCH to the PUSCH, N2 + d_2,1 + 1 of TS 38.213 V17.14.0 9.2.5,
// are enough only without the timing advance.
TEST(SlotTiming, TimingAdvanceCounts) {
  const auto config = cell(k7D1S2U);
  config->pusch_alloc.clear();
  config->pusch_alloc.push_back({1, 2, 12});  // 14 symbols after symbol 1 of the slot before
  config->pusch_alloc.push_back({1, 3, 11});
  config->pusch_alloc.push_back({1, 1, 13});  // 13 symbols
  config->pusch_alloc.push_back({1, 4, 11});  // does not end within the slot
  const auto with = make_slot_timing(*config);
  ASSERT_TRUE(with);
  EXPECT_EQ(values(with.value().dl[7].pusch_rows), Values{1});
  config->phy.n_ta_offset_tc = 0;
  const auto without = make_slot_timing(*config);
  ASSERT_TRUE(without);
  EXPECT_EQ(values(without.value().dl[7].pusch_rows), (Values{0, 1}));
}

// PUSCH in the UL symbols of the special slot, 10 to 13
TEST(SlotTiming, PuschInTheSpecialSlot) {
  const auto config = cell(k7D1S2U);
  config->pusch_alloc.clear();
  config->pusch_alloc.push_back({1, 10, 4});
  config->pusch_alloc.push_back({1, 9, 5});
  const auto timing = make_slot_timing(*config);
  ASSERT_TRUE(timing);
  EXPECT_EQ(values(timing.value().dl[6].pusch_rows), Values{0});
  EXPECT_EQ(timing.value().ul[7].last_grant_lead, 1);
}

// The rules of 2.2 and TS 38.214 V17.16.0 5.1 for every pattern that repeats in a frame
TEST(SlotTiming, FeedbackKeepsItsOrderAndIsShared) {
  int made = 0;
  for (const uint8_t period : std::array<uint8_t, 5>{2, 4, 5, 10, 20}) {
    for (uint8_t dl_slots = 0; dl_slots < period; ++dl_slots) {
      for (uint8_t ul_slots = 1; dl_slots + ul_slots <= period; ++ul_slots) {
        for (uint8_t dl_symbols = 0; dl_symbols < 14; ++dl_symbols) {
          if (dl_slots + ul_slots == period && dl_symbols != 0) {
            continue;
          }
          const phy::TddPattern tdd{period, dl_slots, dl_symbols, ul_slots, 0};
          SCOPED_TRACE(testing::Message() << int{period} << " slots: " << int{dl_slots} << " DL, "
                                          << int{dl_symbols} << " symbols, " << int{ul_slots});
          const auto timing = make_slot_timing(*cell(tdd));
          // 499.5 us of TS 38.213 V17.14.0 9.2.5 and 13 us of timing advance: a whole slot between
          // PDSCH and PUCCH is not enough after a PDSCH that ends with symbol 13, but it is after
          // the short one that ends with symbol 5.
          std::vector<Values> k1(period);
          for (int slot = 0; slot < dl_slots + (dl_symbols >= 6 ? 1 : 0); ++slot) {
            for (int value = slot < dl_slots ? 3 : 2; value <= 8; ++value) {
              if ((slot + value) % period >= period - ul_slots) {
                k1[static_cast<size_t>(slot)].push_back(value);
              }
            }
          }
          if (!timing) {
            EXPECT_TRUE(std::all_of(k1.begin(), k1.end(), [](const Values& v) {
              return v.empty();
            })) << timing.error().message;
            continue;
          }
          for (size_t slot = 0; slot < period; ++slot) {
            ASSERT_EQ(values(timing.value().dl[slot].k1_values), k1[slot]) << slot;
          }
          ++made;
          int last = 0;
          std::vector<int> load(size_t{period});
          for (int slot = 0; slot < 2 * period; ++slot) {
            const DlSlotTiming& dl = timing.value().dl[static_cast<size_t>(slot % period)];
            ASSERT_EQ(dl.k1 != 0, !dl.k1_values.empty());
            if (dl.k1 == 0) {
              continue;
            }
            ASSERT_NE(std::find(dl.k1_values.begin(), dl.k1_values.end(), dl.k1),
                      dl.k1_values.end());
            ASSERT_GE(slot + dl.k1, last);
            last = slot + dl.k1;
            load[static_cast<size_t>(last % period)] += slot < period ? 1 : 0;
          }
          const int n_dl = std::accumulate(load.begin(), load.end(), 0);
          const auto n_ul = std::count_if(load.begin(), load.end(), [](int n) { return n != 0; });
          EXPECT_LE(*std::max_element(load.begin(), load.end()), (n_dl + n_ul - 1) / n_ul);
        }
      }
    }
  }
  EXPECT_GT(made, 1500);
}

TEST(SlotTiming, BySlotPoint) {
  const auto made = make_slot_timing(*cell(k7D1S2U));
  ASSERT_TRUE(made);
  const SlotTiming& timing = made.value();
  const rt::RtScope real_time;
  EXPECT_EQ(&timing.dl_at({3, 1023, 17}), &timing.dl[7]);
  EXPECT_EQ(&timing.ul_at({0, 0, 19}), &timing.ul[9]);
}

TEST(SlotTiming, PatternsThatCannotWork) {
  const struct {
    const char* what;
    phy::TddPattern tdd;
  } cases[] = {{"no period", {0, 0, 0, 0, 0}},
               {"does not repeat in a frame", {8, 5, 6, 2, 4}},
               {"longer than a frame", {40, 7, 6, 2, 4}},
               {"DL and UL slots overlap", {10, 8, 0, 3, 0}},
               {"DL and UL symbols overlap", {10, 7, 8, 2, 7}},
               {"14 symbols are a slot", {10, 6, 14, 2, 0}},
               {"no UL slot", {10, 9, 6, 0, 4}},
               {"no DL slot", {10, 0, 0, 10, 0}},
               {"UL out of reach of K1", {20, 1, 0, 1, 0}}};
  for (const auto& test : cases) {
    const auto timing = make_slot_timing(*cell(test.tdd));
    ASSERT_FALSE(timing) << test.what;
    EXPECT_EQ(timing.error().code, Errc::invalid_argument) << test.what;
    EXPECT_FALSE(timing.error().message.empty()) << test.what;
  }
  const auto no_grants = cell(k7D1S2U);
  no_grants->pusch_alloc.clear();
  EXPECT_FALSE(make_slot_timing(*no_grants));
}

}  // namespace
}  // namespace gstack::ran
