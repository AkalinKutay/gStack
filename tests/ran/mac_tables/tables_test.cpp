#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include "common/rt/guard.h"
#include "phy/api/messages.h"
#include "ran/mac/tables/bsr.h"
#include "ran/mac/tables/mcs.h"
#include "tests/common/rt_guard/require.h"
#include "tests/ran/mac_tables/vectors.h"

namespace gstack::ran {
namespace {

GSTACK_REQUIRE_RT_GUARD();

// PdschPdu.mcs_table and PuschPdu.mcs_table are written from this type.
static_assert(static_cast<uint8_t>(McsTable::Qam64) == phy::kMcsTable64Qam &&
              static_cast<uint8_t>(McsTable::Qam256) == phy::kMcsTable256Qam);

McsTable table_of(const std::string& number) {
  return number == "1" ? McsTable::Qam64 : McsTable::Qam256;
}

TEST(Mcs, EveryEntryOfBothTables) {
  const auto lines = reference_lines("mcs");
  EXPECT_EQ(lines.size(), 64U);
  for (const auto& line : lines) {
    const McsTable table = table_of(line.at(1));
    const auto mcs = static_cast<uint8_t>(std::stoi(line.at(2)));
    const rt::RtScope real_time;
    const ModCod entry = mcs_modcod(table, mcs);
    const rt::RtExemption test_code;
    EXPECT_EQ(entry.qam_order, std::stoi(line.at(3))) << line[1] << " " << line[2];
    EXPECT_EQ(entry.code_rate_x10240, std::stoi(line.at(4))) << line[1] << " " << line[2];
    EXPECT_EQ(entry.code_rate_x10240 == 0, mcs > max_mcs(table)) << line[1] << " " << line[2];
  }
}

TEST(Cqi, EveryEntryOfBothTables) {
  const auto lines = reference_lines("cqi");
  EXPECT_EQ(lines.size(), 32U);
  for (const auto& line : lines) {
    const ModCod entry =
        cqi_modcod(table_of(line.at(1)), static_cast<uint8_t>(std::stoi(line.at(2))));
    EXPECT_EQ(entry.qam_order, std::stoi(line.at(3))) << line[1] << " " << line[2];
    EXPECT_EQ(entry.code_rate_x10240, std::stoi(line.at(4))) << line[1] << " " << line[2];
  }
}

// The levels of TS 38.321 V17.15.0 Tables 6.1.3.1-1 and 6.1.3.1-2 are geometric: the smallest one
// times (largest / smallest)^(i / n), rounded up; of equal ones the second is left out.
std::vector<uint32_t> geometric_levels(double smallest, double largest, int n) {
  std::vector<uint32_t> levels = {0};
  for (int i = 0; i <= n; ++i) {
    const double level =
        i == n ? largest
               : std::ceil(smallest * std::pow(largest / smallest, static_cast<double>(i) / n));
    if (level != levels.back()) {
      levels.push_back(static_cast<uint32_t>(level));
    }
  }
  return levels;
}

TEST(Bsr, ShortLevels) {
  const std::vector<uint32_t> levels = geometric_levels(10, 150'000, 29);
  ASSERT_EQ(levels.size(), 31U);
  for (uint8_t i = 0; i < 31; ++i) {
    EXPECT_EQ(short_bsr_bytes(i), levels[i]) << int{i};
  }
  EXPECT_EQ(short_bsr_bytes(31), kInf32);
}

TEST(Bsr, LongLevels) {
  const std::vector<uint32_t> levels = geometric_levels(10, 81'338'368, 253);
  ASSERT_EQ(levels.size(), 254U);
  for (uint8_t i = 0; i < 254; ++i) {
    EXPECT_EQ(long_bsr_bytes(i), levels[i]) << int{i};
  }
  EXPECT_EQ(long_bsr_bytes(254), kInf32);
}

TEST(TablesDeathTest, AnIndexBeyondTheTableAborts) {
  EXPECT_DEATH((void)mcs_modcod(McsTable::Qam64, 32), "mcs < 32");
  EXPECT_DEATH((void)cqi_modcod(McsTable::Qam256, 16), "cqi < 16");
  EXPECT_DEATH((void)short_bsr_bytes(32), "index < 32");
  EXPECT_DEATH((void)long_bsr_bytes(255), "kReservedBufferSize");
}

}  // namespace
}  // namespace gstack::ran
