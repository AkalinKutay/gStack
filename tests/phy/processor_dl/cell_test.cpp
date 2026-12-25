// The check of ConfigRequest and what L1 derives from it (docs/phy.md 1.3, 1.5, 6.3 to 6.5).

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <limits>
#include <memory>

#include "phy/processor/control_cell.h"
#include "tests/phy/backend/bench.h"
#include "tests/phy/backend/downlink_cell.h"
#include "tests/phy/backend/messages_from_vectors.h"

namespace gstack::phy {
namespace {

using backend::Bench;
using backend::DownlinkCell;

L1Options limits_of(const ConfigRequest& cell) { return Bench::limits_of(cell); }

TEST(CellConfig, TheCellsOfTheVectorsAreValid) {
  for (const char* const name : {"20mhz", "40mhz", "20mhz_ssb1"}) {
    const ConfigRequest cell = DownlinkCell(name).config();
    EXPECT_EQ(find_invalid_field(cell, limits_of(cell)), 0U) << name;
  }
  // offsetToCarrier up to its largest value, TS 38.331 6.3.2.
  for (const uint16_t offset : {uint16_t{1}, uint16_t{2199}}) {
    const ConfigRequest cell = backend::make_cell({.n_rb = 106, .offset_to_carrier = offset});
    EXPECT_EQ(find_invalid_field(cell, limits_of(cell)), 0U) << offset;
  }
}

struct Change {
  uint32_t field;  // position in ConfigRequest, from 1
  const char* what;
  void (*make)(ConfigRequest&);
};

// One wrong value each. Where a value also contradicts another field, the first one is named.
constexpr auto
    kWrong =
        std::
            to_array<Change>(
                {
                    {1, "beyond 1007", [](ConfigRequest& c) { c.phys_cell_id = 1008; }},
                    {2, "odd",
                     [](ConfigRequest& c) {
                       ++c.dl_carrier_center_arfcn;
                       ++c.ul_carrier_center_arfcn;
                     }},
                    {3, "UL on another carrier",
                     [](ConfigRequest& c) { c.ul_carrier_center_arfcn += 2; }},
                    {4, "one RB off",
                     [](ConfigRequest& c) {
                       c.dl_point_a_arfcn = c.ul_point_a_arfcn = c.dl_point_a_arfcn + 24;
                     }},
                    {5, "UL differs", [](ConfigRequest& c) { c.ul_point_a_arfcn += 24; }},
                    {6, "off the sync raster", [](ConfigRequest& c) { c.ssb_arfcn += 24; }},
                    {6, "outside of the carrier", [](ConfigRequest& c) { c.ssb_arfcn += 96 * 20; }},
                    {7, "beyond 2199",
                     [](ConfigRequest& c) {
                       c.offset_to_carrier = 2200;
                       c.dl_point_a_arfcn = c.ul_point_a_arfcn = c.dl_point_a_arfcn - 24 * 2200;
                     }},
                    {8, "no carrier of phy.md 1.2",
                     [](ConfigRequest& c) {
                       c.carrier_n_rb = 50;
                       c.dl_point_a_arfcn = c.ul_point_a_arfcn = c.dl_point_a_arfcn + 12;
                     }},
                    {9, "15 kHz", [](ConfigRequest& c) { c.scs_mu = 0; }},
                    {10, "not 30 kHz times the FFT size",
                     [](ConfigRequest& c) { c.sample_rate_hz = 30'720'000; }},
                    {11, "no size of phy.md 1.2",
                     [](ConfigRequest& c) {
                       c.fft_size = 640;
                       c.sample_rate_hz = 30'000 * 640;
                     }},
                    {12, "none", [](ConfigRequest& c) { c.n_tx = 0; }},
                    {12, "two", [](ConfigRequest& c) { c.n_tx = 2; }},
                    {13, "none", [](ConfigRequest& c) { c.n_rx = 0; }},
                    {13, "beyond the limit", [](ConfigRequest& c) { c.n_rx = 2; }},
                    {14, "no whole number of samples",
                     [](ConfigRequest& c) { c.n_ta_offset_tc = 25'601; }},
                    {14, "a slot",
                     [](ConfigRequest& c) { c.n_ta_offset_tc = 480'000 * 4'096 / 2'000; }},
                    {15, "none", [](ConfigRequest& c) { c.dl_lead_slots = 0; }},
                    {15, "more than tx_slot holds", [](ConfigRequest& c) { c.dl_lead_slots = 5; }},
                    {16, "1", [](ConfigRequest& c) { c.dmrs_type_a_position = 1; }},
                    {17, "no period", [](ConfigRequest& c) { c.tdd.period_slots = 0; }},
                    {17, "a period that does not divide the frame",
                     [](ConfigRequest& c) { c.tdd.period_slots = 8; }},
                    {17, "more slots than the period",
                     [](ConfigRequest& c) { c.tdd.dl_slots = 8; }},
                    {17, "14 symbols in the special slot",
                     [](ConfigRequest& c) { c.tdd.dl_symbols = 14; }},
                    {17, "11 DL and 4 UL symbols in one slot",
                     [](ConfigRequest& c) { c.tdd.dl_symbols = 11; }},
                    {17, "no DL",
                     [](ConfigRequest& c) {
                       c.tdd.dl_slots = 0;
                       c.tdd.dl_symbols = 0;
                     }},
                    {18, "k_SSB", [](ConfigRequest& c) { c.ssb.k_ssb ^= 2; }},
                    {18, "offsetToPointA", [](ConfigRequest& c) { c.ssb.offset_to_point_a += 2; }},
                    {18, "MIB of another cell", [](ConfigRequest& c) { c.ssb.mib ^= 1U << 12; }},
                    {18, "CORESET 0 outside of the carrier",
                     [](ConfigRequest& c) { c.ssb.mib = (c.ssb.mib & ~(0xFU << 7)) | 10U << 7; }},
                    {18, "no period of the standard",
                     [](ConfigRequest& c) { c.ssb.period_ms = 30; }},
                    {18, "an SSB in symbols 8 to 11 of a slot with 6 DL symbols",
                     [](ConfigRequest& c) {
                       c.ssb.position_bitmap = 0x01;  // block 7: slot 3
                       c.tdd = {.period_slots = 5,
                                .dl_slots = 3,
                                .dl_symbols = 6,
                                .ul_slots = 1,
                                .ul_symbols = 2};
                     }},
                    {19, "format A1", [](ConfigRequest& c) { c.prach.format = kPrachFormatA1; }},
                    {19, "outside of the carrier",
                     [](ConfigRequest& c) { c.prach.freq_start_crb = 45; }},
                    {20, "a period of 7 slots",
                     [](ConfigRequest& c) { c.periodic_csi_rs[0].period_slots = 7; }},
                    {20, "in an UL slot",
                     [](ConfigRequest& c) { c.periodic_csi_rs[0].offset_slots = 8; }},
                    {20, "in an UL slot now and then",
                     [](ConfigRequest& c) { c.periodic_csi_rs[0].period_slots = 16; }},
                    {21, "full scale", [](ConfigRequest& c) { c.dl_rms_dbfs = 0; }},
                    {21, "no number",
                     [](ConfigRequest&
                            c) { c.dl_rms_dbfs = std::numeric_limits<float>::quiet_NaN(); }},
                    {22, "none", [](ConfigRequest& c) { c.max_ue = 0; }},
                    {22, "beyond the limit", [](ConfigRequest& c) { ++c.max_ue; }},
                    {23, "none", [](ConfigRequest& c) { c.ul_harq_processes = 0; }},
                    {23, "beyond the limit", [](ConfigRequest& c) { ++c.ul_harq_processes; }},
                    {24, "fewer than the plan needs",
                     [](ConfigRequest& c) { c.ldpc_max_iterations = 3; }},
                });

TEST(CellConfig, NamesTheInvalidField) {
  const ConfigRequest valid = DownlinkCell("20mhz").config();
  const L1Options limits = limits_of(valid);
  for (const Change& change : kWrong) {
    ConfigRequest cell = valid;
    change.make(cell);
    EXPECT_EQ(find_invalid_field(cell, limits), change.field) << change.what;
  }
}

TEST(CellConfig, TheZeroPowerResourceMayLieAnywhere) {
  ConfigRequest cell = DownlinkCell("20mhz").config();
  ASSERT_EQ(cell.periodic_csi_rs[5].pdu.type, kCsiRsZeroPower);
  cell.periodic_csi_rs[5].offset_slots = 8;
  EXPECT_EQ(find_invalid_field(cell, limits_of(cell)), 0U);
}

TEST(CellConfig, LargestLead) {
  ConfigRequest cell = DownlinkCell("20mhz").config();
  cell.dl_lead_slots = 4;
  EXPECT_EQ(find_invalid_field(cell, limits_of(cell)), 0U);
}

TEST(CellConfig, SmallerThanTheLimits) {
  const ConfigRequest small = DownlinkCell("20mhz").config();
  L1Options limits = limits_of(DownlinkCell("40mhz").config());
  limits.max_ue = 32;
  EXPECT_EQ(find_invalid_field(small, limits), 0U);
}

// TS 38.213 11.1, by hand for the two patterns of docs/phy.md 1.5.
TEST(TddSymbolsTest, PatternsOfTheCell) {
  const TddSymbols slow = tdd_symbols(
      {.period_slots = 10, .dl_slots = 7, .dl_symbols = 6, .ul_slots = 2, .ul_symbols = 4});
  for (const size_t period : {size_t{0}, size_t{10}}) {
    for (size_t slot = 0; slot < 7; ++slot) {
      EXPECT_EQ(slow.dl.at(period + slot), 0x3FFF);
      EXPECT_EQ(slow.ul.at(period + slot), 0);
    }
    EXPECT_EQ(slow.dl.at(period + 7), 0b00'0000'0011'1111);
    EXPECT_EQ(slow.ul.at(period + 7), 0b11'1100'0000'0000);
    for (const size_t slot : {size_t{8}, size_t{9}}) {
      EXPECT_EQ(slow.dl.at(period + slot), 0);
      EXPECT_EQ(slow.ul.at(period + slot), 0x3FFF);
    }
  }
  const TddSymbols fast = tdd_symbols(
      {.period_slots = 5, .dl_slots = 3, .dl_symbols = 10, .ul_slots = 1, .ul_symbols = 2});
  for (const size_t period : {size_t{0}, size_t{5}, size_t{10}, size_t{15}}) {
    EXPECT_EQ(fast.dl.at(period + 2), 0x3FFF);
    EXPECT_EQ(fast.dl.at(period + 3), 0b00'0011'1111'1111);
    EXPECT_EQ(fast.ul.at(period + 3), 0b11'0000'0000'0000);
    EXPECT_EQ(fast.dl.at(period + 4), 0);
    EXPECT_EQ(fast.ul.at(period + 4), 0x3FFF);
  }
}

TEST(SymbolMasks, Ranges) {
  EXPECT_EQ(symbol_range(0, 14), 0x3FFF);
  EXPECT_EQ(symbol_range(2, 3), 0b11100);
  EXPECT_EQ(symbol_range(5, 0), 0);
  EXPECT_EQ(symbol_range(13, 1), 1U << 13);
  // What lies behind the slot.
  EXPECT_EQ(symbol_range(12, 4), 0b11U << 12);
  EXPECT_EQ(symbol_range(14, 1), 0);
  EXPECT_EQ(symbol_range(255, 255), 0);
}

// TS 38.213 4.1, case C: symbols {2, 8} + 14 n.
TEST(SymbolMasks, SsbOfOneSlot) {
  EXPECT_EQ(ssb_symbols(0), 0);
  EXPECT_EQ(ssb_symbols(0b0000'0001), 0b0000'0011'1100);
  EXPECT_EQ(ssb_symbols(0b0100'0000), 0b0000'0011'1100);
  EXPECT_EQ(ssb_symbols(0b0000'0010), 0b1111'0000'0000);
  EXPECT_EQ(ssb_symbols(0b0000'1100), 0b1111'0011'1100);
}

// docs/phy.md 2.4: symbols 4 and 8 in slots 11 and 12, symbol 12 in slot 11, every second frame.
TEST(SymbolMasks, PeriodicCsiRs) {
  const ConfigRequest cell = DownlinkCell("20mhz").config();
  const auto symbols = [&](int64_t slot) {
    return periodic_csi_rs_symbols(cell, slot_point(slot));
  };
  EXPECT_EQ(symbols(11), 1U << 4 | 1U << 8 | 1U << 12);
  EXPECT_EQ(symbols(12), 1U << 4 | 1U << 8);
  EXPECT_EQ(symbols(13), 0);
  EXPECT_EQ(symbols(31), 0);
  EXPECT_EQ(symbols(20'480 + 40 + 11), 1U << 4 | 1U << 8 | 1U << 12);
}

// docs/phy.md 6.4, "DL teslim sınırı".
TEST(CellContextTest, BudgetByBandwidth) {
  const auto budget = [](const char* name) {
    return std::make_unique<CellContext>(DownlinkCell(name).config())->dl_budget_us;
  };
  EXPECT_EQ(budget("20mhz"), 120U);
  EXPECT_EQ(budget("40mhz"), 220U);
  // 51 resource blocks with a larger FFT than they need take longer as well.
  ConfigRequest cell = DownlinkCell("20mhz").config();
  cell.fft_size = 1'024;
  cell.sample_rate_hz = 30'720'000;
  ASSERT_EQ(find_invalid_field(cell, limits_of(cell)), 0U);
  EXPECT_EQ(std::make_unique<CellContext>(cell)->dl_budget_us, 220U);
}

// The other threads read the cell in use until commit(), however often the next one is built.
TEST(CellContextTest, TheNextCellLeavesTheOneInUseAlone) {
  const ConfigRequest small = DownlinkCell("20mhz").config();
  const ConfigRequest large = DownlinkCell("40mhz").config();
  const auto contexts = std::make_unique<CellContexts>();
  const CellContext* used = &contexts->build(small);
  contexts->commit();
  const CellContext* next = nullptr;
  for (int i = 0; i < 2; ++i) {
    next = &contexts->build(large);
    ASSERT_NE(next, used);
    EXPECT_EQ(used->config.carrier_n_rb, 51);
    EXPECT_EQ(next->config.carrier_n_rb, 106);
  }
  contexts->commit();
  EXPECT_NE(&contexts->build(small), next);
  EXPECT_EQ(next->config.carrier_n_rb, 106);
}

}  // namespace
}  // namespace gstack::phy
