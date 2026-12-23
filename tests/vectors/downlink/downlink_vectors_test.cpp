// Reads every downlink vector file and checks properties that need no channel code: which resource
// elements are used, their power, and the CRC of the PBCH payloads.

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <set>
#include <string>
#include <vector>

#include "tests/vectors/io/vector_file.h"

namespace gstack::vectors {
namespace {

constexpr size_t kSymbols = 14;
constexpr size_t kRbSubcarriers = 12;

double power_ratio(double db) { return std::pow(10.0, db / 10.0); }

// Used elements and their power; symbols count from the start of the slot.
struct Grid {
  explicit Grid(const Case& c)
      : first(static_cast<size_t>(c["first_symbol"].integer())),
        rows(c["grid"].shape()[0]),
        subcarriers(c["grid"].shape()[1]),
        values(c["grid"].array<cf32>()) {
    EXPECT_EQ(subcarriers, kRbSubcarriers * static_cast<size_t>(c["n_rb"].integer()));
    EXPECT_LE(first + rows, kSymbols);
  }

  double power(size_t symbol, size_t subcarrier) const {
    if (symbol < first || symbol >= first + rows) {
      return 0.0;
    }
    return static_cast<double>(std::norm(values[(symbol - first) * subcarriers + subcarrier]));
  }
  size_t used(size_t symbol) const {
    size_t count = 0;
    for (size_t k = 0; k < subcarriers; ++k) {
      count += power(symbol, k) > 0.0 ? 1U : 0U;
    }
    return count;
  }
  size_t used() const {
    size_t count = 0;
    for (size_t l = first; l < first + rows; ++l) {
      count += used(l);
    }
    return count;
  }

  size_t first, rows, subcarriers;
  std::span<const cf32> values;
};

TEST(DownlinkVectors, FilesAreComplete) {
  for (const char* name : {"ssb.vec", "pdcch.vec", "vrb_to_prb.vec", "pdsch_dmrs_positions.vec",
                           "pdsch.vec", "csi_rs.vec", "nr_fr1_tm.vec"}) {
    SCOPED_TRACE(name);
    const VectorFile file = VectorFile::open(std::string("downlink/") + name);
    EXPECT_FALSE(file.description().empty());
    std::set<std::string_view> names;
    for (const Case& c : file.cases()) {
      EXPECT_TRUE(names.insert(c.name()).second) << c.name();
      EXPECT_FALSE(c.fields().empty()) << c.name();
    }
    EXPECT_FALSE(names.empty());
  }
}

// D^24 + D^23 + D^21 + D^20 + D^17 + D^15 + D^13 + D^12 + D^8 + D^4 + D^2 + D + 1, TS 38.212 5.1
TEST(DownlinkVectors, PbchPayloadsPassTheirCrc) {
  const VectorFile file = VectorFile::open("downlink/ssb.vec");
  for (const char* name : {"all_sfn/id0", "all_sfn/id1007"}) {
    const std::vector<uint8_t> bits = file[name]["c"].unpack_bits();
    ASSERT_EQ(bits.size(), size_t{1024} * 2 * 56);
    std::set<std::vector<uint8_t>> distinct;
    for (size_t at = 0; at < bits.size(); at += 56) {
      uint32_t remainder = 0;
      for (size_t i = 0; i < 56; ++i) {
        const uint32_t out = remainder >> 23;
        remainder = ((remainder << 1) | bits[at + i]) & 0xFFFFFFU;
        remainder ^= out != 0 ? 0xB2B117U : 0U;
      }
      ASSERT_EQ(remainder, 0U) << name << " word " << at / 56;
      distinct.emplace(bits.begin() + static_cast<std::ptrdiff_t>(at),
                       bits.begin() + static_cast<std::ptrdiff_t>(at + 56));
    }
    EXPECT_EQ(distinct.size(), 2048U);
  }
}

TEST(DownlinkVectors, SsbOccupancy) {
  const VectorFile file = VectorFile::open("downlink/ssb.vec");
  for (const Case& c : file.cases()) {
    if (c.find("grid") == nullptr) {
      continue;
    }
    SCOPED_TRACE(c.name());
    const Grid grid(c);
    ASSERT_EQ(grid.rows, 4U);
    // TS 38.211 Table 7.4.3.1-1: PSS, PBCH, SSS with PBCH on both sides, PBCH
    EXPECT_EQ(grid.used(grid.first), 127U);
    EXPECT_EQ(grid.used(grid.first + 1), 240U);
    EXPECT_EQ(grid.used(grid.first + 2), 127U + 96U);
    EXPECT_EQ(grid.used(grid.first + 3), 240U);
  }
}

// The configuration fields give the resource blocks of the CORESET: phy.md 6.3, TS 38.213 10.1.
TEST(DownlinkVectors, PdcchConfigurationGivesTheCoreset) {
  const VectorFile file = VectorFile::open("downlink/pdcch.vec");
  for (const Case& c : file.cases()) {
    SCOPED_TRACE(c.name());
    const auto bitmap = static_cast<uint64_t>(c["freq_domain_bitmap"].integer());
    const int64_t start = c["bwp_start"].integer();
    const int64_t end = start + c["bwp_size"].integer();
    std::vector<int64_t> expected;
    if (c["coreset_type"].integer() == 0) {
      EXPECT_EQ(bitmap, 0U);
      for (int64_t crb = start; crb < end; ++crb) {
        expected.push_back(crb);
      }
    } else {
      EXPECT_EQ(bitmap >> 45, 0U);
      for (int64_t group = 0; group < 45; ++group) {
        for (int64_t rb = 0; ((bitmap >> (44 - group)) & 1) != 0 && rb < 6; ++rb) {
          expected.push_back((start + 5) / 6 * 6 + 6 * group + rb);
        }
      }
    }
    const std::span<const uint16_t> stored = c["coreset_crbs"].array<uint16_t>();
    EXPECT_EQ(expected, std::vector<int64_t>(stored.begin(), stored.end()));
    ASSERT_FALSE(expected.empty());
    EXPECT_LT(expected.back(), end);

    const std::span<const uint8_t> levels = c["aggregation_level"].array<uint8_t>();
    const std::span<const uint8_t> cces = c["cce_index"].array<uint8_t>();
    const size_t cce_count = expected.size() * static_cast<size_t>(c["n_symbols"].integer()) / 6;
    EXPECT_EQ(c["cce_regs"].shape()[0], cce_count);
    for (size_t i = 0; i < levels.size(); ++i) {
      EXPECT_EQ(cces[i] % levels[i], 0) << "candidate " << i;
      EXPECT_LE(size_t{cces[i]} + levels[i], cce_count) << "candidate " << i;
    }
  }
}

TEST(DownlinkVectors, PdcchFillsItsRegs) {
  const VectorFile file = VectorFile::open("downlink/pdcch.vec");
  for (const Case& c : file.cases()) {
    SCOPED_TRACE(c.name());
    const Grid grid(c);
    const std::span<const uint8_t> levels = c["aggregation_level"].array<uint8_t>();
    size_t regs = 0;
    for (size_t i = 0; i < levels.size(); ++i) {
      regs += size_t{6} * levels[i];
      EXPECT_EQ(c["coded_" + std::to_string(i)].size(), size_t{108} * levels[i]);
    }
    size_t expected = regs * kRbSubcarriers;
    if (c["wideband_dmrs"].integer() != 0) {
      const size_t all = c["coreset_crbs"].size() * static_cast<size_t>(c["n_symbols"].integer());
      expected += (all - regs) * 3;
    }
    EXPECT_EQ(grid.used(), expected);
  }
}

TEST(DownlinkVectors, PdschElementCount) {
  const VectorFile file = VectorFile::open("downlink/pdsch.vec");
  for (const Case& c : file.cases()) {
    SCOPED_TRACE(c.name());
    const Grid grid(c);
    const auto mask = static_cast<uint32_t>(c["dmrs_symbol_mask"].integer());
    const auto data = static_cast<size_t>(c["g_bits"].integer() / c["qm"].integer());
    const size_t pilots =
        static_cast<size_t>(std::popcount(mask)) * c["vrbs"].size() * kRbSubcarriers / 2;
    EXPECT_EQ(grid.used(), data + pilots);

    // beta_DMRS^2 = 2 (3 dB) if both CDM groups are free of data, TS 38.214 Table 4.1-1
    const double level = power_ratio(c["power_offset_db"].real()) *
                         (c["n_cdm_groups_no_data"].integer() == 2 ? power_ratio(3.0) : 1.0);
    for (size_t l = 0; l < kSymbols; ++l) {
      if (((mask >> l) & 1) == 0) {
        continue;
      }
      for (size_t k = 0; k < grid.subcarriers; k += 2) {
        if (const double power = grid.power(l, k); power > 0.0) {
          ASSERT_NEAR(power, level, 1e-5 * level) << "symbol " << l << " subcarrier " << k;
        }
      }
    }
  }
}

TEST(DownlinkVectors, VrbToPrbIsAPermutation) {
  const VectorFile file = VectorFile::open("downlink/vrb_to_prb.vec");
  for (const Case& c : file.cases()) {
    SCOPED_TRACE(c.name());
    const std::span<const uint16_t> map = c["prb"].array<uint16_t>();
    const int64_t first = c["vrb_context"].integer() != 0 ? c["coreset_start"].integer() : 0;
    std::vector<uint16_t> sorted(map.begin(), map.end());
    std::sort(sorted.begin(), sorted.end());
    for (size_t i = 0; i < sorted.size(); ++i) {
      ASSERT_EQ(int64_t{sorted[i]}, first + static_cast<int64_t>(i));
    }
  }
}

TEST(DownlinkVectors, CsiRsElements) {
  const VectorFile file = VectorFile::open("downlink/csi_rs.vec");
  for (const Case& c : file.cases()) {
    SCOPED_TRACE(c.name());
    const Grid grid(c);
    EXPECT_EQ(grid.rows, 1U);
    const std::span<const uint16_t> crb = c["crb"].array<uint16_t>();
    const std::span<const uint8_t> subcarrier = c["subcarrier"].array<uint8_t>();
    EXPECT_EQ(grid.used(), crb.size());
    const double level = power_ratio(c["power_offset_db"].real());
    const auto start = static_cast<size_t>(c["offset_to_carrier"].integer());
    for (size_t i = 0; i < crb.size(); ++i) {
      EXPECT_NEAR(grid.power(grid.first, kRbSubcarriers * (crb[i] - start) + subcarrier[i]), level,
                  1e-5 * level);
    }
  }
}

// Every resource element of a downlink slot is used, except in the single-PRB models 2 and 2a.
TEST(DownlinkVectors, TestModelOccupancy) {
  const VectorFile file = VectorFile::open("downlink/nr_fr1_tm.vec");
  for (const Case& c : file.cases()) {
    SCOPED_TRACE(c.name());
    const Grid grid(c);
    const auto symbols = static_cast<size_t>(c["n_symbols"].integer());
    const bool single = c.name().substr(0, 3) == "tm2";
    // The PDCCH takes 36 subcarriers in the first two symbols, the PDSCH one PRB from the third on.
    const size_t expected =
        single ? size_t{2} * 36 + (symbols - 2) * kRbSubcarriers : symbols * grid.subcarriers;
    EXPECT_EQ(grid.used(), expected);
  }
}

}  // namespace
}  // namespace gstack::vectors
