#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "common/rt/guard.h"
#include "ran/mac/sched/grid/cell_layout.h"
#include "ran/mac/sched/grid/dl_grid.h"
#include "ran/mac/sched/grid/rb_mask.h"
#include "tests/ran/grid/re_auditor.h"
#include "tests/ran/grid/test_cell.h"

namespace gstack::ran {
namespace {

using test::make_test_cell;
using test::make_test_ue;

std::vector<int> rbs_of(const RbMask& mask) {
  std::vector<int> rbs;
  for (int rb = 0; rb < 128; ++rb) {
    if (mask.test(static_cast<size_t>(rb))) rbs.push_back(rb);
  }
  return rbs;
}

// --- RbMask ------------------------------------------------------------------------------------

TEST(RbMask, AllRangesAgainstBits) {
  for (size_t first = 0; first <= 128; ++first) {
    for (size_t n = 0; n <= 128 - first; ++n) {
      const RbMask mask = RbMask::range(first, n);
      ASSERT_EQ(mask.count(), n);
      ASSERT_EQ(mask.empty(), n == 0);
      for (size_t rb = 0; rb < 128; ++rb) ASSERT_EQ(mask.test(rb), rb >= first && rb < first + n);
      const RbRange run = mask.run_from(0);
      ASSERT_EQ(run.n_rb, n);
      if (n != 0) {
        ASSERT_EQ(run.start, first);
      }
    }
  }
}

TEST(RbMask, Runs) {
  const RbMask mask = RbMask::range(0, 3) | RbMask::range(60, 10) | RbMask::range(100, 6);
  EXPECT_EQ(mask.run_from(0), (RbRange{0, 3}));
  EXPECT_EQ(mask.run_from(3), (RbRange{60, 10}));
  EXPECT_EQ(mask.run_from(65), (RbRange{65, 5}));
  EXPECT_EQ(mask.run_from(70), (RbRange{100, 6}));
  EXPECT_EQ(mask.run_from(106).n_rb, 0);
  EXPECT_EQ(longest_run(mask), (RbRange{60, 10}));
  EXPECT_EQ(first_run(mask, 3), (RbRange{0, 3}));
  EXPECT_EQ(first_run(mask, 4), (RbRange{60, 4}));
  EXPECT_FALSE(first_run(mask, 11).has_value());
  EXPECT_EQ(longest_run(RbMask{}).n_rb, 0);
  EXPECT_EQ(mask.without(RbMask::range(62, 60)), RbMask::range(0, 3) | RbMask::range(60, 2));
  EXPECT_TRUE(mask.intersects(RbMask::range(2, 1)));
  EXPECT_FALSE(mask.intersects(RbMask::range(3, 57)));
}

// --- The layout --------------------------------------------------------------------------------

// ran-protocols.md 2.4: c ... c + 19 or c + 20 in symbols 2-5 of slot 0 of even frames
TEST(CellLayout, Ssb) {
  for (const uint16_t n_rb : {uint16_t{51}, uint16_t{106}}) {
    for (const bool on_rb : {true, false}) {
      const auto layout = make_cell_layout(make_test_cell({.n_rb = n_rb, .ssb_on_rb = on_rb}));
      ASSERT_TRUE(layout);
      const RbMask ssb = RbMask::range(n_rb == 51 ? 16 : 43, on_rb ? 20 : 21);
      for (size_t slot = 0; slot < 40; ++slot) {
        for (size_t symbol = 0; symbol < 14; ++symbol) {
          const size_t n_dl = slot % 10 < 7 ? 14 : slot % 10 == 7 ? 6 : 0;
          const RbMask expected = symbol >= n_dl                            ? RbMask::range(0, n_rb)
                                  : slot == 0 && symbol >= 2 && symbol <= 5 ? ssb
                                                                            : RbMask{};
          ASSERT_EQ(layout.value().dl_closed[slot][symbol], expected) << slot << " " << symbol;
        }
        ASSERT_EQ(layout.value().is_ul[slot], slot % 10 >= 8);
      }
      EXPECT_TRUE(layout.value().has_ssb({5, 4, 0}));
      EXPECT_FALSE(layout.value().has_ssb({5, 5, 0}));
      EXPECT_FALSE(layout.value().has_ssb({5, 4, 1}));
    }
  }
}

TEST(CellLayout, CsiRs) {
  const auto layout = make_cell_layout(make_test_cell({}));
  ASSERT_TRUE(layout);
  const auto list = layout.value().csi_rs_in({0, 2, 11});
  ASSERT_EQ(list.size(), 4U);
  EXPECT_EQ(list[0].symbol_mask, 1U << 4);
  EXPECT_EQ(list[0].re_mask, 0b0001'0001'0001);
  EXPECT_EQ(list[1].symbol_mask, 1U << 8);
  EXPECT_EQ(list[2].symbol_mask, 1U << 12);
  EXPECT_EQ(list[2].re_mask, 1);
  EXPECT_EQ(list[3].re_mask, 0b1111'0000);
  EXPECT_EQ(layout.value().csi_rs_in({0, 2, 12}).size(), 2U);
  EXPECT_TRUE(layout.value().csi_rs_in({0, 3, 11}).empty());  // slot 31 of 40
}

// The whole list counts, whatever the number, row and type of its entries: every row of TS 38.211
// V17.11.0 Table 7.4.1.5.3-1 against the auditor, which has the table group by group.
TEST(CellLayout, CsiRsOfAllRows) {
  constexpr std::array<int, 18> kBits = {1, 1, 1, 1, 1, 4, 2, 2, 6, 3, 4, 4, 3, 3, 3, 4, 4, 4};
  for (uint8_t row = 1; row <= 18; ++row) {
    const uint32_t n_bits = row == 1 ? 4 : row == 2 ? 12 : row == 4 ? 3 : 6;
    for (uint32_t bitmap = 0; bitmap < 1U << n_bits; ++bitmap) {
      phy::PeriodicCsiRs csi_rs{};
      csi_rs.period_slots = 40;
      csi_rs.offset_slots = 14;
      csi_rs.pdu.n_rb = 106;
      csi_rs.pdu.row = row;
      csi_rs.pdu.freq_bitmap = static_cast<uint16_t>(bitmap);
      csi_rs.pdu.l0 = 3;
      csi_rs.pdu.l1 = 9;
      csi_rs.pdu.density = row == 1 ? phy::kDensityThree : phy::kDensityOne;
      csi_rs.pdu.type = static_cast<uint8_t>(bitmap % 3);
      CellConfig cell = make_test_cell({});
      cell.phy.periodic_csi_rs.push_back(csi_rs);
      const auto layout = make_cell_layout(cell);
      if (std::popcount(bitmap) != kBits[row - 1U]) {
        EXPECT_FALSE(layout) << int{row} << " " << bitmap;
        continue;
      }
      ASSERT_TRUE(layout) << layout.error().message;
      const auto list = layout.value().csi_rs_in({0, 0, 14});
      ASSERT_EQ(list.size(), 1U);
      std::vector<std::pair<uint32_t, uint32_t>> reserved;
      for (uint32_t symbol = 0; symbol < 14; ++symbol) {
        for (uint32_t k = 0; k < 12; ++k) {
          if ((uint32_t{list[0].symbol_mask} >> symbol & 1U) != 0 &&
              (uint32_t{list[0].re_mask} >> k & 1U) != 0) {
            reserved.emplace_back(symbol, k);
          }
        }
      }
      auto expected = test::ReAuditor::csi_rs_res(csi_rs.pdu);
      std::sort(expected.begin(), expected.end());
      ASSERT_EQ(reserved, expected) << int{row} << " " << bitmap;
      ASSERT_EQ(layout.value().csi_rs_in({0, 0, 11}).size(), 4U);  // the others are still there
    }
  }
}

// By hand: row 4 with b_1 is subcarriers 4-7; row 17 with b_0 ... b_3 takes 0-7 in l_0, l_0 + 1,
// l_1 and l_1 + 1.
TEST(CellLayout, CsiRsByHand) {
  using Res = std::vector<std::pair<uint32_t, uint32_t>>;
  phy::CsiRsPdu pdu{};
  pdu.row = 4;
  pdu.freq_bitmap = 0b10;
  pdu.l0 = 12;
  EXPECT_EQ(test::ReAuditor::csi_rs_res(pdu), (Res{{12, 4}, {12, 5}, {12, 6}, {12, 7}}));
  pdu.row = 17;
  pdu.freq_bitmap = 0b1111;
  pdu.l0 = 5;
  pdu.l1 = 9;
  const Res res = test::ReAuditor::csi_rs_res(pdu);
  EXPECT_EQ(res.size(), 32U);
  for (const uint32_t symbol : {5U, 6U, 9U, 10U}) {
    for (uint32_t k = 0; k < 8; ++k) {
      EXPECT_EQ(std::count(res.begin(), res.end(), std::pair(symbol, k)), 1) << symbol << " " << k;
    }
  }
}

// 2.2, 2.13: the last DL slot with HARQ-ACK in slot 8 is slot 3, for slot 9 it is slot 7.
TEST(CellLayout, LastAckLeadAndPrach) {
  const auto layout = make_cell_layout(make_test_cell({}));
  ASSERT_TRUE(layout);
  EXPECT_EQ(layout.value().last_ack_lead[8], 5);
  EXPECT_EQ(layout.value().last_ack_lead[9], 2);
  EXPECT_EQ(layout.value().last_ack_lead[3], 0);
  EXPECT_EQ(layout.value().prach.slot, 19);
  EXPECT_EQ(layout.value().prach.start_symbol, 9);
  EXPECT_EQ(layout.value().prach.n_symbols, 4);
  EXPECT_EQ(layout.value().prach.rb, (RbRange{4, 12}));

  CellConfig b4 = make_test_cell({});
  b4.phy.prach.config_index = 159;
  const auto other = make_cell_layout(b4);
  ASSERT_TRUE(other);
  EXPECT_EQ(other.value().prach.start_symbol, 0);
  EXPECT_EQ(other.value().prach.n_symbols, 12);
}

TEST(CellLayout, K1OfMsg4) {
  const auto layout = make_cell_layout(make_test_cell({}));
  ASSERT_TRUE(layout);
  // Table of 2.2: the K1 in use leaves Msg4 enough time in every slot but the special one.
  const std::vector<int> expected = {8, 7, 6, 5, 5, 4, 3, 0};
  for (size_t slot = 0; slot < 8; ++slot) {
    EXPECT_EQ(k1_of_msg4(layout.value().timing.dl[slot]), expected[slot]) << slot;
  }
  DlSlotTiming timing{};
  timing.k1 = 2;
  timing.k1_values_msg4.push_back(7);
  EXPECT_EQ(k1_of_msg4(timing), 7);
}

TEST(CellLayout, Refuses) {
  const std::vector<std::pair<const char*, std::function<void(CellConfig&)>>> faults = {
      {"carrier", [](CellConfig& cell) { cell.phy.carrier_n_rb = 107; }},
      {"CORESET 0", [](CellConfig& cell) { cell.coreset0_start_rb = 59; }},
      {"SSB", [](CellConfig& cell) { cell.phy.ssb.period_ms = 40; }},
      {"SSB", [](CellConfig& cell) { cell.phy.ssb.offset_to_point_a = 180; }},
      {"searchSpaceZero", [](CellConfig& cell) { cell.search_space_zero = 1; }},
      {"pucch-ResourceCommon", [](CellConfig& cell) { cell.pucch_resource_common = 2; }},
      {"prach", [](CellConfig& cell) { cell.phy.prach.config_index = 101; }},
      {"PRACH", [](CellConfig& cell) { cell.phy.prach.freq_start_crb = 3; }},
      {"CSI-RS", [](CellConfig& cell) { cell.phy.periodic_csi_rs[0].period_slots = 80; }},
      {"CSI-RS", [](CellConfig& cell) { cell.phy.periodic_csi_rs[0].pdu.l0 = 0; }},
      {"CSI-RS", [](CellConfig& cell) { cell.phy.periodic_csi_rs[0].pdu.row = 19; }},
      {"CSI-RS", [](CellConfig& cell) { cell.phy.periodic_csi_rs[0].pdu.freq_bitmap = 0x10; }},
      {"CSI-RS",
       [](CellConfig& cell) {  // a shift by 33 is one by 1 on some machines
         cell.phy.periodic_csi_rs[4].pdu.l0 = 33;
       }},
      {"CSI-RS",
       [](CellConfig& cell) {
         phy::CsiRsPdu& pdu = cell.phy.periodic_csi_rs[4].pdu;
         pdu.row = 13;
         pdu.freq_bitmap = 0b111;
         pdu.l0 = 5;
         pdu.l1 = 33;
       }},
      {"CSI-RS",
       [](CellConfig& cell) { cell.phy.periodic_csi_rs[4].pdu.density = phy::kDensityHalfOdd; }},
      {"CSI-RS",
       [](CellConfig& cell) {  // the second symbol would be in the next slot
         cell.phy.periodic_csi_rs[4].pdu.row = 5;
         cell.phy.periodic_csi_rs[4].pdu.l0 = 13;
       }},
      {"TDD", [](CellConfig& cell) { cell.phy.tdd.period_slots = 0; }},
  };
  for (const auto& [text, make_fault] : faults) {
    CellConfig cell = make_test_cell({});
    make_fault(cell);
    const auto layout = make_cell_layout(cell);
    ASSERT_FALSE(layout) << text;
    EXPECT_EQ(layout.error().code, Errc::invalid_argument);
    EXPECT_NE(layout.error().message.find(text), std::string::npos) << layout.error().message;
  }
}

// --- PDSCH -------------------------------------------------------------------------------------

// The same mapping written twice: here from the DCI, in the auditor from the PDU
TEST(PdschPrbs, AgreesWithTheAuditor) {
  for (const uint16_t n_rb : {uint16_t{51}, uint16_t{106}}) {
    for (const uint16_t offset : {uint16_t{0}, uint16_t{1}}) {  // also odd BWP starts
      CellConfig cell = make_test_cell({.n_rb = n_rb});
      cell.phy.offset_to_carrier = offset;
      cell.phy.ssb.offset_to_point_a =
          static_cast<uint16_t>(cell.phy.ssb.offset_to_point_a + 2 * offset);
      cell.phy.prach.freq_start_crb = static_cast<uint16_t>(4 + offset);
      const auto layout = make_cell_layout(cell);
      ASSERT_TRUE(layout) << layout.error().message;
      const test::ReAuditor auditor(cell);
      for (const uint8_t context : {phy::kVrbDedicated, phy::kVrbCss, phy::kVrbType0Css}) {
        const uint16_t size = context == phy::kVrbDedicated ? n_rb : uint16_t{48};
        for (const bool interleaved : {false, true}) {
          if (interleaved && context == phy::kVrbDedicated) continue;
          for (uint16_t start = 0; start < size; ++start) {
            for (uint16_t n = 1; n <= size - start; ++n) {
              phy::PdschPdu pdu{};
              pdu.bwp_start_crb = offset;
              pdu.bwp_size = n_rb;
              pdu.freq.start_vrb = start;
              pdu.freq.n_vrb = n;
              pdu.vrb_interleaved = interleaved;
              pdu.vrb_context = context;
              pdu.coreset_start_prb = cell.coreset0_start_rb;
              pdu.n_bwp_init_rb = 48;
              RbMask expected;
              for (const uint32_t prb : auditor.pdsch_prbs(pdu)) expected |= RbMask::range(prb, 1);
              const rt::RtScope scope;
              ASSERT_EQ(pdsch_prbs(layout.value(), {{start, n}, context, interleaved}), expected)
                  << int{context} << interleaved << " " << start << "+" << n;
            }
          }
        }
      }
    }
  }
}

TEST(PdschPrbs, OutsideOfTheRegion) {
  const auto layout = make_cell_layout(make_test_cell({}));
  ASSERT_TRUE(layout);
  EXPECT_TRUE(pdsch_prbs(layout.value(), {{47, 2}, phy::kVrbCss, false}).empty());
  EXPECT_TRUE(pdsch_prbs(layout.value(), {{47, 2}, phy::kVrbCss, true}).empty());
  EXPECT_TRUE(pdsch_prbs(layout.value(), {{100, 7}, phy::kVrbDedicated, false}).empty());
  EXPECT_TRUE(pdsch_prbs(layout.value(), {{0, 0}, phy::kVrbDedicated, false}).empty());
}

// TS 38.214 V17.16.0 Table 5.1.2.1.1-1: 1_0 counts in the list of SIB1, 1_1 in that of the UE.
TEST(PdschTime, FieldsOfBothFormats) {
  const CellConfig cell = make_test_cell({});
  const auto layout = make_cell_layout(cell);
  ASSERT_TRUE(layout);
  UeL2Config odd = make_test_ue(cell, 1);  // {1, 5}, {1, 13}: the other way round
  PdschTime time = pdsch_time(layout.value(), {0, 0, 3}, &odd);
  EXPECT_EQ(time.alloc.n_symbols, 13);
  EXPECT_EQ(time.field_1_0, 0);
  EXPECT_EQ(time.field_1_1, 1);
  time = pdsch_time(layout.value(), {0, 0, 7}, &odd);
  EXPECT_EQ(time.alloc.n_symbols, 5);
  EXPECT_EQ(time.field_1_0, 1);
  EXPECT_EQ(time.field_1_1, 0);
  odd.pdsch.alloc.pop_back();  // only {1, 5}
  EXPECT_EQ(pdsch_time(layout.value(), {0, 0, 3}, &odd).field_1_1, kNoRow);
  EXPECT_EQ(pdsch_time(layout.value(), {0, 0, 3}, nullptr).field_1_1, kNoRow);
  EXPECT_EQ(pdsch_time(layout.value(), {0, 0, 8}, &odd).field_1_0, kNoRow);
}

// --- DlGrid ------------------------------------------------------------------------------------

class DlGridTest : public testing::Test {
 protected:
  CellLayout layout = make_cell_layout(make_test_cell({})).value();
  DlGrid grid{layout};
  static constexpr TimeAlloc kWhole{0, 1, 13};
};

TEST_F(DlGridTest, SsbSlot) {
  grid.advance({0, 6, 0});
  // k_SSB > 0: 43 RBs below and 42 above (the table of 2.4)
  EXPECT_EQ(rbs_of(grid.pdsch_free({0, 6, 0}, kWhole)).size(), 85U);
  EXPECT_EQ(grid.pdsch_free({0, 6, 0}, kWhole), RbMask::range(0, 43) | RbMask::range(64, 42));
  // Interleaving spreads VRBs over the whole CORESET, here into the SSB.
  const PdschRbs spread{{0, 20}, phy::kVrbCss, true};
  EXPECT_FALSE(grid.is_pdsch_free({0, 6, 0}, spread, kWhole));
  EXPECT_TRUE(grid.is_pdsch_free({0, 6, 1}, spread, kWhole));
  EXPECT_TRUE(grid.is_pdsch_free({0, 6, 0}, {{0, 16}, phy::kVrbCss, false}, kWhole));
  EXPECT_FALSE(grid.is_pdsch_free({0, 6, 0}, {{0, 17}, phy::kVrbCss, false}, kWhole));
  // The first symbol is free for PDCCH.
  EXPECT_TRUE(grid.is_pdcch_free({0, 6, 0}, RbMask::range(43, 20), 1));
}

TEST_F(DlGridTest, ReservationsLastUntilTheSlotIsOver) {
  const SlotPoint slot{0, 1, 2};
  const rt::RtScope scope;
  grid.advance(slot);
  grid.add_pdsch(slot, {{10, 5}, phy::kVrbDedicated, false}, kWhole);
  grid.add_pdsch(slot + 39, {{0, 106}, phy::kVrbDedicated, false}, kWhole);
  EXPECT_FALSE(grid.pdsch_free(slot, kWhole).test(12));
  EXPECT_TRUE(grid.pdsch_free(slot, kWhole).test(15));
  EXPECT_TRUE(grid.pdsch_free(slot + 1, kWhole).test(12));
  for (int32_t i = 1; i <= 39; ++i) grid.advance(slot + i);
  EXPECT_TRUE(grid.pdsch_free(slot + 39, kWhole).empty());
  grid.advance(slot + 40);
  EXPECT_EQ(grid.pdsch_free(slot + 40, kWhole), layout.carrier);
  EXPECT_EQ(grid.pdsch_free(slot + 79, kWhole), layout.carrier);
}

TEST_F(DlGridTest, GapClearsEverything) {
  const SlotPoint slot{0, 1, 2};
  grid.advance(slot);
  grid.add_pdsch(slot + 1, {{0, 106}, phy::kVrbDedicated, false}, kWhole);
  grid.advance(slot + 41);  // the same place in the grid
  EXPECT_EQ(grid.pdsch_free(slot + 41, kWhole), layout.carrier);
}

TEST_F(DlGridTest, EightPdschs) {
  const SlotPoint slot{0, 1, 2};
  grid.advance(slot);
  for (uint16_t i = 0; i < 8; ++i) {
    EXPECT_FALSE(grid.pdsch_free(slot, kWhole).empty());
    grid.add_pdsch(slot, {{i, 1}, phy::kVrbDedicated, false}, kWhole);
  }
  EXPECT_TRUE(grid.pdsch_free(slot, kWhole).empty());
}

using DlGridDeathTest = DlGridTest;
TEST_F(DlGridDeathTest, TakenTwice) {
  grid.advance({0, 1, 2});
  grid.add_pdsch({0, 1, 2}, {{10, 5}, phy::kVrbDedicated, false}, kWhole);
  EXPECT_DEATH(grid.add_pdsch({0, 1, 2}, {{14, 5}, phy::kVrbDedicated, false}, kWhole), "not free");
  EXPECT_DEATH((void)grid.pdsch_free({0, 1, 1}, kWhole), "not in the grid");
  EXPECT_DEATH((void)grid.pdsch_free({0, 3, 2}, kWhole), "not in the grid");
}

}  // namespace
}  // namespace gstack::ran
