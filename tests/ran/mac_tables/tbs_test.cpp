#include "ran/mac/tables/tbs.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <iomanip>
#include <memory>
#include <sstream>
#include <string>

#include "common/rt/guard.h"
#include "tests/ran/mac_tables/vectors.h"

namespace gstack::ran {
namespace {

// TS 38.104 V17.23.0 Annex A: the ten fixed reference channels of phy.md 5.2. Their symbols are the
// ones that carry data.
TEST(Tbs, FixedReferenceChannels) {
  const struct {
    const char* name;
    uint32_t n_prb, symbols;
    ModCod modcod;
    uint32_t payload, code_blocks;
  } channels[] = {
      {"G-FR1-A3-11", 24, 12, {2, 1930}, 1320, 1},  {"G-FR1-A3-12", 51, 12, {2, 1930}, 2792, 1},
      {"G-FR1-A3-13", 106, 12, {2, 1930}, 5768, 2}, {"G-FR1-A4-11", 24, 12, {4, 6580}, 8968, 2},
      {"G-FR1-A4-12", 51, 12, {4, 6580}, 18960, 3}, {"G-FR1-A4-13", 106, 12, {4, 6580}, 38936, 5},
      {"G-FR1-A5-12", 51, 12, {6, 5670}, 24576, 3}, {"G-FR1-A5-13", 106, 12, {6, 5670}, 50184, 6},
      {"G-FR1-A9-3", 24, 12, {8, 6825}, 18432, 3},  {"G-FR1-A9-4", 106, 12, {8, 6825}, 81976, 10}};
  for (const auto& channel : channels) {
    const rt::RtScope real_time;
    const uint32_t size =
        tbs(data_re_per_prb(channel.symbols, 0, 0), channel.n_prb, channel.modcod);
    const uint32_t blocks =
        n_code_blocks(size, ldpc_base_graph(size, channel.modcod.code_rate_x10240));
    const rt::RtExemption test_code;
    EXPECT_EQ(size, channel.payload) << channel.name;
    EXPECT_EQ(blocks, channel.code_blocks) << channel.name;
  }
}

uint64_t fnv(uint64_t hash, uint32_t value) {
  for (int octet = 0; octet < 4; ++octet) {
    hash = (hash ^ (value >> (8 * octet) & 0xFF)) * 0x100000001B3U;
  }
  return hash;
}

// Every MCS with every N'_RE and PRB count
TEST(Tbs, EqualsTheReferenceModel) {
  for (const auto& line : reference_lines("mcs")) {
    const ModCod modcod{static_cast<uint8_t>(std::stoi(line.at(3))),
                        static_cast<uint16_t>(std::stoi(line.at(4)))};
    if (modcod.code_rate_x10240 == 0) {
      continue;
    }
    uint64_t hash = 0xCBF29CE484222325U;
    for (uint32_t re_per_prb = 1; re_per_prb <= 156; ++re_per_prb) {
      for (uint32_t n_prb = 1; n_prb <= kMaxCarrierPrb; ++n_prb) {
        hash = fnv(hash, tbs(re_per_prb, n_prb, modcod));
      }
    }
    std::ostringstream digits;
    digits << std::hex << std::setw(16) << std::setfill('0') << hash;
    EXPECT_EQ(digits.str(), line.at(5)) << "table " << line[1] << " MCS " << line[2];
  }
}

TEST(Tbs, MoreDataElementsThan156CountAs156) {
  // Step 1 of 5.1.3.2: 14 symbols without DMRS have 168.
  EXPECT_EQ(tbs(168, 51, {8, 9480}), tbs(156, 51, {8, 9480}));
  EXPECT_EQ(tbs(157, 7, {2, 1200}), tbs(156, 7, {2, 1200}));
}

TEST(Tbs, DataElementsOfAPrb) {
  EXPECT_EQ(data_re_per_prb(13, 2, 2), 132U);
  EXPECT_EQ(data_re_per_prb(14, 3, 2), 132U);
  EXPECT_EQ(data_re_per_prb(2, 1, 1), 18U);
  EXPECT_EQ(data_re_per_prb(14, 0, 2), 168U);
}

TEST(TbsLbrm, EveryBandwidthPart) {
  for (const auto& line : reference_lines("lbrm")) {
    const auto n_layers = static_cast<uint32_t>(std::stoul(line.at(1)));
    const auto qam_order = static_cast<uint8_t>(std::stoul(line.at(2)));
    uint32_t n_prb = 0;
    std::istringstream runs(line.at(3));
    for (std::string run; runs >> run;) {
      const size_t star = run.find('*');
      for (unsigned long i = std::stoul(run.substr(star + 1)); i > 0; --i) {
        ++n_prb;
        EXPECT_EQ(tbs_lbrm(n_prb, n_layers, qam_order), std::stoul(run.substr(0, star))) << n_prb;
      }
    }
    EXPECT_EQ(n_prb, 275U);
  }
}

// ran-protocols.md 2.4
TEST(TbsLbrm, ValuesOfTheReferenceCells) {
  EXPECT_EQ(tbs_lbrm(51, 1, 6), 57376U);
  EXPECT_EQ(tbs_lbrm(51, 1, 8), 75792U);
  EXPECT_EQ(tbs_lbrm(106, 1, 6), 92200U);
  EXPECT_EQ(tbs_lbrm(106, 1, 8), 122976U);
}

// TS 38.212 V17.13.0 6.2.2, 7.2.2: at the limits
TEST(LdpcBaseGraph, Limits) {
  const auto rate = [](double r) { return static_cast<uint32_t>(r * 10240); };
  EXPECT_EQ(ldpc_base_graph(288, 9480), 2);
  EXPECT_EQ(ldpc_base_graph(304, 9480), 1);
  EXPECT_EQ(ldpc_base_graph(3824, 6825), 2);  // 0.6665
  EXPECT_EQ(ldpc_base_graph(3824, 6860), 2);  // 0.66992
  EXPECT_EQ(ldpc_base_graph(3824, 6861), 1);  // 0.67002
  EXPECT_EQ(ldpc_base_graph(3840, 6825), 1);
  EXPECT_EQ(ldpc_base_graph(3840, rate(0.25)), 2);
  EXPECT_EQ(ldpc_base_graph(112648, rate(0.25)), 2);
  EXPECT_EQ(ldpc_base_graph(3840, rate(0.25) + 1), 1);
}

// TS 38.212 V17.13.0 5.2.2; the formula of ran-protocols.md 2.4
TEST(CodeBlocks, Limits) {
  EXPECT_EQ(n_code_blocks(24, 2), 1U);
  EXPECT_EQ(n_code_blocks(3824, 2), 1U);
  EXPECT_EQ(n_code_blocks(3840, 2), 2U);
  EXPECT_EQ(n_code_blocks(2 * 3816 - 24, 2), 2U);
  EXPECT_EQ(n_code_blocks(2 * 3816 - 16, 2), 3U);
  EXPECT_EQ(n_code_blocks(8424, 1), 1U);
  EXPECT_EQ(n_code_blocks(8432, 1), 2U);
  EXPECT_EQ(n_code_blocks(2 * 8424 - 24, 1), 2U);
  EXPECT_EQ(n_code_blocks(2 * 8424 - 16, 1), 3U);
  EXPECT_EQ(n_code_blocks(112648, 1), 14U) << "the largest TB: 40 MHz, 256QAM, 14 symbols";
}

TEST(TbsTable, HoldsWhatTbsGives) {
  const auto table = std::make_unique<TbsTable>();
  for (const McsTable mcs_table : {McsTable::Qam64, McsTable::Qam256}) {
    for (uint8_t mcs = 0; mcs <= max_mcs(mcs_table); ++mcs) {
      for (uint32_t symbols = 1; symbols <= TbsTable::kMaxDataSymbols; ++symbols) {
        const rt::RtScope real_time;
        const auto sizes = table->by_prb(mcs_table, mcs, symbols);
        const rt::RtExemption test_code;
        // The binary search over PRBs relies on it.
        ASSERT_TRUE(std::is_sorted(sizes.begin(), sizes.end()));
        for (uint32_t n_prb = 1; n_prb <= kMaxCarrierPrb; ++n_prb) {
          ASSERT_EQ(8 * table->bytes(mcs_table, mcs, symbols, n_prb),
                    tbs(12 * symbols, n_prb, mcs_modcod(mcs_table, mcs)));
        }
      }
    }
  }
}

// phy.md 1.5 and ran-protocols.md 2.4, 2.6, 2.13: PDSCH of 13 symbols and PUSCH of 14, two of them
// DMRS
TEST(TbsTable, SizesOfTheDesign) {
  const auto table = std::make_unique<TbsTable>();
  const auto bits = [&](McsTable mcs_table, uint8_t mcs, size_t symbols, size_t n_prb) {
    return 8 * table->bytes(mcs_table, mcs, symbols, n_prb);
  };
  using enum McsTable;
  EXPECT_EQ(bits(Qam64, 28, 11, 51), 36896U);
  EXPECT_EQ(bits(Qam256, 27, 11, 51), 50184U);
  EXPECT_EQ(bits(Qam64, 28, 11, 106), 77896U);
  EXPECT_EQ(bits(Qam256, 27, 11, 106), 104496U);
  EXPECT_EQ(bits(Qam64, 28, 12, 51), 40976U);
  EXPECT_EQ(bits(Qam256, 27, 12, 51), 54296U);
  EXPECT_EQ(bits(Qam64, 28, 12, 106), 83976U);
  EXPECT_EQ(bits(Qam256, 27, 12, 106), 112648U);
  EXPECT_EQ(bits(Qam256, 27, 4, 106), 37896U) << "special slot: 5 symbols, one of them DMRS";
  EXPECT_EQ(bits(Qam256, 27, 11, 16), 15624U);
  EXPECT_EQ(bits(Qam256, 27, 11, 43), 42016U);
  EXPECT_EQ(bits(Qam64, 28, 12, 35), 28168U);
  EXPECT_EQ(bits(Qam64, 28, 12, 90), 71688U);
  EXPECT_EQ(bits(Qam64, 0, 11, 2), 56U) << "Msg3: 2 PRBs, MCS 0, three DMRS symbols";
}

TEST(TbsDeathTest, WhatHasNoSizeAborts) {
  const auto table = std::make_unique<TbsTable>();
  EXPECT_DEATH((void)tbs(132, 1, {2, 0}), "code_rate_x10240 != 0");
  EXPECT_DEATH((void)tbs(132, 0, {2, 1200}), "n_prb != 0");
  EXPECT_DEATH((void)tbs(0, 1, {2, 1200}), "data_re_per_prb != 0");
  EXPECT_DEATH((void)table->bytes(McsTable::Qam256, 28, 1, 1), "max_mcs");
  EXPECT_DEATH((void)table->bytes(McsTable::Qam64, 0, 0, 1), "kMaxDataSymbols");
  EXPECT_DEATH((void)table->bytes(McsTable::Qam64, 0, 14, 1), "kMaxDataSymbols");
  EXPECT_DEATH((void)table->bytes(McsTable::Qam64, 0, 1, 0), "kMaxCarrierPrb");
  EXPECT_DEATH((void)table->bytes(McsTable::Qam64, 0, 1, 107), "kMaxCarrierPrb");
}

}  // namespace
}  // namespace gstack::ran
