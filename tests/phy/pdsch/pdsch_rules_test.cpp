// Which PDSCHs are sent and on which REs: the rules of phy.md 2.3 one by one, then random PDUs
// against a transmitter that goes through the standard one resource element at a time.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <compare>
#include <complex>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "phy/common/tb_size.h"
#include "phy/crc/crc.h"
#include "phy/downlink/csi_rs.h"
#include "phy/downlink/pdsch.h"
#include "phy/ldpc/encoder.h"
#include "phy/ldpc/rate_match.h"
#include "phy/ldpc/segmentation.h"
#include "phy/modulation/mapper.h"
#include "tests/phy/pdsch/pdsch_test_util.h"
#include "tests/phy/sequences/gold_reference.h"

namespace gstack::phy {
namespace {

using test::is_sent;
using test::kUntouched;
using test::make_cell;
using test::make_pdu;
using test::symbols;

// A PDSCH of DCI 1_0: Msg4, RAR, paging or, with kVrbType0Css, SIB1; CORESET 0 has the PRBs 2 to
// 49. MCS 0, 24 PRBs, 12 symbols: N_info = 607.5, TBS = 608 (tb_size_test.cpp).
PdschPdu make_common_pdu(uint8_t vrb_context) {
  PdschPdu pdu = make_pdu();
  pdu.rnti = vrb_context == kVrbType0Css ? test::kSiRnti : uint16_t{0x4700};
  pdu.mcs_table = kMcsTable64Qam;
  pdu.mcs_index = 0;
  pdu.qam_order = 2;
  pdu.code_rate_x10240 = 1200;
  pdu.tb_size_bytes = 608 / 8;
  pdu.ldpc_base_graph = 2;
  pdu.dmrs_symbol_mask = symbols({2, 7, 11});
  pdu.freq.start_vrb = 0;
  pdu.freq.n_vrb = 24;
  pdu.vrb_context = vrb_context;
  pdu.ref_point = vrb_context == kVrbType0Css ? kRefPointCoreset0 : kRefPointCrb0;
  pdu.coreset_start_prb = 2;
  pdu.n_bwp_init_rb = 48;
  pdu.start_symbol = 2;
  pdu.n_symbols = 12;
  pdu.rate_match_ssb = vrb_context != kVrbType0Css;
  return pdu;
}

struct Change {
  const char* what;
  std::function<void(PdschPdu&)> apply;
};

// --- Invalid PDUs -----------------------------------------------------------------------------

// Those of a retransmission, so that the size is not what rejects them.
TEST(PdschRules, InvalidDedicatedPdus) {
  const ConfigRequest cell = make_cell({});
  PdschPdu valid = make_pdu();
  valid.new_data = false;
  ASSERT_TRUE(is_sent(cell, valid));
  const std::vector<Change> changes = {
      {"QAM order", [](PdschPdu& p) { p.qam_order = 10; }},
      {"redundancy version", [](PdschPdu& p) { p.rv = 4; }},
      {"no layer", [](PdschPdu& p) { p.n_layers = 0; }},
      {"two layers", [](PdschPdu& p) { p.n_layers = 2; }},
      {"port 1001", [](PdschPdu& p) { p.dmrs_ports = 2; }},
      {"no port", [](PdschPdu& p) { p.dmrs_ports = 0; }},
      {"DM-RS type 2", [](PdschPdu& p) { p.dmrs_type = kDmrsType2; }},
      {"n_SCID", [](PdschPdu& p) { p.n_scid = 2; }},
      {"no CDM group", [](PdschPdu& p) { p.n_cdm_groups_no_data = 0; }},
      {"three CDM groups", [](PdschPdu& p) { p.n_cdm_groups_no_data = 3; }},
      {"n_ID", [](PdschPdu& p) { p.data_scrambling_id = 1024; }},
      {"no TBS_LBRM", [](PdschPdu& p) { p.tbs_lbrm_bytes = 0; }},
      {"power offset",
       [](PdschPdu& p) { p.power_offset_db = std::numeric_limits<float>::quiet_NaN(); }},
      {"infinite power",
       [](PdschPdu& p) { p.power_offset_db = std::numeric_limits<float>::infinity(); }},
      {"no power",
       [](PdschPdu& p) { p.power_offset_db = -std::numeric_limits<float>::infinity(); }},
      {"TBS_LBRM cuts information", [](PdschPdu& p) { p.tbs_lbrm_bytes = 100; }},
      {"scaling without DCI 1_0", [](PdschPdu& p) { p.tb_scaling = kTbScalingHalf; }},
      {"VRB context", [](PdschPdu& p) { p.vrb_context = 3; }},
      {"reference point", [](PdschPdu& p) { p.ref_point = kRefPointCoreset0; }},
      {"unknown reference point", [](PdschPdu& p) { p.ref_point = 2; }},
      {"allocation type", [](PdschPdu& p) { p.freq.type = 2; }},
      {"no RB", [](PdschPdu& p) { p.freq.n_vrb = 0; }},
      {"RBs behind the BWP", [](PdschPdu& p) { p.freq.start_vrb = 32; }},
      {"BWP behind the carrier", [](PdschPdu& p) { p.bwp_size = 52; }},
      {"empty bitmap", [](PdschPdu& p) { p.freq.type = kFreqAllocBitmap; }},
      {"bitmap beyond the BWP",
       [](PdschPdu& p) {
         p.freq.type = kFreqAllocBitmap;
         p.freq.vrb_bitmap = {0, 0xFF, 0xFF, 0xE0, 0, 0, 0x10};  // VRB 8 to 26 and 51
       }},
      {"interleaved bitmap",
       [](PdschPdu& p) {
         p.freq.type = kFreqAllocBitmap;
         p.freq.vrb_bitmap = {0xFF, 0xFF, 0xF0};
         p.vrb_interleaved = true;
       }},
      {"bundle size",
       [](PdschPdu& p) {
         p.vrb_interleaved = true;
         p.vrb_bundle_size = 3;
       }},
      {"no bundle size",
       [](PdschPdu& p) {
         p.vrb_interleaved = true;
         p.vrb_bundle_size = 0;
       }},
      {"no DM-RS", [](PdschPdu& p) { p.dmrs_symbol_mask = 0; }},
      {"DM-RS not in l_0",
       [](PdschPdu& p) {
         p.dmrs_symbol_mask = symbols({3, 11});
       }},
      {"DM-RS of a shorter PDSCH",
       [](PdschPdu& p) {
         p.dmrs_symbol_mask = symbols({2, 9});
       }},
      {"DM-RS behind the PDSCH", [](PdschPdu& p) { p.n_symbols = 10; }},
      {"begins behind l_0", [](PdschPdu& p) { p.start_symbol = 3, p.n_symbols = 11; }},
      {"longer than the slot", [](PdschPdu& p) { p.n_symbols = 14; }},
      {"two symbols",
       [](PdschPdu& p) { p.start_symbol = 1, p.n_symbols = 2, p.dmrs_symbol_mask = symbols({2}); }},
      {"CSI-RS on the DM-RS",
       [](PdschPdu& p) {
         p.reserved.push_back({29, 1, symbols({11}), 1});
       }},
      {"CSI-RS in the empty CDM group",
       [](PdschPdu& p) {
         p.reserved.push_back({10, 1, symbols({2}), 1 << 11});
       }},
      {"nothing left",
       [](PdschPdu& p) {
         p.reserved.push_back({0, 51, 0x37FA, 0xFFF});
       }},
  };
  for (const Change& change : changes) {
    PdschPdu pdu = valid;
    change.apply(pdu);
    EXPECT_FALSE(is_sent(cell, pdu)) << change.what;
  }

  // A carrier that begins at CRB 5: the BWP may not begin before it.
  const ConfigRequest shifted = make_cell({.offset_to_carrier = 5});
  valid.bwp_start_crb = 5;
  EXPECT_TRUE(is_sent(shifted, valid));
  valid.bwp_start_crb = 4;
  EXPECT_FALSE(is_sent(shifted, valid)) << "BWP before the carrier";
}

TEST(PdschRules, SizeAndBaseGraphOfANewTb) {
  const ConfigRequest cell = make_cell({});
  ASSERT_TRUE(is_sent(cell, make_pdu()));
  const std::vector<Change> changes = {
      {"TBS too small", [](PdschPdu& p) { p.tb_size_bytes -= 1; }},
      {"TBS too large", [](PdschPdu& p) { p.tb_size_bytes += 1; }},
      {"base graph", [](PdschPdu& p) { p.ldpc_base_graph = 2; }},
      {"no code rate", [](PdschPdu& p) { p.code_rate_x10240 = 0; }},
      {"another code rate", [](PdschPdu& p) { p.code_rate_x10240 = 6660; }},
  };
  for (const Change& change : changes) {
    PdschPdu pdu = make_pdu();
    change.apply(pdu);
    EXPECT_FALSE(is_sent(cell, pdu)) << change.what;
  }
}

// 20 PRBs with R = 1: N_info = 21120, n = 9, N'_info = 20992, C = 3, TBS = 24 * 876 - 24 = 21000.
// R = 10241/10240 gives N_info = 21122 and the same size, so only the rate can reject it.
TEST(PdschRules, CodeRateIsAtMost1) {
  PdschPdu pdu = make_pdu();
  pdu.tb_size_bytes = 21000 / 8;
  pdu.code_rate_x10240 = 10240;
  EXPECT_TRUE(is_sent(make_cell({}), pdu));
  pdu.code_rate_x10240 = 10241;
  EXPECT_EQ(expected_tb_bits(2640, pdu.code_rate_x10240, pdu.qam_order), 21000U);
  EXPECT_FALSE(is_sent(make_cell({}), pdu));
}

TEST(PdschRules, InvalidCommonPdus) {
  const ConfigRequest cell = make_cell({});
  const std::vector<Change> changes = {
      {"bitmap",
       [](PdschPdu& p) {
         p.freq.type = kFreqAllocBitmap;
         p.freq.vrb_bitmap = {0xFF, 0xFF, 0xFF};
       }},
      {"bundles of 4",
       [](PdschPdu& p) {
         p.vrb_interleaved = true;
         p.vrb_bundle_size = 4;
       }},
      {"RBs behind CORESET 0", [](PdschPdu& p) { p.freq.start_vrb = 25; }},
      {"CORESET 0 behind the BWP", [](PdschPdu& p) { p.coreset_start_prb = 28; }},
      {"pos1",
       [](PdschPdu& p) {
         p.dmrs_symbol_mask = symbols({2, 11});
       }},
      {"data next to the DM-RS", [](PdschPdu& p) { p.n_cdm_groups_no_data = 1; }},
      {"n_SCID", [](PdschPdu& p) { p.n_scid = 1; }},
  };
  for (const uint8_t context : {kVrbCss, kVrbType0Css}) {
    PdschPdu valid = make_common_pdu(context);
    ASSERT_TRUE(is_sent(cell, valid));
    valid.new_data = false;
    ASSERT_TRUE(is_sent(cell, valid));
    for (const Change& change : changes) {
      PdschPdu pdu = valid;
      change.apply(pdu);
      EXPECT_FALSE(is_sent(cell, pdu)) << change.what << ", context " << int{context};
    }
  }
  PdschPdu pdu = make_common_pdu(kVrbType0Css);
  pdu.ref_point = kRefPointCrb0;
  EXPECT_FALSE(is_sent(cell, pdu));
}

// System information and paging come with DCI 1_0 in a common search space and as QPSK; the type 0
// search space has nothing but the SI-RNTI. TS 38.213 10.1, TS 38.214 5.1.3.1.
TEST(PdschRules, RntiFitsTheSearchSpace) {
  const ConfigRequest cell = make_cell({});
  constexpr uint16_t kRaRnti = 276;
  const auto sent_with = [&cell](uint8_t context, uint16_t rnti, uint8_t qam_order) {
    PdschPdu pdu = make_common_pdu(context);
    pdu.new_data = false;
    pdu.rnti = rnti;
    pdu.qam_order = qam_order;
    return static_cast<bool>(is_sent(cell, pdu));
  };
  for (const uint16_t rnti : {test::kSiRnti, test::kPRnti, kRaRnti, test::kCRnti}) {
    const bool broadcast = rnti == test::kSiRnti || rnti == test::kPRnti;
    EXPECT_EQ(sent_with(kVrbType0Css, rnti, 2), rnti == test::kSiRnti) << rnti;
    EXPECT_TRUE(sent_with(kVrbCss, rnti, 2)) << rnti;
    EXPECT_EQ(sent_with(kVrbDedicated, rnti, 2), !broadcast) << rnti;
    for (const uint8_t qam_order : {uint8_t{4}, uint8_t{6}, uint8_t{8}}) {
      EXPECT_FALSE(sent_with(kVrbType0Css, rnti, qam_order)) << rnti;
      EXPECT_EQ(sent_with(kVrbCss, rnti, qam_order), !broadcast) << rnti;
    }
  }
}

TEST(PdschRules, TbHasToHaveTheSizeOfThePdu) {
  const ConfigRequest cell = make_cell({});
  const PdschPdu pdu = make_pdu();
  for (const uint32_t size : {0U, pdu.tb_size_bytes - 1, pdu.tb_size_bytes + 1}) {
    ResourceGrid grid = test::untouched_grid(51);
    EXPECT_FALSE(test::encode(cell, test::slot_of(1), pdu, test::make_tb(size), 0, grid));
    EXPECT_EQ(test::count_written(grid), 0U);
  }
}

// One encoder for all PDSCHs of a cell: neither the ones before nor a rejected one matter.
TEST(PdschRules, PdschsDoNotDependOnEachOther) {
  const std::optional<PdschEncoder> encoder = PdschEncoder::create(make_cell({}));
  ASSERT_TRUE(encoder);
  const PdschPdu first = make_pdu();
  PdschPdu around = first;
  around.reserved.push_back({0, 51, symbols({5, 9}), 0x111});
  PdschPdu invalid = around;
  invalid.reserved.push_back({0, 51, symbols({2}), 1});
  const std::vector<uint8_t> tb = test::make_tb(first.tb_size_bytes);
  ResourceGrid expected = test::untouched_grid(51);
  ASSERT_TRUE(encoder->encode(test::slot_of(1), first, tb, 0, expected));
  for (const PdschPdu& before : {first, around, invalid}) {
    ResourceGrid other = test::untouched_grid(51);
    EXPECT_EQ(encoder->encode(test::slot_of(2), before, tb, 0, other), before.reserved.size() < 2);
    ResourceGrid grid = test::untouched_grid(51);
    ASSERT_TRUE(encoder->encode(test::slot_of(1), first, tb, 0, grid));
    for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
      ASSERT_TRUE(std::ranges::equal(grid.symbol(0, l), expected.symbol(0, l)));
    }
  }
}

TEST(PdschRules, InvalidCells) {
  EXPECT_TRUE(PdschEncoder::create(make_cell({})));
  EXPECT_FALSE(PdschEncoder::create(make_cell({.dmrs_type_a_position = 4})));
  EXPECT_FALSE(PdschEncoder::create(make_cell({.dmrs_type_a_position = 1})));
  EXPECT_TRUE(PdschEncoder::create(make_cell({.ssb_crb = 31})));
  EXPECT_FALSE(PdschEncoder::create(make_cell({.ssb_crb = 32})));
  EXPECT_TRUE(PdschEncoder::create(make_cell({.n_rb = 106})));
  EXPECT_FALSE(PdschEncoder::create(make_cell({.n_rb = 107})));
}

// --- TB size ----------------------------------------------------------------------------------

// Only the first transmission has an MCS that gives the size (phy.md 2.3).
TEST(PdschRules, RetransmissionKeepsItsSize) {
  const ConfigRequest cell = make_cell({});
  PdschPdu pdu = make_pdu();
  pdu.freq.n_vrb = 15;
  EXPECT_FALSE(is_sent(cell, pdu));
  pdu.new_data = false;
  pdu.code_rate_x10240 = 0;
  EXPECT_TRUE(is_sent(cell, pdu));
  pdu.ldpc_base_graph = 2;
  EXPECT_TRUE(is_sent(cell, pdu));

  // But there must be such a code.
  pdu.ldpc_base_graph = 3;
  EXPECT_FALSE(is_sent(cell, pdu));
  pdu.ldpc_base_graph = 0;
  EXPECT_FALSE(is_sent(cell, pdu));
  pdu.ldpc_base_graph = 2;
  pdu.tb_size_bytes = 8000;  // 17 code blocks
  EXPECT_FALSE(is_sent(cell, pdu));
  pdu.tb_size_bytes = 0;
  EXPECT_FALSE(is_sent(cell, pdu));
}

// N'_RE = 168 - 6 = 162 counts as 156: N_info = 1560 * 8 * 948 / 1024 = 11553.75, n = 8, N'_info =
// 11520, C = 2, TBS = 16 * 722 - 24 = 11528. Without the limit it would be 12040.
TEST(PdschRules, ElementsPerPrbAreLimited) {
  PdschPdu pdu = make_pdu();
  pdu.code_rate_x10240 = 9480;
  pdu.dmrs_symbol_mask = symbols({2});
  pdu.n_cdm_groups_no_data = 1;
  pdu.freq.n_vrb = 10;
  pdu.start_symbol = 0;
  pdu.n_symbols = 14;
  pdu.tb_size_bytes = 11528 / 8;
  EXPECT_TRUE(is_sent(make_cell({}), pdu));
  pdu.tb_size_bytes = 12040 / 8;
  EXPECT_FALSE(is_sent(make_cell({}), pdu));
}

// The REs that are not available do not count, TS 38.214 5.1.3.2.
TEST(PdschRules, ReservedElementsDoNotChangeTheSize) {
  PdschPdu pdu = make_pdu();
  pdu.reserved.push_back({0, 51, symbols({5, 9}), 0x111});
  EXPECT_TRUE(is_sent(make_cell({}), pdu));
}

// The CSI-RS that the cell has (ran/rrc/cell): TRS in symbols 4 and 8 of two slots, and in symbol
// 12 of the first one row 2 for CQI next to the zero-power resource of row 4 that holds the CSI-IM.
// The PDSCH leaves out all of them; the zero-power one stays empty.
TEST(PdschRules, AroundTheCsiRsOfTheCell) {
  constexpr uint16_t kFirstSlot = 11;
  ConfigRequest cell = make_cell({});
  const auto add = [&cell](uint16_t slot, uint8_t type, uint8_t row, uint8_t l0,
                           uint16_t freq_bitmap) {
    cell.periodic_csi_rs.push_back({.pdu = {.start_crb = 0,
                                            .n_rb = 51,
                                            .type = type,
                                            .row = row,
                                            .freq_bitmap = freq_bitmap,
                                            .l0 = l0,
                                            .l1 = 0,
                                            .cdm_type = row == 4 ? kCdmFd2 : kCdmNone,
                                            .density = row == 1 ? kDensityThree : kDensityOne,
                                            .scrambling_id = 41,
                                            .power_offset_db = 0},
                                    .period_slots = 40,
                                    .offset_slots = slot});
  };
  for (const uint16_t slot : {kFirstSlot, static_cast<uint16_t>(kFirstSlot + 1)}) {
    add(slot, kCsiRsTracking, 1, 4, 1);
    add(slot, kCsiRsTracking, 1, 8, 1);
  }
  add(kFirstSlot, kCsiRsNonZeroPower, 2, 12, 1);
  add(kFirstSlot, kCsiRsZeroPower, 4, 12, 2);
  const std::optional<CsiRsGenerator> csi_rs = CsiRsGenerator::create(cell);
  ASSERT_TRUE(csi_rs);

  for (const uint8_t slot : {uint8_t{kFirstSlot}, uint8_t{kFirstSlot + 1}}) {
    PdschPdu pdu = make_pdu();
    pdu.new_data = false;
    pdu.freq.start_vrb = 0;
    pdu.freq.n_vrb = 51;
    pdu.reserved.push_back({0, 51, symbols({4}), 0x111});
    pdu.reserved.push_back({0, 51, symbols({8}), 0x111});
    if (slot == kFirstSlot) {
      pdu.reserved.push_back({0, 51, symbols({12}), 0x001});
      pdu.reserved.push_back({0, 51, symbols({12}), 0x0F0});
    }
    ResourceGrid data = test::untouched_grid(51);
    ASSERT_TRUE(
        test::encode(cell, test::slot_of(slot), pdu, test::make_tb(pdu.tb_size_bytes), 0, data));
    // Eleven data symbols less the REs above, and two DM-RS symbols with every second RE.
    const size_t per_rb = slot == kFirstSlot ? 132U - 3 - 3 - 1 - 4 : 132U - 3 - 3;
    EXPECT_EQ(test::count_written(data), 51 * (per_rb + size_t{12}));

    ResourceGrid signals = test::untouched_grid(51);
    csi_rs->write_periodic(test::slot_of(slot), signals);
    EXPECT_EQ(test::count_written(signals), 51U * (slot == kFirstSlot ? 7U : 6U));
    for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
      for (size_t k = 0; k < data.n_subcarriers(); ++k) {
        const bool has_data = data.symbol(0, l)[k] != kUntouched;
        const bool has_signal = signals.symbol(0, l)[k] != kUntouched;
        ASSERT_FALSE(has_data && has_signal) << l << " " << k;
        if (slot == kFirstSlot && l == 12 && k % 12 >= 4 && k % 12 < 8) {
          ASSERT_FALSE(has_data || has_signal) << k;
        }
      }
    }
  }
}

// N_info / 2 and / 4 of the common PDSCH: 304 and 144 bits (tb_size_test.cpp).
TEST(PdschRules, ScaledSizes) {
  const ConfigRequest cell = make_cell({});
  for (const uint16_t rnti : {test::kPRnti, uint16_t{276}}) {  // paging, RAR
    PdschPdu pdu = make_common_pdu(kVrbCss);
    pdu.rnti = rnti;
    pdu.tb_scaling = kTbScalingHalf;
    EXPECT_FALSE(is_sent(cell, pdu));
    pdu.tb_size_bytes = 304 / 8;
    EXPECT_TRUE(is_sent(cell, pdu));
    pdu.tb_scaling = kTbScalingQuarter;
    EXPECT_FALSE(is_sent(cell, pdu));
    pdu.tb_size_bytes = 144 / 8;
    EXPECT_TRUE(is_sent(cell, pdu));
    pdu.tb_scaling = 3;  // reserved
    EXPECT_FALSE(is_sent(cell, pdu));
  }
  for (const uint8_t context : {kVrbCss, kVrbType0Css}) {  // system information is not scaled
    PdschPdu pdu = make_common_pdu(context);
    pdu.rnti = test::kSiRnti;
    pdu.tb_scaling = kTbScalingHalf;
    pdu.tb_size_bytes = 304 / 8;
    EXPECT_FALSE(is_sent(cell, pdu));
  }
}

// TS 38.214 5.1.3.2: at most 2976 bits. 48 PRBs, N_RE = 5184: R = 293/1024 gives N_info = 2966.6,
// N'_info = 2944, TBS = 2976; R = 308/1024 gives 3118.5, 3104, TBS = 3104.
TEST(PdschRules, SystemInformationSize) {
  const ConfigRequest cell = make_cell({});
  PdschPdu pdu = make_common_pdu(kVrbType0Css);
  pdu.freq.n_vrb = 48;
  pdu.code_rate_x10240 = 2930;
  pdu.tb_size_bytes = 2976 / 8;
  EXPECT_TRUE(is_sent(cell, pdu));
  pdu.code_rate_x10240 = 3080;
  pdu.tb_size_bytes = 3104 / 8;
  EXPECT_FALSE(is_sent(cell, pdu));
  pdu.new_data = false;
  EXPECT_FALSE(is_sent(cell, pdu));
  pdu = make_common_pdu(kVrbCss);
  pdu.freq.n_vrb = 48;
  pdu.code_rate_x10240 = 3080;
  pdu.tb_size_bytes = 3104 / 8;
  EXPECT_TRUE(is_sent(cell, pdu));
}

// --- SS/PBCH block ----------------------------------------------------------------------------

constexpr uint8_t kBlock0 = 1, kBlock1 = 2;

// phy.md 2.3: with SS/PBCH block 0 in the slot, no PDSCH may have an RB that the block touches, for
// every user of the PDSCH and either value of rate_match_ssb.
TEST(PdschRules, NoPdschOnTheRbsOfBlock0) {
  constexpr uint32_t kSsbCrb = 17;
  for (const uint16_t offset_to_carrier : {uint16_t{0}, uint16_t{5}}) {
    for (const uint8_t k_ssb : {uint8_t{0}, uint8_t{2}, uint8_t{22}}) {
      for (const uint8_t position : {uint8_t{2}, uint8_t{3}}) {
        const ConfigRequest cell = make_cell({.offset_to_carrier = offset_to_carrier,
                                              .ssb_crb = kSsbCrb,
                                              .k_ssb = k_ssb,
                                              .dmrs_type_a_position = position});
        const uint32_t begin = kSsbCrb;
        const uint32_t end = kSsbCrb + (k_ssb == 0 ? 20 : 21);
        for (const uint8_t context : {kVrbDedicated, kVrbCss, kVrbType0Css}) {
          for (const bool interleaved : {false, true}) {
            size_t sent = 0;
            PdschPdu pdu = make_common_pdu(context);
            pdu.bwp_start_crb = offset_to_carrier;
            pdu.new_data = false;
            pdu.dmrs_symbol_mask = symbols({position, 7, 11});
            pdu.vrb_interleaved = interleaved;
            pdu.freq.n_vrb = 1;
            const uint32_t n_vrb = context == kVrbDedicated ? 51 : 48;
            const detail::VrbToPrb to_prb(pdu);
            for (uint32_t vrb = 0; vrb < n_vrb; ++vrb) {
              pdu.freq.start_vrb = static_cast<uint16_t>(vrb);
              const uint32_t crb = offset_to_carrier + to_prb(vrb);
              const bool touches = crb >= begin && crb < end;
              for (const bool rate_match_ssb : {false, true}) {
                pdu.rate_match_ssb = rate_match_ssb;
                EXPECT_EQ(static_cast<bool>(is_sent(cell, pdu, kBlock0)), !touches)
                    << "CRB " << crb << " context " << int{context};
                EXPECT_TRUE(is_sent(cell, pdu, 0));  // in the slots without it
              }
              sent += touches ? 0U : 1U;
            }
            EXPECT_GT(sent, 20U);
          }
        }
      }
    }
  }
}

// One RB of many is enough.
TEST(PdschRules, OneRbOnBlock0IsEnough) {
  const ConfigRequest cell = make_cell({.ssb_crb = 16, .k_ssb = 2});  // CRB 16 to 36
  PdschPdu pdu = make_pdu();
  pdu.new_data = false;
  pdu.freq.n_vrb = 16;
  pdu.freq.start_vrb = 0;
  EXPECT_TRUE(is_sent(cell, pdu, kBlock0));
  pdu.freq.start_vrb = 1;
  EXPECT_FALSE(is_sent(cell, pdu, kBlock0));
  pdu.freq.n_vrb = 14;
  pdu.freq.start_vrb = 37;
  EXPECT_TRUE(is_sent(cell, pdu, kBlock0));
  pdu.freq.n_vrb = 15;
  pdu.freq.start_vrb = 36;
  EXPECT_FALSE(is_sent(cell, pdu, kBlock0));
}

// Blocks with an odd index are in symbols 8 to 11, where a PDSCH need not have DM-RS.
TEST(PdschRules, PdschAroundBlock1) {
  const ConfigRequest cell = make_cell({.ssb_crb = 16, .k_ssb = 2});  // CRB 16 to 36
  PdschPdu pdu = make_pdu();
  pdu.new_data = false;
  pdu.freq.start_vrb = 0;
  pdu.freq.n_vrb = 51;
  pdu.dmrs_symbol_mask = symbols({2});
  ResourceGrid grid = test::untouched_grid(51);
  ASSERT_TRUE(
      test::encode(cell, test::slot_of(0), pdu, test::make_tb(pdu.tb_size_bytes), kBlock1, grid));
  for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
    for (size_t k = 0; k < grid.n_subcarriers(); ++k) {
      const bool block = l >= 8 && l < 12 && k >= 12 * size_t{16} && k < 12 * size_t{37};
      const bool used = l == 2 ? k % 2 == 0 : l >= 1 && !block;
      ASSERT_EQ(grid.symbol(0, l)[k] != kUntouched, used) << l << " " << k;
    }
  }

  pdu.rate_match_ssb = false;
  EXPECT_FALSE(is_sent(cell, pdu, kBlock1));
  pdu.rate_match_ssb = true;
  EXPECT_FALSE(is_sent(cell, pdu, kBlock0 | kBlock1));
  pdu.dmrs_symbol_mask = symbols({2, 11});
  EXPECT_FALSE(is_sent(cell, pdu, kBlock1));
  pdu.dmrs_symbol_mask = symbols({2, 7, 11});
  EXPECT_FALSE(is_sent(cell, pdu, kBlock1));
  // A PDSCH that ends before the block does not meet it.
  pdu.dmrs_symbol_mask = symbols({2, 7});
  pdu.start_symbol = 0;
  pdu.n_symbols = 8;
  pdu.rate_match_ssb = false;
  EXPECT_TRUE(is_sent(cell, pdu, kBlock1));
  pdu.n_symbols = 9;
  EXPECT_FALSE(is_sent(cell, pdu, kBlock1));
}

// --- Random PDUs ------------------------------------------------------------------------------

struct Element {
  uint32_t symbol, subcarrier;
  auto operator<=>(const Element&) const = default;
};

// The PRBs of the BWP in the order of the VRBs that are assigned to the PDSCH, with the bundles of
// TS 38.211 7.3.1.6 as lists. Empty: a VRB does not exist.
std::vector<uint32_t> prbs_of(const PdschPdu& pdu) {
  const bool dedicated = pdu.vrb_context == kVrbDedicated;
  const uint32_t first = dedicated ? 0 : pdu.coreset_start_prb;
  const uint32_t size = dedicated ? pdu.bwp_size : pdu.n_bwp_init_rb;
  std::vector<uint32_t> prb_of_vrb;
  if (!pdu.vrb_interleaved) {
    for (uint32_t n = 0; n < size; ++n) {
      prb_of_vrb.push_back(first + n);
    }
  } else {
    // Physical bundles; the virtual ones have the same sizes.
    std::vector<std::vector<uint32_t>> bundles;
    for (uint32_t n = 0; n < size; ++n) {
      const uint32_t grid_position =
          pdu.vrb_context == kVrbType0Css ? n : pdu.bwp_start_crb + first + n;
      if (n == 0 || grid_position % pdu.vrb_bundle_size == 0) {
        bundles.emplace_back();
      }
      bundles.back().push_back(first + n);
    }
    std::vector<size_t> f;
    const size_t columns = bundles.size() / 2;
    for (size_t c = 0; c < columns; ++c) {
      for (size_t r = 0; r < 2; ++r) {
        f.push_back(r * columns + c);  // of virtual bundle c * 2 + r
      }
    }
    if (bundles.size() % 2 != 0) {
      f.push_back(bundles.size() - 1);
    }
    for (const size_t bundle : f) {
      prb_of_vrb.insert(prb_of_vrb.end(), bundles[bundle].begin(), bundles[bundle].end());
    }
  }

  std::vector<uint32_t> prbs;
  if (pdu.freq.type == kFreqAllocRange) {
    for (uint32_t n = 0; n < pdu.freq.n_vrb; ++n) {
      if (pdu.freq.start_vrb + n >= prb_of_vrb.size()) {
        return {};
      }
      prbs.push_back(prb_of_vrb[pdu.freq.start_vrb + n]);
    }
  } else {
    for (uint32_t n = 0; n < size; ++n) {
      if ((pdu.freq.vrb_bitmap[n / 8] & 0x80U >> n % 8) != 0) {
        prbs.push_back(prb_of_vrb[n]);
      }
    }
  }
  return prbs;
}

struct Reference {
  std::vector<Element> data;                       // in the order of d(i)
  std::vector<std::pair<Element, uint32_t>> dmrs;  // with m of r(m)
};

// Empty lists: an element that the PDSCH needs is not available.
Reference elements_of(const PdschPdu& pdu, const test::CellOptions& cell, uint8_t ssb_blocks) {
  std::set<Element> closed;
  for (const ReservedRe& reserved : pdu.reserved) {
    for (uint32_t rb = 0; rb < reserved.n_rb; ++rb) {
      for (uint32_t l = 0; l < 14; ++l) {
        for (uint32_t k = 0; k < 12; ++k) {
          if ((reserved.symbol_mask >> l & 1) != 0 && (reserved.re_mask >> k & 1) != 0 &&
              reserved.start_crb + rb >= cell.offset_to_carrier) {
            closed.insert({l, 12 * (reserved.start_crb + rb - cell.offset_to_carrier) + k});
          }
        }
      }
    }
  }
  std::set<Element> ssb;
  for (uint32_t block = 0; block < 8; ++block) {
    if ((ssb_blocks >> block & 1) != 0) {
      const uint32_t first_symbol = block % 2 == 0 ? 2 : 8;
      for (uint32_t i = 0; i < 4; ++i) {
        // 240 subcarriers from k_SSB on; every RB with one of them is lost.
        for (uint32_t k = 0; k < 240; ++k) {
          const uint32_t rb = (k + cell.k_ssb / 2U) / 12 + cell.ssb_crb - cell.offset_to_carrier;
          for (uint32_t in_rb = 0; in_rb < 12; ++in_rb) {
            ssb.insert({first_symbol + i, 12 * rb + in_rb});
          }
        }
      }
    }
  }

  Reference result;
  const std::vector<uint32_t> prbs = prbs_of(pdu);
  const uint32_t reference_crb =
      pdu.ref_point == kRefPointCoreset0 ? pdu.bwp_start_crb + pdu.coreset_start_prb : 0U;
  for (uint32_t l = pdu.start_symbol; l < uint32_t{pdu.start_symbol} + pdu.n_symbols; ++l) {
    const bool is_dmrs = (pdu.dmrs_symbol_mask >> l & 1) != 0;
    for (const uint32_t prb : prbs) {
      const uint32_t crb = pdu.bwp_start_crb + prb;
      for (uint32_t k = 0; k < 12; ++k) {
        const Element element{l, 12 * (crb - cell.offset_to_carrier) + k};
        const bool is_free = !closed.contains(element) && !ssb.contains(element);
        if (ssb.contains(element) && !pdu.rate_match_ssb) {
          return {};
        }
        if (is_dmrs && (k % 2 == 0 || pdu.n_cdm_groups_no_data == 2)) {
          if (!is_free) {
            return {};
          }
          if (k % 2 == 0) {
            result.dmrs.push_back({element, 6 * (crb - reference_crb) + k / 2});
          }
        } else if (is_free) {
          result.data.push_back(element);
        }
      }
    }
  }
  return result;
}

// The coded bits, by the chain that the tests of ldpc/ compare with other implementations, then
// scrambled bit by bit.
std::vector<uint8_t> coded_bits(const PdschPdu& pdu, const std::vector<uint8_t>& tb,
                                uint32_t n_re) {
  const uint32_t g_bits = n_re * pdu.qam_order;
  const LdpcSegmentation s =
      segment(pdu.ldpc_base_graph, pdu.tb_size_bytes, pdu.tbs_lbrm_bytes).value();
  const LdpcRateMatching rm = rate_matching(s, pdu.rv, pdu.qam_order);
  const uint32_t tb_crc = crc(tb_crc_type(s.tb_bits), tb.data(), s.tb_bits);
  std::vector<uint8_t> g((g_bits + 7) / 8);
  size_t at = 0;
  for (uint32_t r = 0; r < s.n_blocks; ++r) {
    const uint32_t e = rate_matched_bits(g_bits, pdu.qam_order, s.n_blocks, r);
    LdpcInfoBits c{};
    LdpcCodedBits d{};
    code_block(s, tb.data(), tb_crc, r, c);
    encode(s.base_graph, s.lifting_size, ~uint64_t{0} >> (s.base_graph == 1 ? 18 : 22), c, d);
    rate_match(rm, d, e, g.data(), at);
    at += e;
  }
  const std::vector<uint8_t> sequence =
      gold_reference(uint32_t{pdu.rnti} * 32768 + pdu.data_scrambling_id, 0, g_bits);
  for (size_t i = 0; i < g_bits; ++i) {
    g[i / 8] = static_cast<uint8_t>(g[i / 8] ^ sequence[i] << (7 - i % 8));
  }
  return g;
}

class RandomPdsch {
 public:
  explicit RandomPdsch(uint64_t seed) : random_(seed) {}

  uint32_t draw(uint32_t from, uint32_t to) {
    return from + static_cast<uint32_t>(random_() % (to - from + 1));
  }
  bool chance(uint32_t percent) { return draw(1, 100) <= percent; }

  void draw_all() {
    cell.offset_to_carrier = static_cast<uint16_t>(chance(50) ? 0 : draw(1, 9));
    cell.n_rb = chance(50) ? 51 : 106;
    cell.ssb_crb = static_cast<uint16_t>(cell.offset_to_carrier + draw(0, cell.n_rb - 21U));
    cell.k_ssb = static_cast<uint8_t>(2 * draw(0, 11));
    cell.dmrs_type_a_position = static_cast<uint8_t>(draw(2, 3));
    slot = draw(0, 19);
    ssb_blocks = chance(60) ? uint8_t{0} : static_cast<uint8_t>(draw(1, 3));

    pdu = PdschPdu{};
    pdu.rnti = static_cast<uint16_t>(draw(1, 0xFFF2));
    pdu.bwp_start_crb = static_cast<uint16_t>(cell.offset_to_carrier + draw(0, 5));
    pdu.bwp_size = static_cast<uint16_t>(cell.offset_to_carrier + cell.n_rb - pdu.bwp_start_crb);
    pdu.qam_order = static_cast<uint8_t>(2 * draw(1, 4));
    pdu.rv = static_cast<uint8_t>(draw(0, 3));
    pdu.data_scrambling_id = static_cast<uint16_t>(draw(0, 1023));
    pdu.dmrs_scrambling_id = static_cast<uint16_t>(draw(0, 65535));
    pdu.n_layers = 1;
    pdu.dmrs_type = kDmrsType1;
    pdu.dmrs_ports = 1;
    pdu.n_scid = static_cast<uint8_t>(draw(0, 1));
    pdu.power_offset_db = static_cast<float>(draw(0, 12)) - 6;
    pdu.rate_match_ssb = chance(80);

    draw_rbs();
    const bool common = pdu.vrb_context != kVrbDedicated;
    if (common) {
      pdu.n_scid = 0;
      if (pdu.vrb_context == kVrbType0Css || chance(30)) {
        pdu.rnti = pdu.vrb_context == kVrbType0Css || chance(50) ? test::kSiRnti : test::kPRnti;
        pdu.qam_order = 2;
      }
    }
    pdu.start_symbol = static_cast<uint8_t>(draw(0, cell.dmrs_type_a_position));
    const uint32_t end = draw(std::max(5U, pdu.start_symbol + 3U), 14);
    pdu.n_symbols = static_cast<uint8_t>(end - pdu.start_symbol);
    pdu.n_cdm_groups_no_data = common ? uint8_t{2} : static_cast<uint8_t>(draw(1, 2));
    pdu.dmrs_symbol_mask =
        detail::dmrs_symbols(cell.dmrs_type_a_position,
                             common ? 2 : draw(0, cell.dmrs_type_a_position == 2 ? 3 : 2), end);
    for (uint32_t i = chance(50) ? 0 : draw(1, kMaxReserved); i != 0; --i) {
      draw_reserved();
    }

    // Any TB size of the standard.
    uint32_t bits = 0;
    do {
      bits = expected_tb_bits(draw(20, 13992), draw(300, 9480), 2);
    } while (pdu.rnti == test::kSiRnti && bits > 2976);
    pdu.tb_size_bytes = bits / 8;
    pdu.ldpc_base_graph = static_cast<uint8_t>(bits <= 3824 ? 2 : draw(1, 2));
    pdu.tbs_lbrm_bytes = chance(50) ? 122976 / 8 : 57376 / 8;
  }

  test::CellOptions cell;
  uint32_t slot = 0;
  uint8_t ssb_blocks = 0;
  PdschPdu pdu{};

 private:
  void draw_rbs() {
    pdu.vrb_context = static_cast<uint8_t>(chance(50) ? kVrbDedicated : draw(1, 2));
    pdu.ref_point = pdu.vrb_context == kVrbType0Css ? kRefPointCoreset0 : kRefPointCrb0;
    pdu.vrb_interleaved = chance(50);
    pdu.vrb_bundle_size = 2;
    uint32_t size = pdu.bwp_size;
    if (pdu.vrb_context == kVrbDedicated) {
      pdu.vrb_bundle_size = static_cast<uint8_t>(2 * draw(1, 2));
      if (!pdu.vrb_interleaved && chance(50)) {
        pdu.freq.type = kFreqAllocBitmap;
        const uint32_t used = draw(5, 100);
        for (uint32_t vrb = 0; vrb < size; ++vrb) {
          if (chance(used)) {
            pdu.freq.vrb_bitmap[vrb / 8] =
                static_cast<uint8_t>(pdu.freq.vrb_bitmap[vrb / 8] | 0x80U >> vrb % 8);
          }
        }
        return;
      }
    } else {
      size = pdu.bwp_size >= 48 && chance(50) ? 48 : 24;
      pdu.n_bwp_init_rb = static_cast<uint16_t>(size);
      pdu.coreset_start_prb = static_cast<uint16_t>(draw(0, pdu.bwp_size - size));
    }
    pdu.freq.type = kFreqAllocRange;
    pdu.freq.start_vrb = static_cast<uint16_t>(draw(0, size - 1));
    pdu.freq.n_vrb = static_cast<uint16_t>(draw(1, size - pdu.freq.start_vrb));
  }

  void draw_reserved() {
    // Mostly outside of the DM-RS, or hardly any PDSCH would be left.
    const auto mask = static_cast<uint16_t>(draw(1, 0x3FFF) & draw(1, 0x3FFF));
    pdu.reserved.push_back(
        {.start_crb = static_cast<uint16_t>(draw(0, 110)),
         .n_rb = static_cast<uint16_t>(draw(1, 110)),
         .symbol_mask = chance(90) ? static_cast<uint16_t>(mask & ~pdu.dmrs_symbol_mask) : mask,
         .re_mask = static_cast<uint16_t>(chance(20) ? 0xFFF : draw(1, 0xFFF))});
  }

  std::mt19937_64 random_;
};

class RandomPdsches : public testing::TestWithParam<uint64_t> {};

TEST_P(RandomPdsches, AreAsTheStandardSays) {
  RandomPdsch random(GetParam());
  size_t sent = 0;
  size_t rejected = 0;
  std::array<size_t, 3> by_context{};
  for (int i = 0; i < 150; ++i) {
    random.draw_all();
    const PdschPdu& pdu = random.pdu;
    SCOPED_TRACE("PDU " + std::to_string(i));
    const std::vector<uint8_t> tb = test::make_tb(pdu.tb_size_bytes, static_cast<uint32_t>(i));
    const Reference reference = elements_of(pdu, random.cell, random.ssb_blocks);
    const auto segmentation = segment(pdu.ldpc_base_graph, pdu.tb_size_bytes, pdu.tbs_lbrm_bytes);
    const bool valid =
        !reference.dmrs.empty() && segmentation && reference.data.size() >= segmentation->n_blocks;

    ResourceGrid grid = test::untouched_grid(random.cell.n_rb);
    ASSERT_EQ(test::encode(make_cell(random.cell), test::slot_of(random.slot), pdu, tb,
                           random.ssb_blocks, grid),
              valid);
    ++(valid ? sent : rejected);
    if (!valid) {
      ASSERT_EQ(test::count_written(grid), 0U);
      continue;
    }
    ++by_context.at(pdu.vrb_context);

    ResourceGrid expected = test::untouched_grid(random.cell.n_rb);
    const float amplitude = std::pow(10.0F, pdu.power_offset_db / 20);
    const auto n_re = static_cast<uint32_t>(reference.data.size());
    const std::vector<uint8_t> bits = coded_bits(pdu, tb, n_re);
    for (size_t n = 0; n < n_re; ++n) {
      const Element& element = reference.data[n];
      map(pdu.qam_order, bits.data(), n, amplitude,
          expected.symbol(0, element.symbol).subspan(element.subcarrier, 1));
    }
    const double dmrs_amplitude = static_cast<double>(amplitude) *
                                  (pdu.n_cdm_groups_no_data == 2 ? std::pow(10.0, 0.15) : 1.0) /
                                  std::sqrt(2.0);
    uint32_t sequence_symbol = 14;
    std::vector<uint8_t> sequence;
    for (const auto& [element, m] : reference.dmrs) {
      if (element.symbol != sequence_symbol) {
        sequence_symbol = element.symbol;
        const uint64_t id = pdu.dmrs_scrambling_id;
        const uint64_t c_init =
            (((uint64_t{14} * random.slot + element.symbol + 1) * (2 * id + 1) << 17) + 2 * id +
             pdu.n_scid) %
            (uint64_t{1} << 31);
        sequence = gold_reference(static_cast<uint32_t>(c_init), 0, size_t{12} * 130);
      }
      expected.symbol(0, element.symbol)[element.subcarrier] = {
          static_cast<float>(dmrs_amplitude * (1 - 2 * sequence.at(size_t{2} * m))),
          static_cast<float>(dmrs_amplitude * (1 - 2 * sequence.at(size_t{2} * m + 1)))};
    }
    double error = 0;
    for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
      for (size_t k = 0; k < grid.n_subcarriers(); ++k) {
        error = std::max(
            error, static_cast<double>(std::abs(grid.symbol(0, l)[k] - expected.symbol(0, l)[k])));
      }
    }
    ASSERT_LT(error, 1e-5);
  }
  EXPECT_GT(sent, 50U);
  EXPECT_GT(rejected, 15U);
  EXPECT_GT(*std::ranges::min_element(by_context), 8U);
}

INSTANTIATE_TEST_SUITE_P(Seeds, RandomPdsches, testing::Range(uint64_t{1}, uint64_t{7}));

}  // namespace
}  // namespace gstack::phy
