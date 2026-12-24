#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <optional>

#include "common/rt/guard.h"
#include "phy/common/tb_size.h"
#include "phy/ldpc/segmentation.h"
#include "ran/mac/tables/tbs.h"
#include "tests/common/rt_guard/require.h"

// L2 puts the TB size, the base graph and TBS_LBRM into the PDUs and counts code blocks, L1 checks
// and segments with a calculation of its own (phy.md 2.3, 4.1).
namespace gstack::ran {
namespace {

GSTACK_REQUIRE_RT_GUARD();

TEST(PhyAgreement, BaseGraphAndCodeBlocksOfEveryTb) {
  const auto table = std::make_unique<TbsTable>();
  const rt::RtScope real_time;
  for (const McsTable mcs_table : {McsTable::Qam64, McsTable::Qam256}) {
    const uint32_t lbrm_bytes = tbs_lbrm(106, 1, mcs_table == McsTable::Qam64 ? 6 : 8) / 8;
    for (uint8_t mcs = 0; mcs <= max_mcs(mcs_table); ++mcs) {
      const uint32_t rate = mcs_modcod(mcs_table, mcs).code_rate_x10240;
      for (size_t symbols = 1; symbols <= TbsTable::kMaxDataSymbols; ++symbols) {
        for (const uint16_t bytes : table->by_prb(mcs_table, mcs, symbols)) {
          const uint32_t bits = 8U * bytes;
          const uint8_t base_graph = ldpc_base_graph(bits, rate);
          ASSERT_EQ(base_graph, phy::select_base_graph(bits, rate)) << bits << " " << rate;
          // DL with limited buffer rate matching, UL without
          for (const uint32_t lbrm : {lbrm_bytes, 0U}) {
            const std::optional<phy::LdpcSegmentation> code = phy::segment(base_graph, bytes, lbrm);
            ASSERT_TRUE(code) << bits << " " << rate << " " << lbrm;
            ASSERT_EQ(code->n_blocks, n_code_blocks(bits, base_graph)) << bits << " " << rate;
          }
        }
      }
    }
  }
}

// With every number of REs per PRB that DMRS of configuration type 1 leave, also those above the
// limit of 156, and with the table that the scheduler uses.
TEST(PhyAgreement, SizeOfEveryTb) {
  const auto table = std::make_unique<TbsTable>();
  const rt::RtScope real_time;
  for (const McsTable mcs_table : {McsTable::Qam64, McsTable::Qam256}) {
    for (uint8_t mcs = 0; mcs <= max_mcs(mcs_table); ++mcs) {
      const ModCod modcod = mcs_modcod(mcs_table, mcs);
      for (uint32_t n_prb = 1; n_prb <= kMaxCarrierPrb; ++n_prb) {
        for (uint32_t res = 6; res <= 168; res += 6) {
          const uint32_t n_re = std::min(phy::kMaxTbsRePerPrb, res) * n_prb;
          const uint32_t bits =
              phy::expected_tb_bits(n_re, modcod.code_rate_x10240, modcod.qam_order);
          ASSERT_EQ(bits, tbs(res, n_prb, modcod)) << int{mcs} << " " << res << " " << n_prb;
          if (res % 12 == 0 && res / 12 <= TbsTable::kMaxDataSymbols) {
            ASSERT_EQ(bits, 8 * table->bytes(mcs_table, mcs, res / 12, n_prb));
          }
        }
      }
    }
  }
}

// phy.md 4.1: N_cb of the example, floor(TBS_LBRM / (C * 2/3)) with C = 13
TEST(PhyAgreement, LimitedBufferOfTheExample) {
  const auto code = phy::segment(1, 104496 / 8, tbs_lbrm(106, 1, 8) / 8);
  ASSERT_TRUE(code);
  EXPECT_EQ(code->n_blocks, 13);
  EXPECT_EQ(code->n_cb, 14189);
}

}  // namespace
}  // namespace gstack::ran
