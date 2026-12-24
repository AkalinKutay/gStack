#include "phy/sequences/pucch_hopping.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <span>
#include <vector>

#include "common/rt/guard.h"
#include "phy/sequences/low_papr.h"
#include "tests/phy/sequences/gold_reference.h"
#include "tests/vectors/io/vector_file.h"

namespace gstack::phy {
namespace {

using vectors::VectorFile;

// pucch-GroupHopping in the vectors: 0 neither, 1 enable, 2 disable.
TEST(PucchHopping, Format0Vectors) {
  const VectorFile file = VectorFile::open("uplink/pucch.vec");
  size_t checked = 0;
  std::array<size_t, 3> modes{};
  for (const auto& c : file.cases()) {
    if (!c.name().starts_with("f0/")) {
      continue;
    }
    const auto field = [&c](const char* name) { return static_cast<uint32_t>(c[name].integer()); };
    const uint32_t n_symbols = field("n_symbols");
    const uint32_t mode = field("group_hopping");
    const std::span<const uint8_t> groups = c["group"].array<uint8_t>();
    const std::span<const uint8_t> shifts = c["shift"].array<uint8_t>();
    const std::span<const cf32> expected = c["re"].array<cf32>();
    const std::array<uint8_t, 14> hopping = pucch_shift_hopping(field("hopping_id"), field("slot"));
    for (uint32_t l = 0; l < n_symbols; ++l) {
      const uint32_t hop = field("freq_hopping") != 0 && l >= n_symbols / 2 ? 1 : 0;
      const uint32_t u = pucch_group(mode == 1, field("hopping_id"), field("slot"), hop);
      const uint32_t shift =
          (field("initial_cyclic_shift") + field("m_cs") + hopping[field("start_symbol") + l]) % 12;
      EXPECT_EQ(u, groups[l]) << c.name() << " symbol " << l;
      EXPECT_EQ(shift, shifts[l]) << c.name() << " symbol " << l;
      std::array<cf32, 12> r;
      low_papr_rb(u, shift, r);
      for (uint32_t n = 0; n < r.size(); ++n) {
        EXPECT_LT(std::abs(r[n] - expected[l * 12 + n]), 1e-6F) << c.name() << " symbol " << l;
      }
    }
    ++modes[mode];
    ++checked;
  }
  EXPECT_GT(checked, 0);
  EXPECT_GT(modes[0], 0);
  EXPECT_GT(modes[1], 0);
}

// Every hopping identity in every slot, the sums of 6.3.2.2.1 and 6.3.2.2.2 written out.
TEST(PucchHopping, EveryIdentityAndSlot) {
  const auto weighted_sum = [](const std::vector<uint8_t>& c, uint32_t first) {
    uint32_t sum = 0;
    for (uint32_t m = 0; m < 8; ++m) {
      sum += (1U << m) * c[first + m];
    }
    return sum;
  };
  for (uint32_t id = 0; id < 1024; ++id) {
    const std::vector<uint8_t> group_bits = gold_reference(id / 30, 0, 320);
    const std::vector<uint8_t> shift_bits = gold_reference(id, 0, 2'240);
    for (uint32_t slot = 0; slot < 20; ++slot) {
      std::array<uint32_t, 2> groups{};
      std::array<uint32_t, 2> fixed_groups{};
      std::array<uint8_t, 14> shifts{};
      {
        const rt::RtScope scope;
        for (uint32_t hop = 0; hop < 2; ++hop) {
          groups[hop] = pucch_group(true, id, slot, hop);
          fixed_groups[hop] = pucch_group(false, id, slot, hop);
        }
        shifts = pucch_shift_hopping(id, slot);
      }
      for (uint32_t hop = 0; hop < 2; ++hop) {
        const uint32_t f_gh = weighted_sum(group_bits, 8 * (2 * slot + hop)) % 30;
        ASSERT_EQ(groups[hop], (f_gh + id % 30) % 30) << "id " << id << " slot " << slot;
        ASSERT_EQ(fixed_groups[hop], id % 30) << "id " << id << " slot " << slot;
      }
      for (uint32_t l = 0; l < shifts.size(); ++l) {
        ASSERT_EQ(shifts[l], weighted_sum(shift_bits, 8 * (14 * slot + l)) % 12)
            << "id " << id << " slot " << slot << " symbol " << l;
      }
    }
  }
}

}  // namespace
}  // namespace gstack::phy
