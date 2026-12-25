#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdlib>
#include <memory>
#include <set>

#include "common/rt/guard.h"
#include "ran/mac/sched/policy/tb_shape.h"
#include "ran/mac/tables/mcs.h"

namespace gstack::ran {
namespace {

const TbsTable& tables() {
  static const auto table = std::make_unique<TbsTable>();
  return *table;
}

uint16_t mask(std::initializer_list<int> symbols) {
  int bits = 0;
  for (const int symbol : symbols) {
    bits |= 1 << symbol;
  }
  return static_cast<uint16_t>(bits);
}

// Rows of TS 38.211 V17.11.0 Table 7.4.1.1.2-3 (Table 6.4.1.1.3-3 for PUSCH has the same ones) for
// mapping type A, by l_d
TEST(TbShape, DmrsPositions) {
  struct Row {
    uint8_t l_d;
    std::array<uint16_t, 3> pos;
  };
  const uint16_t alone = mask({2});
  for (const Row& row :
       {Row{4, {alone, alone, alone}}, Row{6, {alone, alone, alone}}, Row{7, {alone, alone, alone}},
        Row{8, {alone, mask({2, 7}), mask({2, 7})}}, Row{9, {alone, mask({2, 7}), mask({2, 7})}},
        Row{10, {alone, mask({2, 9}), mask({2, 6, 9})}},
        Row{12, {alone, mask({2, 9}), mask({2, 6, 9})}},
        Row{13, {alone, mask({2, 11}), mask({2, 7, 11})}},
        Row{14, {alone, mask({2, 11}), mask({2, 7, 11})}}}) {
    for (uint8_t pos = 0; pos < 3; ++pos) {
      for (const uint8_t start : {uint8_t{0}, uint8_t{1}, uint8_t{2}}) {
        const TimeAlloc alloc{
            .k = 0, .start_symbol = start, .n_symbols = static_cast<uint8_t>(row.l_d - start)};
        EXPECT_EQ(dmrs_symbols(alloc, pos), row.pos.at(pos)) << int{row.l_d} << " " << int{pos};
        EXPECT_EQ(data_symbols(alloc, pos),
                  row.l_d - start - std::popcount(unsigned{row.pos.at(pos)}));
      }
    }
  }
}

// The peak TBs of ran-protocols.md 2.4 and 2.13
TEST(TbShape, PeakTbs) {
  const TimeAlloc dl{.k = 0, .start_symbol = 1, .n_symbols = 13};
  const TimeAlloc ul{.k = 0, .start_symbol = 0, .n_symbols = 14};
  EXPECT_EQ(make_tb(tables(), McsTable::Qam256, 27, data_symbols(dl, 1), 106).size_bytes * 8,
            104496U);
  EXPECT_EQ(make_tb(tables(), McsTable::Qam256, 27, data_symbols(dl, 1), 51).size_bytes * 8,
            50184U);
  const HarqTb largest = make_tb(tables(), McsTable::Qam256, 27, data_symbols(ul, 1), 106);
  EXPECT_EQ(largest.size_bytes * 8, 112648U);
  EXPECT_EQ(largest.n_cb, 14);
  EXPECT_EQ(make_tb(tables(), McsTable::Qam64, 28, data_symbols(ul, 1), 51).size_bytes * 8, 40976U);
}

TEST(TbShape, FewestPrbs) {
  for (const uint8_t mcs : {uint8_t{0}, uint8_t{9}, uint8_t{27}}) {
    for (uint32_t bytes = 1; bytes < 14'000; bytes = bytes * 5 / 4 + 1) {
      const uint16_t n_rb = prbs_for(tables(), McsTable::Qam256, mcs, 11, bytes);
      if (n_rb <= kMaxCarrierPrb) {
        EXPECT_GE(tables().bytes(McsTable::Qam256, mcs, 11, n_rb), bytes);
      } else {
        EXPECT_LT(tables().bytes(McsTable::Qam256, mcs, 11, kMaxCarrierPrb), bytes);
      }
      if (n_rb > 1) {
        EXPECT_LT(tables().bytes(McsTable::Qam256, mcs, 11, n_rb - 1U), bytes);
      }
    }
  }
}

// --- Code rate -----------------------------------------------------------------------------------

TEST(TbShape, ReservedRes) {
  const TimeAlloc alloc{.k = 0, .start_symbol = 1, .n_symbols = 13};
  // TRS: 3 REs in symbols 4 and 8 over 106 RBs from CRB 2 on; and symbol 0, before the PDSCH
  const std::array<phy::ReservedRe, 2> trs = {{
      {.start_crb = 2, .n_rb = 106, .symbol_mask = 1U << 4 | 1U << 8, .re_mask = 0x111},
      {.start_crb = 0, .n_rb = 106, .symbol_mask = 1U << 0, .re_mask = 0xFFF},
  }};
  EXPECT_EQ(reserved_res(trs, alloc, {.start = 10, .n_rb = 20}, 0), 120U);
  EXPECT_EQ(reserved_res(trs, alloc, {.start = 0, .n_rb = 20}, 0), 108U);  // PRB 0, 1: CRB 0, 1
  EXPECT_EQ(reserved_res(trs, alloc, {.start = 0, .n_rb = 20}, 2), 120U);
  EXPECT_EQ(reserved_res(trs, alloc, {.start = 100, .n_rb = 6}, 4), 24U);
}

TEST(TbShape, HighestCodeRate) {
  // MCS 27 on 106 PRBs has 0.926; the TRS of ran-protocols.md 2.13 takes 6 of 132 REs.
  const uint32_t bytes = tables().bytes(McsTable::Qam256, 27, 11, 106);
  EXPECT_TRUE(is_decodable(bytes, 132 * 106, 8));
  EXPECT_FALSE(is_decodable(bytes, 126 * 106, 8));
  // (104496 + 24) / (0.95 * 8) = 13752.6 REs
  EXPECT_TRUE(is_decodable(bytes, 13'753, 8));
  EXPECT_FALSE(is_decodable(bytes, 13'752, 8));
}

// --- Repetitions ---------------------------------------------------------------------------------

// What the UE makes of the DCI has to be the TB of the first transmission.
TEST(TbShape, RepetitionKeepsSizeAndBaseGraph) {
  struct Change {
    McsTable first, then;
    uint8_t first_symbols, symbols;
    uint16_t max_rb;
    double at_least;  // share of the sizes that fit
  };
  for (const Change& change : {Change{McsTable::Qam64, McsTable::Qam64, 11, 12, 98, 0.98},
                               Change{McsTable::Qam256, McsTable::Qam256, 4, 11, 106, 0.94},
                               Change{McsTable::Qam256, McsTable::Qam64, 11, 10, 48, 0.9},
                               Change{McsTable::Qam256, McsTable::Qam256, 12, 12, 43, 0.85}}) {
    int n = 0;
    int found = 0;
    for (uint8_t mcs = 0; mcs <= max_mcs(change.first); ++mcs) {
      for (uint16_t n_rb = 1; n_rb <= std::min<int>(51, change.max_rb + 8); ++n_rb) {
        const HarqTb tb = make_tb(tables(), change.first, mcs, change.first_symbols, n_rb);
        const auto shape = repeat_shape(tables(), tb, change.then, change.symbols, change.max_rb);
        ++n;
        if (!shape) {
          continue;
        }
        ++found;
        ASSERT_LE(shape->n_rb, change.max_rb);
        ASSERT_LE(shape->mcs, max_mcs(change.then));
        const ModCod modcod = mcs_modcod(change.then, shape->mcs);
        EXPECT_EQ(modcod.qam_order, shape->qam_order);
        EXPECT_EQ(modcod.code_rate_x10240, shape->code_rate_x10240);
        // Not by the table, but by the steps of TS 38.214 5.1.3.2
        ASSERT_EQ(tbs(12U * change.symbols, shape->n_rb, modcod), 8 * tb.size_bytes);
        ASSERT_EQ(ldpc_base_graph(8 * tb.size_bytes, modcod.code_rate_x10240), tb.ldpc_base_graph);
      }
    }
    EXPECT_GT(static_cast<double>(found) / n, change.at_least);
  }
}

TEST(TbShape, RepetitionStaysAsItWas) {
  const HarqTb tb = make_tb(tables(), McsTable::Qam256, 20, 11, 40);
  const auto same = repeat_shape(tables(), tb, McsTable::Qam256, 11, 40);
  ASSERT_TRUE(same);
  EXPECT_EQ(same->mcs, 20);
  EXPECT_EQ(same->n_rb, 40);
  EXPECT_FALSE(repeat_shape(tables(), tb, McsTable::Qam256, 11, 0));
}

TEST(TbShape, RepetitionWithoutCodeRate) {
  // 51 PRBs with MCS 27; 43 are left beside the PUCCH band (2.13).
  const HarqTb tb = make_tb(tables(), McsTable::Qam256, 27, 12, 51);
  EXPECT_FALSE(repeat_without_rate(tb, McsTable::Qam256, 12, 43, RepeatUse::Alone));  // 1.1 alone
  const auto combined = repeat_without_rate(tb, McsTable::Qam256, 12, 43, RepeatUse::Combined);
  ASSERT_TRUE(combined);
  EXPECT_EQ(combined->mcs, 31);  // TS 38.214 Table 5.1.3.1-2: 256QAM
  EXPECT_EQ(combined->qam_order, 8);
  EXPECT_EQ(combined->n_rb, 43);
  EXPECT_FALSE(repeat_without_rate(tb, McsTable::Qam256, 12, 25, RepeatUse::Combined));
  EXPECT_TRUE(repeat_without_rate(tb, McsTable::Qam256, 12, 26, RepeatUse::Combined));
  // DCI 1_0: 64QAM, and any RBs will do for a HARQ-ACK
  const auto answer = repeat_without_rate(tb, McsTable::Qam64, 11, 5, RepeatUse::Answer);
  ASSERT_TRUE(answer);
  EXPECT_EQ(answer->mcs, 31);
  EXPECT_EQ(answer->n_rb, 5);
  EXPECT_FALSE(repeat_without_rate(tb, McsTable::Qam64, 11, 0, RepeatUse::Answer));

  // 16QAM, 0.64 on 20 PRBs; on 10 PRBs it takes 64QAM to stay below 0.95.
  const HarqTb small = make_tb(tables(), McsTable::Qam64, 16, 11, 20);
  const auto wide = repeat_without_rate(small, McsTable::Qam64, 11, 30, RepeatUse::Alone);
  ASSERT_TRUE(wide);
  EXPECT_EQ(wide->mcs, 30);  // Table 5.1.3.1-1: 16QAM
  EXPECT_EQ(wide->n_rb, 20);
  const auto narrow = repeat_without_rate(small, McsTable::Qam64, 11, 10, RepeatUse::Alone);
  ASSERT_TRUE(narrow);
  EXPECT_EQ(narrow->mcs, 31);
  EXPECT_EQ(narrow->qam_order, 6);
  EXPECT_FALSE(repeat_without_rate(small, McsTable::Qam64, 11, 0, RepeatUse::Alone));
}

// --- Place ---------------------------------------------------------------------------------------

TEST(TbShape, SmallestRunThatFits) {
  const FreqField field{.n_units = 106, .rbs_per_unit = 1, .bits = 13};
  // 16 below and 15 above an SSB, and 3 more
  const RbMask free = RbMask::range(0, 16) | RbMask::range(37, 15) | RbMask::range(60, 3);
  EXPECT_EQ(place_rbs(free, 2, field, 0), (RbRange{60, 2}));
  EXPECT_EQ(place_rbs(free, 4, field, 0), (RbRange{37, 4}));
  EXPECT_EQ(place_rbs(free, 16, field, 0), (RbRange{0, 16}));
  EXPECT_FALSE(place_rbs(free, 17, field, 0));
  EXPECT_EQ(place_up_to(free, 51, field, 0), (RbRange{0, 16}));
  EXPECT_FALSE(place_up_to({}, 5, field, 0));
  // Counted from the first RB of CORESET 0
  EXPECT_EQ(place_rbs(RbMask::range(27, 48), 48, {48, 1, 11}, 27), (RbRange{0, 48}));
}

// The field of a DCI 0_0 has the 11 bits for CORESET 0, the carrier 106 RBs (2.4).
TEST(TbShape, ShortenedField) {
  const FreqField field{.n_units = 106, .rbs_per_unit = 1, .bits = 11};
  for (uint16_t first = 0; first < 60; first = static_cast<uint16_t>(first + 7)) {
    for (uint16_t n = 1; n <= 106 - first; ++n) {
      const RbMask free = RbMask::range(first, size_t{106} - first);
      const auto place = place_up_to(free, n, field, 0);
      ASSERT_TRUE(place) << first << " " << n;
      EXPECT_TRUE(to_riv(field, *place));
      EXPECT_LE(place->n_rb, n);
      // No longer one can be written down.
      for (uint16_t more = place->n_rb + 1; more <= n; ++more) {
        for (uint16_t at = first; at + more <= 106; ++at) {
          EXPECT_FALSE(to_riv(field, {at, more})) << at << " " << more;
        }
      }
    }
  }
}

TEST(TbShape, RealTimeRules) {
  const TbsTable& table = tables();
  const rt::RtScope scope;
  const HarqTb tb = make_tb(table, McsTable::Qam256, 20, 11, 40);
  (void)repeat_shape(table, tb, McsTable::Qam64, 10, 48);
  (void)place_up_to(RbMask::range(0, 40), 30, {106, 1, 11}, 0);
}

}  // namespace
}  // namespace gstack::ran
