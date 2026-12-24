// The TB size of TS 38.214 V17.16.0 5.1.3.2 and 6.1.4.2 against the reference channels of TS 38.104
// V17.23.0 Annex A and against sizes worked out by hand.

#include "phy/common/tb_size.h"

#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <string>

#include "tests/vectors/io/vector_file.h"

namespace gstack::phy {
namespace {

using vectors::Case;
using vectors::VectorFile;

// The numbers of the FRCs, and the sizes of the other cases, are in coding/shared_channel.vec. All
// of them have N'_RE below 156, so G / Q_m is N_RE.
TEST(TbSize, ReferenceChannels) {
  const VectorFile file = VectorFile::open("coding/shared_channel.vec");
  size_t frcs = 0;
  size_t others = 0;
  for (const Case& c : file.cases()) {
    const std::string name(c.name());
    if (c["layers"].integer() != 1 || name.starts_with("edge/")) {
      continue;  // two layers; a size that does not come from 5.1.3.2
    }
    const auto qm = static_cast<uint32_t>(c["qm"].integer());
    const auto n_re = static_cast<uint32_t>(c["g_bits"].integer()) / qm;
    const auto rate = static_cast<uint32_t>(std::lround(10 * c["rate_x1024"].real()));
    EXPECT_EQ(expected_tb_bits(n_re, rate, qm), c["tb_bits"].integer()) << name;
    ++(name.starts_with("frc/") ? frcs : others);
  }
  EXPECT_EQ(frcs, 17U);
  EXPECT_EQ(others, 20U);
}

TEST(TbSize, SmallSizes) {
  // One RE of QPSK with R = 30/1024: N_info = 0.06, the smallest TB.
  EXPECT_EQ(expected_tb_bits(1, 300, 2, 0), 24U);
  // N_info = 2592 * 2 * 120/1024 = 607.5: n = 3, N'_info = 600, next size 608.
  EXPECT_EQ(expected_tb_bits(2592, 1200, 2, 0), 608U);
  // N_info = 3824 exactly is still step 3: n = 5, N'_info = 3808, next size 3824.
  EXPECT_EQ(expected_tb_bits(1912, 10240, 2, 0), 3824U);
}

TEST(TbSize, LargeSizes) {
  // N_info = 3826: n = 6, (3826 - 24) / 64 = 59.4, N'_info = 3840, TBS = 8 * 483 - 24.
  EXPECT_EQ(expected_tb_bits(1913, 10240, 2, 0), 3840U);
  // R = 1/4 counts as low: N_info = 8000, n = 7, 7976 / 128 = 62.3, N'_info = 7936, C = 3,
  // TBS = 24 * 332 - 24.
  EXPECT_EQ(expected_tb_bits(16000, 2560, 2, 0), 7944U);
  // The next rate is not: C = 1, TBS = 8 * 995 - 24.
  EXPECT_EQ(expected_tb_bits(16000, 2561, 2, 0), 7936U);
  // A tie goes up: N_info = 8024, n = 7, 8000 / 128 = 62.5, N'_info = 8064.
  EXPECT_EQ(expected_tb_bits(3980, 10240, 2, 0), 7936U);
  EXPECT_EQ(expected_tb_bits(4012, 10240, 2, 0), 8064U);
  // N_info = 8342: n = 8, 8318 / 256 = 32.49, N'_info = 8192, one code block. 8344 is a tie,
  // N'_info = 8448 and C = 2: TBS = 16 * 530 - 24.
  EXPECT_EQ(expected_tb_bits(4171, 10240, 2, 0), 8192U);
  EXPECT_EQ(expected_tb_bits(4172, 10240, 2, 0), 8456U);
}

TEST(TbSize, Scaling) {
  // N_info = 607.5 / 2 = 303.75: N'_info = 296, next size 304; / 4 = 151.875: N'_info = 144.
  EXPECT_EQ(expected_tb_bits(2592, 1200, 2, 1), 304U);
  EXPECT_EQ(expected_tb_bits(2592, 1200, 2, 2), 144U);
  // S N_RE is the same as fewer REs, also in step 4.
  for (uint32_t n_re = 4; n_re < 17000; n_re += 4) {
    ASSERT_EQ(expected_tb_bits(n_re, 3080, 2, 1), expected_tb_bits(n_re / 2, 3080, 2, 0)) << n_re;
    ASSERT_EQ(expected_tb_bits(n_re, 3080, 2, 2), expected_tb_bits(n_re / 4, 3080, 2, 0)) << n_re;
  }
}

}  // namespace
}  // namespace gstack::phy
