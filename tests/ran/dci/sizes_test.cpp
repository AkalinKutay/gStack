#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <numeric>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

#include "common/rt/guard.h"
#include "ran/mac/dci/dci_sizes.h"
#include "tests/common/rt_guard/require.h"
#include "tests/ran/dci/test_config.h"

namespace gstack::ran {
namespace {

GSTACK_REQUIRE_RT_GUARD();

using test::cell_config;
using test::ue_config;

// --- A second computation of TS 38.212 V17.13.0 7.3.1, written from its text -----------------

int log2_ceil(int n) {
  int bits = 0;
  while ((1 << bits) < n) {
    ++bits;
  }
  return bits;
}
int riv_bits(int n_rb) { return log2_ceil(n_rb * (n_rb + 1) / 2); }

using Fields = std::vector<int>;  // widths in the order of the clause
int bits(const Fields& fields) { return std::accumulate(fields.begin(), fields.end(), 0); }

// 7.3.1.1.1: identifier, FDRA, TDRA, hopping flag, MCS, NDI, RV, HARQ process, TPC
Fields format_0_0(int fdra) { return {1, fdra, 4, 1, 5, 1, 2, 4, 2}; }
// 7.3.1.2.1, C-RNTI: identifier, FDRA, TDRA, VRB-to-PRB, MCS, NDI, RV, HARQ process, DAI, TPC,
// PUCCH resource, HARQ timing
Fields format_1_0(int fdra) { return {1, fdra, 4, 1, 5, 1, 2, 4, 2, 2, 3, 3}; }

struct BandAndLists {
  int coreset0, carrier, n_pdsch, n_pusch, n_k1, dl_dmrs, ul_dmrs;
};

// 7.3.1.1.2: identifier, FDRA, TDRA, MCS, NDI, RV, HARQ process, 1st DAI, TPC, antenna ports, SRS
// request, DMRS sequence initialization, UL-SCH indicator
Fields format_0_1(const BandAndLists& s) {
  return {
      1, riv_bits(s.carrier), log2_ceil(s.n_pusch), 5, 1, 2, 4, 2, 2, s.ul_dmrs == 1 ? 3 : 4, 2, 1,
      1};
}
// 7.3.1.2.2: identifier, FDRA, TDRA, MCS, NDI, RV, HARQ process, DAI, TPC, PUCCH resource, HARQ
// timing, antenna ports, SRS request, DMRS sequence initialization
Fields format_1_1(const BandAndLists& s) {
  return {1, riv_bits(s.carrier), log2_ceil(s.n_pdsch),   5, 1, 2, 4, 2, 2,
          3, log2_ceil(s.n_k1),   s.dl_dmrs == 1 ? 4 : 5, 2, 1};
}

struct Aligned {
  int css, css_ul_fdra, uss, uss_ul_fdra, uss_dl_fdra, f01, f11;
  bool step_2_padding, step_4;
};

// 7.3.1.0 for a UE that monitors 0_0 and 1_0 in a common and in a UE-specific search space, 0_1 and
// 1_1 in another UE-specific one.
Aligned align(const BandAndLists& s) {
  Aligned a{};
  // Aligns 0_0 to 1_0 by padding or truncation: steps 0 and 4A.
  const auto shorten = [](int dl_fdra, int ul_fdra, int& size, int& ul_out) {
    size = bits(format_1_0(dl_fdra));
    const int before = bits(format_0_0(ul_fdra));
    ul_out = before > size ? ul_fdra - (before - size) : ul_fdra;
  };
  shorten(riv_bits(s.coreset0), riv_bits(s.carrier), a.css, a.css_ul_fdra);
  // Step 1 pads whichever is shorter.
  a.uss_dl_fdra = a.uss_ul_fdra = riv_bits(s.carrier);
  a.uss = std::max(bits(format_0_0(a.uss_ul_fdra)), bits(format_1_0(a.uss_dl_fdra)));
  // Step 2
  a.f01 = bits(format_0_1(s));
  a.f11 = bits(format_1_1(s));
  const bool pad_01 = a.f01 == a.uss, pad_11 = a.f11 == a.uss;
  a.f01 += pad_01 ? 1 : 0;
  a.f11 += pad_11 ? 1 : 0;
  a.step_2_padding = pad_01 || pad_11;
  // Step 3
  if (std::set<int>{a.css, a.uss, a.f01, a.f11}.size() <= 3) {
    return a;
  }
  // Step 4A
  a.step_4 = true;
  a.f01 -= pad_01 ? 1 : 0;
  a.f11 -= pad_11 ? 1 : 0;
  a.uss_dl_fdra = riv_bits(s.coreset0);
  shorten(a.uss_dl_fdra, riv_bits(s.carrier), a.uss, a.uss_ul_fdra);
  return a;
}

// ---------------------------------------------------------------------------------------------

TEST(DciSizes, OfTheReferenceCells) {
  // By hand. FDRA: 48 RBs 1176 values, 11 bits; 51 RBs 1326, 11 bits; 106 RBs 5671, 13 bits.
  // 1_0: 28 + 11. 0_0 without padding: 20 + 11, 20 + 13.
  // 0_1: 24 + FDRA + 3 (8 time allocations). 1_1: 27 + FDRA + 1 (2 time allocations) + 3 (8 K1).
  struct Expected {
    uint16_t carrier, css, f01, f11;
    uint8_t ul_fdra;
  };
  for (const Expected& e : {Expected{51, 39, 38, 42, 11}, Expected{106, 39, 40, 44, 13}}) {
    SCOPED_TRACE(e.carrier);
    const CellConfig cell = cell_config(e.carrier);
    const UeL2Config ue = ue_config();
    const auto [common, sizes] = [&] {
      const rt::RtScope scope;
      return std::tuple(css_fallback_dci(cell), dci_sizes(cell, ue));
    }();
    ASSERT_TRUE(common);
    ASSERT_TRUE(sizes);
    for (const FallbackDci& css : {common.value(), sizes.value().css}) {
      EXPECT_EQ(css.payload_bits, e.css);
      EXPECT_EQ(css.dl.n_units, 48);
      EXPECT_EQ(css.dl.rbs_per_unit, 1);
      EXPECT_EQ(css.dl.bits, 11);
      EXPECT_EQ(css.ul.n_units, e.carrier);
      EXPECT_EQ(css.ul.rbs_per_unit, 1);
      EXPECT_EQ(css.ul.bits, e.ul_fdra);
    }
    EXPECT_FALSE(sizes.value().uss.has_value());
    EXPECT_EQ(sizes.value().dci_0_1.payload_bits, e.f01);
    EXPECT_EQ(sizes.value().dci_1_1.payload_bits, e.f11);
    EXPECT_EQ((std::set<int>{e.css, e.f01, e.f11}.size()), 3U);
  }
}

TEST(DciSizes, WithFallbackInTheUeSpecificSearchSpace) {
  // 20 MHz: 1_0 has 39 bits in both. 40 MHz: 28 + 13 = 41 would be the fourth size next to 39, 40
  // and 44, so step 4A takes the size for CORESET 0; K = 2 is the largest of 1, 2, 4, 8 up to
  // 106 / 48.
  const auto narrow = dci_sizes(cell_config(51), ue_config(), true);
  ASSERT_TRUE(narrow && narrow.value().uss);
  EXPECT_EQ(narrow.value().uss->payload_bits, 39);
  EXPECT_EQ(narrow.value().uss->dl.n_units, 51);
  EXPECT_EQ(narrow.value().uss->dl.rbs_per_unit, 1);
  const auto wide = dci_sizes(cell_config(106), ue_config(), true);
  ASSERT_TRUE(wide && wide.value().uss);
  EXPECT_EQ(wide.value().uss->payload_bits, 39);
  EXPECT_EQ(wide.value().uss->dl.n_units, 48);
  EXPECT_EQ(wide.value().uss->dl.rbs_per_unit, 2);
  EXPECT_EQ(wide.value().uss->dl.bits, 11);
  EXPECT_EQ(wide.value().uss->ul.n_units, 106);
  EXPECT_EQ(wide.value().uss->ul.bits, 13);
  EXPECT_EQ(wide.value().dci_0_1.payload_bits, 40);
  EXPECT_EQ(wide.value().dci_1_1.payload_bits, 44);
}

TEST(DciSizes, FollowTheStepsForEveryConfiguration) {
  int n_padded = 0, n_step_4 = 0;
  for (const int coreset0 : {24, 48, 96}) {
    // Bandwidths of TS 38.104 V17.23.0 Table 5.3.2-1 at 30 kHz
    for (const int carrier : {24, 38, 51, 65, 78, 92, 106, 119, 133, 162, 189, 217, 245, 273}) {
      for (int lists = 0; lists < 2 * 8 * 8; ++lists) {
        for (int dmrs = 0; dmrs < 4; ++dmrs) {
          const BandAndLists s{coreset0,           carrier,      lists % 2 + 1,   lists / 2 % 8 + 1,
                               lists / 16 % 8 + 1, dmrs % 2 + 1, dmrs / 2 % 2 + 1};
          if (carrier < coreset0) {
            continue;
          }
          SCOPED_TRACE(testing::Message()
                       << coreset0 << " of " << carrier << " RB, lists " << s.n_pdsch << ' '
                       << s.n_pusch << ' ' << s.n_k1 << ", DMRS " << s.dl_dmrs << ' ' << s.ul_dmrs);
          const CellConfig cell =
              cell_config(static_cast<uint16_t>(carrier), static_cast<uint8_t>(coreset0));
          const UeL2Config ue =
              ue_config(static_cast<size_t>(s.n_pdsch), static_cast<size_t>(s.n_pusch),
                        static_cast<size_t>(s.n_k1), static_cast<uint8_t>(s.dl_dmrs),
                        static_cast<uint8_t>(s.ul_dmrs));
          const auto [plain, full] = [&] {
            const rt::RtScope scope;
            return std::tuple(dci_sizes(cell, ue), dci_sizes(cell, ue, true));
          }();
          ASSERT_TRUE(plain && full && full.value().uss);
          const Aligned a = align(s);
          n_padded += a.step_2_padding ? 1 : 0;
          n_step_4 += a.step_4 ? 1 : 0;

          const DciSizes& p = plain.value();
          ASSERT_EQ(p.css.payload_bits, a.css);
          ASSERT_EQ(p.css.dl.bits, riv_bits(coreset0));
          ASSERT_EQ(p.css.ul.bits, a.css_ul_fdra);
          ASSERT_EQ(p.dci_0_1.payload_bits, bits(format_0_1(s)));
          ASSERT_EQ(p.dci_1_1.payload_bits, bits(format_1_1(s)));
          ASSERT_FALSE(p.uss);

          const DciSizes& f = full.value();
          const FallbackDci& uss = *f.uss;
          ASSERT_EQ(f.css.payload_bits, a.css);
          ASSERT_EQ(f.css.ul.bits, a.css_ul_fdra);
          ASSERT_EQ(uss.payload_bits, a.uss);
          ASSERT_EQ(uss.dl.bits, a.uss_dl_fdra);
          ASSERT_EQ(uss.ul.bits, a.uss_ul_fdra);
          ASSERT_EQ(f.dci_0_1.payload_bits, a.f01);
          ASSERT_EQ(f.dci_1_1.payload_bits, a.f11);
          int k = 1;
          while (a.step_4 && k < 8 && 2 * k * coreset0 <= carrier) {
            k *= 2;
          }
          ASSERT_EQ(uss.dl.rbs_per_unit, k);
          ASSERT_EQ(uss.dl.n_units, a.step_4 ? coreset0 : carrier);

          // What the UE does not expect after the last step.
          ASSERT_LE((std::set<int>{a.css, a.uss, a.f01, a.f11}.size()), 3U);
          ASSERT_NE(uss.payload_bits, f.dci_0_1.payload_bits);
          ASSERT_NE(uss.payload_bits, f.dci_1_1.payload_bits);
        }
      }
    }
  }
  EXPECT_GT(n_padded, 0);
  EXPECT_GT(n_step_4, 0);
}

TEST(DciSizes, CutTheFrequencyFieldOfAShorterFormat) {
  // No CORESET 0 of 24 RBs or more is small enough: 1_0 has at least 28 + 9 bits, 0_0 at most
  // 20 + 16. With 6 RBs 1_0 has 28 + 5 = 33 bits and 0_0 for 273 RBs 36, so 3 bits go.
  const auto css = css_fallback_dci(cell_config(273, 6));
  ASSERT_TRUE(css);
  EXPECT_EQ(css.value().payload_bits, 33);
  EXPECT_EQ(css.value().ul.n_units, 273);
  EXPECT_EQ(css.value().ul.bits, 13);
  const auto smallest = css_fallback_dci(cell_config(273, 24));
  ASSERT_TRUE(smallest);
  EXPECT_EQ(smallest.value().payload_bits, 37);
  EXPECT_EQ(smallest.value().ul.bits, 16);
}

TEST(DciSizes, RejectAnUnusableConfiguration) {
  const auto rejected = [](const CellConfig& cell, const UeL2Config& ue) {
    const auto sizes = dci_sizes(cell, ue);
    return !sizes && sizes.error().code == Errc::invalid_argument;
  };
  const CellConfig cell = cell_config(51);
  EXPECT_FALSE(rejected(cell, ue_config()));
  EXPECT_FALSE(rejected(cell_config(275), ue_config()));
  EXPECT_TRUE(rejected(cell_config(0), ue_config()));
  EXPECT_TRUE(rejected(cell_config(276), ue_config()));
  EXPECT_TRUE(rejected(cell_config(51, 0), ue_config()));
  EXPECT_TRUE(rejected(cell, ue_config(0)));
  EXPECT_TRUE(rejected(cell, ue_config(2, 0)));
  EXPECT_TRUE(rejected(cell, ue_config(2, 8, 0)));
  for (const uint8_t type : {uint8_t{0}, uint8_t{3}}) {
    EXPECT_TRUE(rejected(cell, ue_config(2, 8, 8, type)));
    EXPECT_TRUE(rejected(cell, ue_config(2, 8, 8, 1, type)));
  }
  EXPECT_FALSE(css_fallback_dci(cell_config(0)));
  EXPECT_FALSE(css_fallback_dci(cell_config(276)));
  EXPECT_FALSE(css_fallback_dci(cell_config(51, 0)));
}

// --- Resource indication value ---------------------------------------------------------------

TEST(Riv, IsABijectionForEveryBandwidth) {
  for (const int n : {1, 2, 3, 24, 48, 51, 96, 106, 273, 275}) {
    SCOPED_TRACE(n);
    const FreqField field{static_cast<uint16_t>(n), 1, static_cast<uint8_t>(riv_bits(n))};
    const int n_values = n * (n + 1) / 2;
    std::vector<bool> seen(static_cast<size_t>(n_values));
    for (int length = 1; length <= n; ++length) {
      for (int start = 0; start + length <= n; ++start) {
        const int expected =
            length - 1 <= n / 2 ? n * (length - 1) + start : n * (n - length + 1) + (n - 1 - start);
        const RbRange range{static_cast<uint16_t>(start), static_cast<uint16_t>(length)};
        const auto [riv, back] = [&] {
          const rt::RtScope scope;
          const auto value = to_riv(field, range);
          return std::pair(value, from_riv(field, value.value_or(0xFFFF)));
        }();
        ASSERT_TRUE(riv);
        ASSERT_EQ(*riv, static_cast<uint32_t>(expected));
        ASSERT_EQ(back, range);
        seen.at(*riv) = true;
      }
    }
    EXPECT_TRUE(std::all_of(seen.begin(), seen.end(), [](bool s) { return s; }));
    for (int riv = n_values; riv < 1 << field.bits; ++riv) {
      ASSERT_FALSE(from_riv(field, static_cast<uint32_t>(riv))) << riv;
    }
    EXPECT_FALSE(to_riv(field, {0, 0}));
    EXPECT_FALSE(to_riv(field, {0, static_cast<uint16_t>(n + 1)}));
    EXPECT_FALSE(to_riv(field, {static_cast<uint16_t>(n), 1}));
    EXPECT_FALSE(to_riv(field, {1, static_cast<uint16_t>(n)}));
  }
}

TEST(Riv, InACutFieldOnlyLeavesOutWhatNeedsTheLostBits) {
  // 13 bits for 273 RBs. 273 * 30 = 8190: 31 RBs fit only from RB 0 or 1. From the other end
  // 273 * (274 - L) + 272 - S < 8192 holds for 274 - L <= 29.
  const FreqField field = css_fallback_dci(cell_config(273, 6)).value().ul;
  EXPECT_EQ(to_riv(field, {243, 30}), 273U * 29 + 243);
  EXPECT_EQ(to_riv(field, {1, 31}), 8191U);
  EXPECT_FALSE(to_riv(field, {2, 31}));
  EXPECT_FALSE(to_riv(field, {0, 137}));
  EXPECT_FALSE(to_riv(field, {0, 244}));
  EXPECT_EQ(to_riv(field, {0, 245}), 273U * 29 + 272);
  EXPECT_EQ(to_riv(field, {0, 273}), 273U + 272);
  EXPECT_EQ(from_riv(field, 8191), (RbRange{1, 31}));
  EXPECT_FALSE(from_riv(field, 8192));  // valid for 273 RBs, but not in 13 bits
}

TEST(Riv, OfASizeForCoreset0CountsInUnits) {
  const FreqField field = dci_sizes(cell_config(106), ue_config(), true).value().uss->dl;
  // RB'start = 5, L' = 30 > 25: 48 * (48 - 30 + 1) + (47 - 5)
  EXPECT_EQ(to_riv(field, {10, 60}), 954U);
  EXPECT_EQ(from_riv(field, 954), (RbRange{10, 60}));
  EXPECT_EQ(to_riv(field, {0, 96}), 95U);
  EXPECT_EQ(from_riv(field, 95), (RbRange{0, 96}));
  EXPECT_FALSE(to_riv(field, {0, 98}));  // 49 units
  EXPECT_FALSE(to_riv(field, {1, 2}));
  EXPECT_FALSE(to_riv(field, {0, 1}));
  EXPECT_FALSE(to_riv(field, {0, 3}));
}

}  // namespace
}  // namespace gstack::ran
