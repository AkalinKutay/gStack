// PDSCH against data that others have made: the grids, VRB mappings, DM-RS positions and test
// models of tests/reference and the transport blocks of Sionna.

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "phy/downlink/pdsch.h"
#include "phy/downlink/pdsch_mapping.h"
#include "phy/ldpc/segmentation.h"
#include "phy/modulation/mapper.h"
#include "phy/sequences/gold.h"
#include "tests/common/rt_guard/require.h"
#include "tests/phy/pdsch/pdsch_test_util.h"
#include "tests/phy/sequences/gold_reference.h"
#include "tests/vectors/io/vector_file.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::phy {
namespace {

using vectors::Case;
using vectors::VectorFile;

uint32_t value(const Case& c, const char* name) { return static_cast<uint32_t>(c[name].integer()); }

// The element of the grid of a case; those it does not list are 0.
cf32 expected_at(const Case& c, size_t l, size_t k) {
  const std::span<const cf32> values = c["grid"].array<cf32>();
  const size_t width = c["grid"].shape()[1];
  const size_t first = value(c, "first_symbol");
  const size_t at = (l - first) * width + k;
  return l >= first && at < values.size() ? values[at] : cf32{};
}

FreqAlloc allocation(std::span<const uint16_t> vrbs, bool as_bitmap) {
  FreqAlloc freq{};
  if (as_bitmap) {
    freq.type = kFreqAllocBitmap;
    for (const uint16_t vrb : vrbs) {
      freq.vrb_bitmap.at(vrb / 8U) =
          static_cast<uint8_t>(freq.vrb_bitmap.at(vrb / 8U) | 0x80U >> vrb % 8U);
    }
  } else {
    freq.type = kFreqAllocRange;
    freq.start_vrb = vrbs.front();
    freq.n_vrb = static_cast<uint16_t>(vrbs.size());
  }
  return freq;
}

bool is_range(std::span<const uint16_t> vrbs) {
  return vrbs.back() - vrbs.front() + size_t{1} == vrbs.size();
}

// --- Grids ------------------------------------------------------------------------------------

PdschPdu pdu_of(const Case& c) {
  const std::span<const uint16_t> vrbs = c["vrbs"].array<uint16_t>();
  PdschPdu pdu{};
  pdu.rnti = static_cast<uint16_t>(value(c, "rnti"));
  pdu.new_data = true;  // L1 has to come to the same TB size
  pdu.bwp_start_crb = static_cast<uint16_t>(value(c, "bwp_start"));
  pdu.bwp_size = static_cast<uint16_t>(value(c, "bwp_size"));
  pdu.qam_order = static_cast<uint8_t>(value(c, "qm"));
  pdu.code_rate_x10240 = static_cast<uint16_t>(std::lround(10 * c["rate_x1024"].real()));
  pdu.rv = static_cast<uint8_t>(value(c, "rv"));
  pdu.tb_size_bytes = value(c, "tb_bits") / 8;
  pdu.ldpc_base_graph = static_cast<uint8_t>(value(c, "base_graph"));
  pdu.tbs_lbrm_bytes = value(c, "tbs_lbrm") / 8;
  pdu.data_scrambling_id = static_cast<uint16_t>(value(c, "data_scrambling_id"));
  pdu.n_layers = 1;
  pdu.vrb_context = static_cast<uint8_t>(value(c, "vrb_context"));
  pdu.ref_point = pdu.vrb_context == kVrbType0Css ? kRefPointCoreset0 : kRefPointCrb0;
  pdu.dmrs_symbol_mask = static_cast<uint16_t>(value(c, "dmrs_symbol_mask"));
  pdu.dmrs_type = kDmrsType1;
  pdu.dmrs_scrambling_id = static_cast<uint16_t>(value(c, "dmrs_scrambling_id"));
  pdu.n_scid = static_cast<uint8_t>(value(c, "n_scid"));
  pdu.n_cdm_groups_no_data = static_cast<uint8_t>(value(c, "n_cdm_groups_no_data"));
  pdu.dmrs_ports = 1;
  pdu.freq = allocation(vrbs, !is_range(vrbs));
  pdu.vrb_interleaved = value(c, "vrb_interleaved") != 0;
  pdu.vrb_bundle_size = static_cast<uint8_t>(value(c, "vrb_bundle_size"));
  pdu.coreset_start_prb = static_cast<uint16_t>(value(c, "coreset_start"));
  pdu.n_bwp_init_rb = static_cast<uint16_t>(value(c, "n_init"));
  pdu.start_symbol = static_cast<uint8_t>(value(c, "start_symbol"));
  pdu.n_symbols = static_cast<uint8_t>(value(c, "n_symbols"));
  pdu.rate_match_ssb = value(c, "rate_match_ssb") != 0;
  const std::span<const uint16_t> reserved = c["reserved"].array<uint16_t>();
  for (size_t i = 0; i < reserved.size(); i += 4) {
    if (reserved[i + 1] != 0) {
      pdu.reserved.push_back({.start_crb = reserved[i],
                              .n_rb = reserved[i + 1],
                              .symbol_mask = reserved[i + 2],
                              .re_mask = reserved[i + 3]});
    }
  }
  pdu.power_offset_db = static_cast<float>(c["power_offset_db"].real());
  return pdu;
}

TEST(PdschVectors, Grids) {
  const VectorFile file = VectorFile::open("downlink/pdsch.vec");
  size_t with_bitmap = 0;
  size_t with_ssb = 0;
  for (const Case& c : file.cases()) {
    SCOPED_TRACE(std::string(c.name()));
    const PdschPdu pdu = pdu_of(c);
    test::CellOptions options{
        .offset_to_carrier = static_cast<uint16_t>(value(c, "offset_to_carrier")),
        .n_rb = static_cast<uint16_t>(value(c, "n_rb")),
        .dmrs_type_a_position = (pdu.dmrs_symbol_mask & 1U << 2) != 0 ? uint8_t{2} : uint8_t{3}};
    uint8_t ssb_blocks = 0;
    if (c.find("block_index") != nullptr) {
      options.ssb_crb = static_cast<uint16_t>(value(c, "offset_to_point_a") / 2);
      options.k_ssb = static_cast<uint8_t>(value(c, "k_ssb"));
      ssb_blocks = static_cast<uint8_t>(1U << value(c, "block_index"));
      ++with_ssb;
    }
    with_bitmap += pdu.freq.type == kFreqAllocBitmap ? 1U : 0U;

    const std::span<const uint8_t> packed = c["tb"].packed_bits();
    const std::vector<uint8_t> tb(packed.begin(), packed.end());
    ResourceGrid grid(1, options.n_rb);
    ASSERT_TRUE(test::encode(test::make_cell(options), test::slot_of(value(c, "slot")), pdu, tb,
                             ssb_blocks, grid));
    double error = 0;
    for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
      for (size_t k = 0; k < grid.n_subcarriers(); ++k) {
        error = std::max(
            error, static_cast<double>(std::abs(grid.symbol(0, l)[k] - expected_at(c, l, k))));
      }
    }
    EXPECT_LT(error, 1e-5);
  }
  EXPECT_EQ(file.cases().size(), 15U);
  EXPECT_EQ(with_bitmap, 1U);
  EXPECT_EQ(with_ssb, 2U);
}

// --- Tables -----------------------------------------------------------------------------------

TEST(PdschVectors, VrbToPrb) {
  const VectorFile file = VectorFile::open("downlink/vrb_to_prb.vec");
  EXPECT_EQ(file.cases().size(), 116U);
  for (const Case& c : file.cases()) {
    SCOPED_TRACE(std::string(c.name()));
    PdschPdu pdu{};
    pdu.vrb_context = static_cast<uint8_t>(value(c, "vrb_context"));
    pdu.vrb_interleaved = value(c, "vrb_interleaved") != 0;
    pdu.vrb_bundle_size = static_cast<uint8_t>(value(c, "vrb_bundle_size"));
    pdu.bwp_start_crb = static_cast<uint16_t>(value(c, "bwp_start"));
    pdu.bwp_size = static_cast<uint16_t>(value(c, "bwp_size"));
    pdu.coreset_start_prb = static_cast<uint16_t>(value(c, "coreset_start"));
    pdu.n_bwp_init_rb = static_cast<uint16_t>(value(c, "n_init"));
    const detail::VrbToPrb map(pdu);
    const std::span<const uint16_t> expected = c["prb"].array<uint16_t>();
    ASSERT_EQ(map.n_vrb(), expected.size());
    for (uint32_t vrb = 0; vrb < expected.size(); ++vrb) {
      ASSERT_EQ(map(vrb), expected[vrb]) << "VRB " << vrb;
    }
  }
}

TEST(PdschVectors, DmrsPositions) {
  const VectorFile file = VectorFile::open("downlink/pdsch_dmrs_positions.vec");
  const std::span<const uint16_t> expected = file["type_a"]["symbol_mask"].array<uint16_t>();
  ASSERT_EQ(expected.size(), size_t{2} * 4 * 15);
  size_t i = 0;
  for (uint32_t first = 2; first <= 3; ++first) {
    for (uint32_t additional = 0; additional < 4; ++additional) {
      for (uint32_t end = 0; end < 15; ++end) {
        EXPECT_EQ(detail::dmrs_symbols(first, additional, end), expected[i++])
            << "l_0 " << first << " pos" << additional << " l_d " << end;
      }
    }
  }
}

// --- NR-FR1-TM --------------------------------------------------------------------------------

// The data of the test models are no code words, so they enter behind the coding.
TEST(PdschVectors, TestModels) {
  const VectorFile file = VectorFile::open("downlink/nr_fr1_tm.vec");
  EXPECT_EQ(file.cases().size(), 24U);
  for (const Case& c : file.cases()) {
    SCOPED_TRACE(std::string(c.name()));
    const auto n_rb = static_cast<uint16_t>(value(c, "n_rb"));
    const auto n_id = static_cast<uint16_t>(value(c, "n_id"));
    ResourceGrid grid(1, n_rb);
    const std::span<const uint16_t> rnti = c["user_rnti"].array<uint16_t>();
    for (size_t user = 0; user < rnti.size(); ++user) {
      const std::string index = std::to_string(user);
      const uint8_t start_symbol = c["user_start_symbol"].array<uint8_t>()[user];
      PdschPdu pdu = test::make_pdu();
      pdu.bwp_size = n_rb;
      pdu.qam_order = c["user_qm"].array<uint8_t>()[user];
      pdu.dmrs_symbol_mask = static_cast<uint16_t>(value(c, "dmrs_symbol_mask"));
      pdu.n_cdm_groups_no_data = 1;
      pdu.freq = allocation(c["prbs_" + index].array<uint16_t>(), true);
      pdu.start_symbol = start_symbol;
      pdu.n_symbols = static_cast<uint8_t>(value(c, "n_symbols") - start_symbol);

      const vectors::Field& field = c["bits_" + index];
      std::vector<uint8_t> bits(field.packed_bits().begin(), field.packed_bits().end());
      const auto amplitude =
          static_cast<float>(std::pow(10.0, c["user_power_db"].array<double>()[user] / 20));
      detail::PdschResources resources;
      const rt::RtScope scope;
      ASSERT_TRUE(resources.init(
          pdu, {.offset_to_carrier = 0, .dmrs_type_a_position = 2, .ssb_begin = 0, .ssb_end = 20},
          0, n_rb));
      ASSERT_EQ(size_t{resources.n_re()} * pdu.qam_order, field.size());
      gold_scramble(detail::pdsch_c_init(rnti[user], n_id), 0, field.size(), bits.data());
      resources.write_data(pdu.qam_order, bits.data(), amplitude, grid);
      resources.write_dmrs(value(c, "slot"), n_id, 0, amplitude, grid);
    }

    double error = 0;
    size_t pdcch = 0;
    for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
      for (size_t k = 0; k < grid.n_subcarriers(); ++k) {
        if (l < 2 && k < 36) {
          EXPECT_EQ(grid.symbol(0, l)[k], cf32{});
          ++pdcch;  // one CCE of the PDCCH is there
          continue;
        }
        error = std::max(
            error, static_cast<double>(std::abs(grid.symbol(0, l)[k] - expected_at(c, l, k))));
      }
    }
    EXPECT_LT(error, 1e-5);
    EXPECT_EQ(pdcch, 72U);
  }
}

// --- Sionna -----------------------------------------------------------------------------------

struct SionnaTb {
  const char* name;
  uint16_t rnti, n_id;  // n_rnti and n_id of test/unit/nr/tb_refs/tb_testcase_<i>.npz
};

// The TBs of tb_refs that have no more coded bits than a slot of one layer holds. Two layers do not
// matter to a TB of one code block.
class SionnaTbs : public testing::TestWithParam<SionnaTb> {};

TEST_P(SionnaTbs, Grid) {
  const VectorFile file = VectorFile::open("../phy/ldpc_encoder/sionna.vec");
  const Case& c = file[GetParam().name];
  const std::span<const uint8_t> packed = c["tb"].packed_bits();
  const std::vector<uint8_t> tb(packed.begin(), packed.end());
  std::vector<uint8_t> bits = c["g"].unpack_bits();
  const auto qam_order = static_cast<uint8_t>(value(c, "qm"));
  const auto n_re = static_cast<uint32_t>(bits.size() / qam_order);

  // Symbols 3 to 11 carry data. What is too much is taken from the last of them.
  const uint32_t n_prb = (n_re + 107) / 108;
  const uint32_t excess = 108 * n_prb - n_re;
  PdschPdu pdu = test::make_pdu();
  pdu.rnti = GetParam().rnti;
  pdu.data_scrambling_id = GetParam().n_id;
  pdu.new_data = false;  // the size does not follow from the resources
  pdu.qam_order = qam_order;
  pdu.tb_size_bytes = static_cast<uint32_t>(tb.size());
  pdu.ldpc_base_graph = select_base_graph(8 * pdu.tb_size_bytes, value(c, "rate_x10240"));
  pdu.tbs_lbrm_bytes = uint32_t{1} << 20;  // no limit for these sizes, as in the reference
  pdu.dmrs_symbol_mask = test::symbols({2});
  pdu.freq.start_vrb = 0;
  pdu.freq.n_vrb = static_cast<uint16_t>(n_prb);
  pdu.start_symbol = 2;
  pdu.n_symbols = 10;
  if (excess >= 12) {
    pdu.reserved.push_back({.start_crb = 0,
                            .n_rb = static_cast<uint16_t>(excess / 12),
                            .symbol_mask = test::symbols({11}),
                            .re_mask = 0xFFF});
  }
  if (excess % 12 != 0) {
    pdu.reserved.push_back({.start_crb = static_cast<uint16_t>(excess / 12),
                            .n_rb = 1,
                            .symbol_mask = test::symbols({11}),
                            .re_mask = static_cast<uint16_t>((1U << excess % 12) - 1)});
  }

  const std::vector<uint8_t> sequence =
      gold_reference(uint32_t{pdu.rnti} << 15 | pdu.data_scrambling_id, 0, bits.size());
  std::vector<uint8_t> scrambled((bits.size() + 7) / 8);
  for (size_t i = 0; i < bits.size(); ++i) {
    scrambled[i / 8] =
        static_cast<uint8_t>(scrambled[i / 8] | (bits[i] ^ sequence[i]) << (7 - i % 8));
  }
  std::vector<cf32> expected(n_re);
  map(qam_order, scrambled.data(), 0, 1, expected);

  ResourceGrid grid(1, 51);
  ASSERT_TRUE(test::encode(test::make_cell({}), test::slot_of(3), pdu, tb, 0, grid));
  size_t i = 0;
  for (size_t l = 3; l < 12; ++l) {
    for (size_t k = l == 11 ? excess : 0; k < 12 * size_t{n_prb}; ++k) {
      ASSERT_EQ(grid.symbol(0, l)[k], expected.at(i++)) << "symbol " << l << " subcarrier " << k;
    }
  }
  EXPECT_EQ(i, n_re);
}

INSTANTIATE_TEST_SUITE_P(TbRefs, SionnaTbs,
                         testing::Values(SionnaTb{"tb/0", 1, 42}, SionnaTb{"tb/3", 34344, 754}),
                         [](const auto& tb) { return std::string(tb.param.name).substr(3); });

}  // namespace
}  // namespace gstack::phy
