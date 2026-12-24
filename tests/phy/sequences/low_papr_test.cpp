#include "phy/sequences/low_papr.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <span>
#include <vector>

#include "common/rt/guard.h"
#include "tests/vectors/io/vector_file.h"

namespace gstack::phy {
namespace {

using vectors::VectorFile;

TEST(LowPapr, BaseSequences) {
  const VectorFile file = VectorFile::open("sequences/low_papr.vec");
  size_t checked = 0;
  for (const auto& c : file.cases()) {
    if (!c.name().starts_with("base/")) {
      continue;
    }
    const auto length = static_cast<size_t>(c["m_zc"].integer());
    const std::span<const uint8_t> groups = c["u"].array<uint8_t>();
    const std::span<const cf32> expected = c["r"].array<cf32>();
    for (size_t i = 0; i < groups.size(); ++i) {
      std::vector<cf32> r(length);
      low_papr_base(groups[i], static_cast<uint32_t>(c["v"].integer()), r);
      for (size_t n = 0; n < length; ++n) {
        ASSERT_LT(std::abs(r[n] - expected[i * length + n]), 1e-6F)
            << c.name() << " u " << +groups[i] << " n " << n;
      }
    }
    ++checked;
  }
  EXPECT_EQ(checked, 20);
}

TEST(LowPapr, ResourceBlockWithEveryShift) {
  const VectorFile file = VectorFile::open("sequences/low_papr.vec");
  const vectors::Case& c = file["shifted/m12"];
  ASSERT_EQ(c["shift_denominator"].integer(), 12);
  const std::span<const cf32> expected = c["r"].array<cf32>();
  ASSERT_EQ(expected.size(), kLowPaprGroups * 12 * 12);
  for (uint32_t u = 0; u < kLowPaprGroups; ++u) {
    for (uint32_t shift = 0; shift < 12; ++shift) {
      std::array<cf32, 12> r;
      {
        const rt::RtScope scope;
        low_papr_rb(u, shift, r);
      }
      for (uint32_t n = 0; n < r.size(); ++n) {
        ASSERT_LT(std::abs(r[n] - expected[(u * 12 + shift) * 12 + n]), 1e-6F)
            << "u " << u << " shift " << shift << " n " << n;
      }
    }
  }
}

TEST(LowPapr, UnshiftedResourceBlockIsTheBaseSequence) {
  for (uint32_t u = 0; u < kLowPaprGroups; ++u) {
    std::array<cf32, 12> shifted;
    std::array<cf32, 12> base;
    low_papr_rb(u, 0, shifted);
    low_papr_base(u, 0, base);
    EXPECT_EQ(shifted, base) << u;
  }
}

TEST(LowPaprDeathTest, NoSuchSequence) {
  std::vector<cf32> r(60);
  EXPECT_DEATH(low_papr_base(0, 1, r), "kLowPaprGroups");  // only v = 0 below 72
  EXPECT_DEATH(low_papr_base(30, 0, r), "kLowPaprGroups");
  r.resize(35);
  EXPECT_DEATH(low_papr_base(0, 0, r), "length");
  std::array<cf32, 12> rb;
  EXPECT_DEATH(low_papr_rb(30, 0, rb), "kLowPaprGroups");
  EXPECT_DEATH(low_papr_rb(0, 12, rb), "shift < 12");
}

}  // namespace
}  // namespace gstack::phy
