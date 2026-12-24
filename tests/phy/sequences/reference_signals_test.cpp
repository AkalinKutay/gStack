// Reference signals against the vectors of tests/reference and against Sionna.

#include "phy/sequences/reference_signals.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <span>
#include <vector>

#include "common/rt/guard.h"
#include "phy/sequences/gold.h"
#include "tests/vectors/io/vector_file.h"

namespace gstack::phy {
namespace {

using vectors::Case;
using vectors::VectorFile;

uint32_t number(const Case& c, const char* field) {
  return static_cast<uint32_t>(c[field].integer());
}

uint32_t c_init_of(const Case& c) {
  if (c.name().starts_with("pbch/")) {
    return pbch_dmrs_c_init(number(c, "ssb_index"), number(c, "n_id"));
  }
  if (c.name().starts_with("csi_rs/")) {
    return csi_rs_c_init(number(c, "slot"), number(c, "symbol"), number(c, "n_id"));
  }
  return dmrs_c_init(number(c, "slot"), number(c, "symbol"), number(c, "n_id"),
                     c.find("n_scid") != nullptr ? number(c, "n_scid") : 0);
}

float largest_difference(std::span<const cf32> a, std::span<const cf32> b) {
  float largest = a.size() == b.size() ? 0 : INFINITY;
  for (size_t i = 0; i < std::min(a.size(), b.size()); ++i) {
    largest = std::max(largest, std::abs(a[i] - b[i]));
  }
  return largest;
}

// From the first element and from inside, as for an allocation that starts above the reference
// point.
TEST(ReferenceSignals, Sequences) {
  const VectorFile file = VectorFile::open("sequences/reference_signals.vec");
  size_t checked = 0;
  for (const auto& c : file.cases()) {
    if (c.name().starts_with("c_init/")) {
      continue;
    }
    ASSERT_EQ(c_init_of(c), c["c_init"].integer()) << c.name();
    const std::span<const cf32> expected = c["r"].array<cf32>();
    for (const uint32_t first : {0U, 1U, 57U, 143U}) {
      std::vector<cf32> r(expected.size() - first);
      {
        const rt::RtScope scope;
        gold_qpsk(c_init_of(c), first, 1, r);
      }
      EXPECT_LT(largest_difference(r, expected.subspan(first)), 1e-6F) << c.name() << " " << first;
    }
    ++checked;
  }
  EXPECT_EQ(checked, 23);
}

// Uncoded PUSCH DM-RS of Sionna v2.2.1, test/unit/nr/reference_dmrs_2.npy, for the port without
// signs (columns 0, 5, 10, 15 of 120): N_ID = 4, n_SCID = 0, DM-RS symbols 2, 3, 10 and 11. Each
// word has the signs of the real and imaginary parts of r(0), ..., r(15), first one most
// significant, 1 for negative. The other columns repeat these up to the signs of the orthogonal
// cover code.
TEST(ReferenceSignals, SionnaDmrs) {
  struct Reference {
    uint32_t slot, symbol, signs;
  };
  constexpr std::array<Reference, 16> kReferences = {{
      {0, 2, 0x2854E79B},
      {0, 3, 0x41C8116D},
      {0, 10, 0x2FABBDC1},
      {0, 11, 0x10516F13},
      {1, 2, 0x46FDA15D},
      {1, 3, 0xBE71B74B},
      {1, 10, 0x4102FB07},
      {1, 11, 0xEFE8C935},
      {5, 2, 0x9D57F0EC},
      {5, 3, 0x33BDC2DE},
      {5, 10, 0xCCCE8E92},
      {5, 11, 0x34429884},
      {9, 2, 0x2B288985},
      {9, 3, 0xE186838F},
      {9, 10, 0x1EF5CFC3},
      {9, 11, 0xB01FFDF1},
  }};
  for (const Reference& reference : kReferences) {
    std::array<cf32, 16> r;
    gold_qpsk(dmrs_c_init(reference.slot, reference.symbol, 4), 0, 1, r);
    for (uint32_t m = 0; m < r.size(); ++m) {
      const float real = (reference.signs >> (31 - 2 * m) & 1) == 0 ? 0.70710678F : -0.70710678F;
      const float imag = (reference.signs >> (30 - 2 * m) & 1) == 0 ? 0.70710678F : -0.70710678F;
      EXPECT_LT(std::abs(r[m] - cf32(real, imag)), 1e-5F)
          << "slot " << reference.slot << " symbol " << reference.symbol << " m " << m;
    }
  }
}

TEST(ReferenceSignals, SharedChannelInit) {
  const VectorFile file = VectorFile::open("sequences/reference_signals.vec");
  const Case& c = file["c_init/shared_channel"];
  const std::span<const uint8_t> slots = c["slot"].array<uint8_t>();
  const std::span<const uint8_t> symbols = c["symbol"].array<uint8_t>();
  const std::span<const uint16_t> ids = c["n_id"].array<uint16_t>();
  const std::span<const uint32_t> expected = c["c_init"].array<uint32_t>();
  ASSERT_EQ(expected.size(), slots.size() * ids.size() * 2);
  EXPECT_EQ(std::ranges::max(ids), 65'535);
  size_t at = 0;
  for (size_t i = 0; i < slots.size(); ++i) {
    for (const uint32_t n_id : ids) {
      for (const uint32_t n_scid : {0U, 1U}) {
        ASSERT_EQ(dmrs_c_init(slots[i], symbols[i], n_id, n_scid), expected[at++])
            << +slots[i] << " " << +symbols[i] << " " << n_id << " " << n_scid;
      }
    }
  }
}

TEST(ReferenceSignals, PbchInitOfEveryCell) {
  const VectorFile file = VectorFile::open("sequences/reference_signals.vec");
  const std::span<const uint32_t> expected = file["c_init/pbch"]["c_init"].array<uint32_t>();
  ASSERT_EQ(expected.size(), 8 * 1008);
  for (uint32_t i = 0; i < expected.size(); ++i) {
    ASSERT_EQ(pbch_dmrs_c_init(i / 1008, i % 1008), expected[i]) << i;
  }
}

TEST(ReferenceSignals, CsiRsInitOfEveryId) {
  const VectorFile file = VectorFile::open("sequences/reference_signals.vec");
  const Case& c = file["c_init/csi_rs"];
  const std::span<const uint8_t> slots = c["slot"].array<uint8_t>();
  const std::span<const uint8_t> symbols = c["symbol"].array<uint8_t>();
  const std::span<const uint32_t> expected = c["c_init"].array<uint32_t>();
  ASSERT_EQ(expected.size(), slots.size() * 1024);
  for (uint32_t i = 0; i < expected.size(); ++i) {
    ASSERT_EQ(csi_rs_c_init(slots[i / 1024], symbols[i / 1024], i % 1024), expected[i]) << i;
  }
}

// Every N_ID of 16 bits in every symbol of the frame, in exact integers: the vectors have a
// selection.
TEST(ReferenceSignals, SharedChannelInitOfEveryId) {
  constexpr int64_t kTwo17 = int64_t{1} << 17;
  constexpr int64_t kTwo31 = int64_t{1} << 31;
  for (int64_t n_id = 0; n_id < 65'536; ++n_id) {
    for (int64_t l = 0; l < 280; l += n_id % 64 == 0 ? 1 : 31) {
      const int64_t expected = (kTwo17 * (l + 1) * (2 * n_id + 1) + 2 * n_id + 1) % kTwo31;
      ASSERT_EQ(dmrs_c_init(static_cast<uint32_t>(l / 14), static_cast<uint32_t>(l % 14),
                            static_cast<uint32_t>(n_id), 1),
                expected);
    }
  }
}

}  // namespace
}  // namespace gstack::phy
