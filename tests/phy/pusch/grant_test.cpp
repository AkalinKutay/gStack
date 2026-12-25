// What make_pusch_grant() derives from a PuschPdu, and which PDUs it refuses: every field alone
// (phy.md 2.3, 6.3), and all positions of the DM-RS.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include "common/rt/guard.h"
#include "phy/api/messages.h"
#include "phy/uplink/pusch_grant.h"
#include "tests/phy/pusch/pusch_pdus.h"
#include "tests/phy/pusch/pusch_vectors.h"

namespace gstack::phy {
namespace {

using test::kCell;
using test::make_pdu;
using test::mask;

bool is_valid(const PuschCell& cell, const PuschPdu& pdu) {
  PuschGrant grant;
  const rt::RtScope scope;
  return make_pusch_grant(cell, 8, pdu, grant);
}
bool is_valid(const PuschPdu& pdu) { return is_valid(kCell, pdu); }

TEST(PuschGrant, AllVectors) {
  size_t cases = 0;
  for (const test::PuschVector& v : test::read_pusch_vectors()) {
    SCOPED_TRACE(v.name);
    PuschGrant grant;
    ASSERT_TRUE(make_pusch_grant(v.cell, v.slot, v.pdu, grant));
    EXPECT_EQ(grant.segmentation.n_blocks, v.code_blocks);
    EXPECT_EQ(grant.segmentation.lifting_size, v.lifting_size);
    EXPECT_EQ(grant.g_bits, v.n_ul_sch_bits);
    EXPECT_EQ(grant.uci.n_harq, v.q_harq);
    EXPECT_EQ(grant.uci.n_csi1, v.q_csi1);
    EXPECT_EQ(grant.uci.n_csi2, v.q_csi2);
    if (v.pdu.uci.harq_bits + v.pdu.uci.csi1_bits != 0) {
      EXPECT_EQ(grant.uci.n_reserved, v.q_harq_reserved);
    }
    const auto with_data = static_cast<uint32_t>(
        std::count_if(v.owner.begin(), v.owner.end(), [](uint8_t owner) { return owner > 1; }));
    EXPECT_EQ(grant.n_re_total, with_data);
    ++cases;
  }
  EXPECT_GT(cases, 60U);
}

struct Change {
  const char* what;
  std::function<void(PuschPdu&)> apply;
};

// Of a retransmission, so that the size is not what refuses them.
TEST(PuschGrant, InvalidFields) {
  PuschPdu valid = make_pdu({});
  valid.new_data = false;
  ASSERT_TRUE(is_valid(valid));
  const std::vector<Change> changes = {
      {"QAM order 0", [](PuschPdu& p) { p.qam_order = 0; }},
      {"QAM order 3", [](PuschPdu& p) { p.qam_order = 3; }},
      {"QAM order 10", [](PuschPdu& p) { p.qam_order = 10; }},
      {"redundancy version", [](PuschPdu& p) { p.rv = 4; }},
      {"HARQ process", [](PuschPdu& p) { p.harq_id = 16; }},
      {"n_ID", [](PuschPdu& p) { p.data_scrambling_id = 1024; }},
      {"DM-RS type 2", [](PuschPdu& p) { p.dmrs_type = kDmrsType2; }},
      {"n_SCID", [](PuschPdu& p) { p.n_scid = 2; }},
      {"no CDM group", [](PuschPdu& p) { p.n_cdm_groups_no_data = 0; }},
      {"three CDM groups", [](PuschPdu& p) { p.n_cdm_groups_no_data = 3; }},
      {"no port", [](PuschPdu& p) { p.dmrs_ports = 0; }},
      {"two ports", [](PuschPdu& p) { p.dmrs_ports = 3; }},
      {"port 4", [](PuschPdu& p) { p.dmrs_ports = 16; }},
      {"port 2 on data", [](PuschPdu& p) { p.n_cdm_groups_no_data = 1, p.dmrs_ports = 4; }},
      {"allocation type", [](PuschPdu& p) { p.freq.type = 2; }},
      {"no RB", [](PuschPdu& p) { p.freq.n_vrb = 0; }},
      {"RBs behind the BWP", [](PuschPdu& p) { p.freq.start_vrb = 42; }},
      {"wrapped RBs", [](PuschPdu& p) { p.freq.start_vrb = 65535; }},
      {"BWP before the carrier", [](PuschPdu& p) { p.bwp_start_crb = 4; }},
      {"BWP behind the carrier", [](PuschPdu& p) { p.bwp_size = 52; }},
      {"empty bitmap", [](PuschPdu& p) { p.freq.type = kFreqAllocBitmap; }},
      {"bitmap beyond the BWP",
       [](PuschPdu& p) {
         p.freq.type = kFreqAllocBitmap;
         p.freq.vrb_bitmap = {0, 0xFF, 0, 0, 0, 0, 0x10};  // VRB 51
       }},
      {"bitmap with hopping",
       [](PuschPdu& p) {
         p.freq.type = kFreqAllocBitmap;
         p.freq.vrb_bitmap = {0xFF};
         p.freq_hopping = true;
         p.dmrs_symbol_mask = mask({2, 6, 7, 11});
       }},
      {"second hop behind the BWP",
       [](PuschPdu& p) {
         p.freq_hopping = true;
         p.dmrs_symbol_mask = mask({2, 6, 7, 11});
         p.second_hop_prb = 42;
       }},
      {"no symbol", [](PuschPdu& p) { p.n_symbols = 0; }},
      {"behind the slot", [](PuschPdu& p) { p.start_symbol = 1; }},
      {"far behind the slot", [](PuschPdu& p) { p.start_symbol = 250; }},
      {"no DM-RS", [](PuschPdu& p) { p.dmrs_symbol_mask = 0; }},
      {"base graph 0", [](PuschPdu& p) { p.ldpc_base_graph = 0; }},
      {"base graph 3", [](PuschPdu& p) { p.ldpc_base_graph = 3; }},
      {"no TB", [](PuschPdu& p) { p.tb_size_bytes = 0; }},
      {"huge TB", [](PuschPdu& p) { p.tb_size_bytes = 0xFFFFFFFF; }},
      {"TBS_LBRM cuts information", [](PuschPdu& p) { p.tbs_lbrm_bytes = 100; }},
      {"alpha", [](PuschPdu& p) { p.uci = {1, 0, 0, 9, 0, 0, 4}; }},
      {"beta of the HARQ-ACK", [](PuschPdu& p) { p.uci = {1, 0, 0, 21, 0, 0, 3}; }},
      {"beta of the HARQ-ACK that is not there",
       [](PuschPdu& p) { p.uci = {0, 4, 0, 21, 6, 0, 3}; }},
      {"beta of CSI part 1", [](PuschPdu& p) { p.uci = {0, 4, 0, 9, 19, 0, 3}; }},
      {"beta of CSI part 2", [](PuschPdu& p) { p.uci = {0, 4, 4, 9, 6, 19, 3}; }},
      {"CSI part 2 alone", [](PuschPdu& p) { p.uci = {0, 0, 4, 9, 6, 6, 3}; }},
      {"more UCI than a UciEntry holds", [](PuschPdu& p) { p.uci = {200, 57, 0, 9, 6, 6, 3}; }},
      {"UCI bits that wrap", [](PuschPdu& p) { p.uci = {65535, 1, 0, 9, 6, 6, 3}; }},
  };
  for (const Change& change : changes) {
    PuschPdu pdu = valid;
    change.apply(pdu);
    EXPECT_FALSE(is_valid(pdu)) << change.what;
  }
  // Unused indices do not matter.
  valid.uci = {0, 0, 0, 255, 255, 255, 255};
  EXPECT_TRUE(is_valid(valid));
  valid.uci = {3, 0, 0, 9, 255, 255, 3};
  EXPECT_TRUE(is_valid(valid));
}

// phy.md 2.3: a new TB has the size that L1 calculates; of a retransmission only L2 knows the MCS.
TEST(PuschGrant, SizeOfANewTb) {
  const PuschPdu valid = make_pdu({});
  ASSERT_TRUE(is_valid(valid));
  const std::vector<Change> changes = {
      {"smaller", [](PuschPdu& p) { p.tb_size_bytes -= 1; }},
      {"larger", [](PuschPdu& p) { p.tb_size_bytes += 1; }},
      {"base graph", [](PuschPdu& p) { p.ldpc_base_graph = 3 - p.ldpc_base_graph; }},
      {"no code rate", [](PuschPdu& p) { p.code_rate_x10240 = 0; }},
      {"code rate above 1", [](PuschPdu& p) { p.code_rate_x10240 = 10241; }},
      {"another MCS", [](PuschPdu& p) { p.code_rate_x10240 = 4340; }},
      {"another number of RBs", [](PuschPdu& p) { p.freq.n_vrb = 11; }},
  };
  for (const Change& change : changes) {
    PuschPdu pdu = valid;
    change.apply(pdu);
    EXPECT_FALSE(is_valid(pdu)) << change.what;
  }
  PuschPdu again = valid;
  again.new_data = false;
  again.code_rate_x10240 = 0;  // MCS 28 to 31 have none
  EXPECT_TRUE(is_valid(again));
}

// TS 38.214 V17.16.0 6.1.4.2 counts at most 156 elements per resource block. One DM-RS symbol with
// data beside it leaves 13 * 12 + 6 = 162. 10 blocks, 16QAM, R = 4900/10240: N_info = 1560 * 1.914
// = 2985.9, n = 5, N'_info = 32 * 93 = 2976, which is a size of Table 5.1.3.2-1. 1620 elements
// would give 32 * 96 = 3072 and the size 3104.
TEST(PuschGrant, SizeCounts156ElementsPerResourceBlock) {
  PuschPdu pdu = make_pdu({.dmrs_symbol_mask = mask({2}), .n_cdm_groups_no_data = 1});
  pdu.ldpc_base_graph = 2;
  pdu.tb_size_bytes = 2976 / 8;
  EXPECT_TRUE(is_valid(pdu));
  pdu.tb_size_bytes = 3104 / 8;
  EXPECT_FALSE(is_valid(pdu));
}

// The decoder writes whole bytes per code block (phy.md 4.1), and only L2 vouches for the size of a
// retransmission. Base graph 1 takes up to 8448 bits with their CRC in one code block.
TEST(PuschGrant, CodeBlocksOfWholeBytes) {
  PuschPdu pdu = make_pdu({.n_rb = 51, .qam_order = 6, .code_rate_x10240 = 7720});
  pdu.new_data = false;
  pdu.ldpc_base_graph = 1;
  pdu.tb_size_bytes = 1053;  // 8448 bits
  PuschGrant grant;
  ASSERT_TRUE(make_pusch_grant(kCell, 8, pdu, grant));
  EXPECT_EQ(grant.segmentation.n_blocks, 1);
  pdu.tb_size_bytes = 1057;  // 8480 bits: two code blocks of 4240
  ASSERT_TRUE(make_pusch_grant(kCell, 8, pdu, grant));
  EXPECT_EQ(grant.segmentation.n_blocks, 2);
  EXPECT_EQ(grant.segmentation.out_bits, 4240);
  pdu.tb_size_bytes = 1058;  // 8488 bits: 4244
  EXPECT_FALSE(is_valid(pdu));
}

// No element is left for a code block, or for the UCI.
TEST(PuschGrant, TooFewElements) {
  PuschPdu pdu = make_pdu({.n_rb = 1, .n_symbols = 4, .dmrs_symbol_mask = mask({2})});
  pdu.new_data = false;
  pdu.ldpc_base_graph = 1;
  pdu.tb_size_bytes = 14 * 8424 / 8 - 3;  // 14 code blocks on 36 elements
  EXPECT_TRUE(is_valid(pdu));
  pdu.uci = {2, 0, 0, 15, 0, 0, 3};  // HARQ-ACK only overwrites
  EXPECT_TRUE(is_valid(pdu));
  pdu.uci = {};
  pdu.n_symbols = 2;  // 12 elements beside the DM-RS symbol
  pdu.dmrs_symbol_mask = mask({0});
  EXPECT_FALSE(is_valid(pdu));

  pdu = make_pdu({.n_rb = 1});
  pdu.uci = {11, 0, 0, 15, 0, 0, 3};  // beta = 126 takes all behind the DM-RS
  EXPECT_TRUE(is_valid(pdu));
  pdu.uci = {11, 11, 0, 15, 18, 0, 3};  // and CSI the two symbols before
  EXPECT_FALSE(is_valid(pdu));
  // TS 38.212 V17.13.0 5.3.1: K + n_PC <= E. 12 bits and 6 of the CRC need 21 coded bits.
  pdu = make_pdu({.n_rb = 51, .qam_order = 2, .code_rate_x10240 = 9000});
  pdu.uci = {12, 0, 0, 20, 0, 0, 3};
  EXPECT_FALSE(is_valid(pdu));
}

// The last code blocks get more bits than the first ones, TS 38.212 V17.13.0 5.4.2.1, here one
// modulation symbol, and that one alone reaches another row of the base graph. With RV 0 and
// Z_c = 288, the bits of a block and its 160 filler bits fill 20 columns of information, then a
// column for each row: (7616 + 160) / 288 = 27, (7624 + 160) / 288 > 27.
TEST(PuschGrant, RowsOfTheLongestCodeBlock) {
  PuschPdu pdu = make_pdu({.n_rb = 20, .qam_order = 8, .code_rate_x10240 = 8220});
  pdu.uci.harq_bits = 11;
  PuschGrant grant;
  ASSERT_TRUE(make_pusch_grant(kCell, 8, pdu, grant));
  ASSERT_EQ(grant.segmentation.n_blocks, 3);
  ASSERT_EQ(grant.segmentation.base_graph, 1);
  ASSERT_EQ(grant.segmentation.lifting_size, 288);
  ASSERT_EQ(grant.segmentation.filler_bits, 160);
  ASSERT_EQ(grant.coded_bits(0), 7616U);
  ASSERT_EQ(grant.coded_bits(2), 7624U);
  EXPECT_EQ(grant.rows, (1U << 8) - 1);
}

// 1 resource block with hopping has 3 symbols behind the DM-RS of the first hop, 36 elements. With
// beta = 126, step 1 of TS 38.212 V17.13.0 6.2.7 reserves 48 for that hop and goes on in the second
// one, where it chooses elements that the second hop reserves as well: step 5 then runs out of
// them.
TEST(PuschGrant, ReservedElementsStayInTheirHop) {
  PuschPdu pdu = make_pdu({.n_rb = 1,
                           .qam_order = 2,
                           .code_rate_x10240 = 1200,
                           .dmrs_symbol_mask = mask({2, 6, 7, 11})});
  pdu.new_data = false;
  pdu.freq_hopping = true;
  pdu.second_hop_prb = 30;
  ASSERT_TRUE(is_valid(pdu));
  pdu.uci = {2, 0, 0, 11, 0, 0, 3};
  PuschGrant grant;
  ASSERT_TRUE(make_pusch_grant(kCell, 8, pdu, grant));
  EXPECT_LE(grant.uci.n_reserved, 72);
  for (const PuschUci& uci : {PuschUci{2, 0, 0, 15, 0, 0, 3}, PuschUci{1, 0, 0, 15, 0, 0, 3},
                              PuschUci{0, 4, 0, 15, 6, 0, 3}, PuschUci{2, 4, 4, 15, 6, 6, 3}}) {
    pdu.uci = uci;
    EXPECT_FALSE(is_valid(pdu)) << uci.harq_bits << " " << uci.csi1_bits;
  }
}

// TS 38.211 V17.11.0 Tables 6.4.1.1.3-3 and 6.4.1.1.3-6, copied by hand: of all masks, only these
// are DM-RS positions.
TEST(PuschGrant, DmrsPositions) {
  using Masks = std::set<uint16_t>;
  const auto accepted = [](uint8_t type_a, uint8_t start, uint8_t length, bool hopping) {
    PuschCell cell = kCell;
    cell.dmrs_type_a_position = type_a;
    // Data beside the DM-RS: with two CDM groups, a PUSCH of DM-RS alone would carry nothing.
    PuschPdu pdu =
        make_pdu({.start_symbol = start, .n_symbols = length, .n_cdm_groups_no_data = 1});
    pdu.new_data = false;
    pdu.freq_hopping = hopping;
    Masks masks;
    for (uint32_t m = 0; m < 1U << 14; ++m) {
      pdu.dmrs_symbol_mask = static_cast<uint16_t>(m);
      if (is_valid(cell, pdu)) {
        masks.insert(pdu.dmrs_symbol_mask);
      }
    }
    return masks;
  };
  // By length: the positions of mapping type B, which begin in l_0 = 0.
  const std::vector<std::vector<std::vector<unsigned>>> type_b = {
      {},
      {{0}},
      {{0}},
      {{0}},
      {{0}},
      {{0}, {0, 4}},
      {{0}, {0, 4}},
      {{0}, {0, 4}},
      {{0}, {0, 6}, {0, 3, 6}},
      {{0}, {0, 6}, {0, 3, 6}},
      {{0}, {0, 8}, {0, 4, 8}, {0, 3, 6, 9}},
      {{0}, {0, 8}, {0, 4, 8}, {0, 3, 6, 9}},
      {{0}, {0, 10}, {0, 5, 10}, {0, 3, 6, 9}},
      {{0}, {0, 10}, {0, 5, 10}, {0, 3, 6, 9}},
      {{0}, {0, 10}, {0, 5, 10}, {0, 3, 6, 9}},
  };
  // Behind l_0 for mapping type A; the last of four sets is pos3, only for l_0 = 2.
  const std::vector<std::vector<std::vector<unsigned>>> type_a = {
      {},
      {},
      {},
      {},
      {{}},
      {{}},
      {{}},
      {{}},
      {{}, {7}},
      {{}, {7}},
      {{}, {9}, {6, 9}},
      {{}, {9}, {6, 9}},
      {{}, {9}, {6, 9}, {5, 8, 11}},
      {{}, {11}, {7, 11}, {5, 8, 11}},
      {{}, {11}, {7, 11}, {5, 8, 11}},
  };
  const auto shifted = [](const std::vector<unsigned>& symbols, unsigned by) {
    unsigned m = 0;
    for (const unsigned l : symbols) {
      m |= 1U << (l + by);
    }
    return m;
  };
  for (const uint8_t l0 : {uint8_t{2}, uint8_t{3}}) {
    for (uint8_t length = 1; length <= 14; ++length) {
      for (uint8_t start = 0; start + length <= 14; ++start) {
        Masks expected;
        for (const std::vector<unsigned>& symbols : type_b[length]) {
          expected.insert(static_cast<uint16_t>(shifted(symbols, start)));
        }
        for (size_t i = 0; start == 0 && i < type_a[length].size(); ++i) {
          if (i < 3 || l0 == 2) {
            expected.insert(static_cast<uint16_t>(1U << l0 | shifted(type_a[length][i], 0)));
          }
        }
        EXPECT_EQ(accepted(l0, start, length, false), expected)
            << "l_0 " << int{l0} << " start " << int{start} << " length " << int{length};

        // With hopping, both hops have the DM-RS of their own length.
        expected.clear();
        const unsigned first = length / 2U;
        const unsigned second = length - first;
        if (length >= 2) {
          const unsigned base = 1U << start | 1U << (start + first);
          expected.insert(static_cast<uint16_t>(base));
          expected.insert(static_cast<uint16_t>(base | (first >= 5 ? 1U << (start + 4U) : 0U) |
                                                (second >= 5 ? 1U << (start + first + 4U) : 0U)));
        }
        if (start == 0 && first >= 4) {
          const unsigned base = 1U << l0 | 1U << first;
          expected.insert(static_cast<uint16_t>(base));
          expected.insert(static_cast<uint16_t>(base | (first == 7 && l0 == 2 ? 1U << 6U : 0U) |
                                                (second >= 5 ? 1U << (first + 4U) : 0U)));
        }
        EXPECT_EQ(accepted(l0, start, length, true), expected)
            << "hopping, l_0 " << int{l0} << " start " << int{start} << " length " << int{length};
      }
    }
  }
}

}  // namespace
}  // namespace gstack::phy
