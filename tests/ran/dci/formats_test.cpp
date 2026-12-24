#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "common/rt/guard.h"
#include "ran/mac/dci/dci.h"
#include "tests/ran/dci/test_config.h"

namespace gstack::ran {
namespace {

using test::cell_config;
using test::ue_config;

// 20 and 40 MHz with fallback DCIs in the UE-specific search space as well. That changes neither
// css nor 0_1 and 1_1 (sizes_test.cpp).
const DciSizes kNarrow = dci_sizes(cell_config(51), ue_config(), true).value();
const DciSizes kWide = dci_sizes(cell_config(106), ue_config(), true).value();

// Bit strings are written by hand from the field lists of TS 38.212 V17.13.0 7.3.1.1 and 7.3.1.2:
// one group for each field, the first field first, its most significant bit first (7.3.1).
std::string plain(std::string_view groups) {
  std::string bits(groups);
  bits.erase(std::remove(bits.begin(), bits.end(), ' '), bits.end());
  return bits;
}

DciPayload payload_of(std::string_view groups) {
  const std::string bits = plain(groups);
  DciPayload payload{.n_bits = static_cast<uint16_t>(bits.size()), .bits = {}};
  for (size_t i = 0; i < bits.size(); ++i) {
    if (bits[i] == '1') {
      payload.bits.at(i / 8) = static_cast<uint8_t>(payload.bits.at(i / 8) | 0x80U >> i % 8);
    }
  }
  return payload;
}

std::string text_of(const std::optional<DciPayload>& payload) {
  if (!payload) {
    return "nothing";
  }
  std::string bits;
  for (size_t i = 0; i < 8 * payload->bits.size(); ++i) {
    bits += (payload->bits.at(i / 8) >> (7 - i % 8) & 1) != 0 ? '1' : '0';
  }
  EXPECT_EQ(bits.find('1', payload->n_bits), std::string::npos) << "ones after the payload";
  return bits.substr(0, payload->n_bits);
}

template <class Layout, class Dci>
using Pack = std::optional<DciPayload> (*)(const Layout&, const Dci&) noexcept;
template <class Layout, class Dci>
using Unpack = std::optional<Dci> (*)(const Layout&, const DciPayload&) noexcept;

template <class Layout, class Dci>
void check(Pack<Layout, Dci> pack, Unpack<Layout, Dci> unpack, const Layout& layout, const Dci& dci,
           std::string_view groups) {
  SCOPED_TRACE(groups);
  const DciPayload payload = payload_of(groups);
  ASSERT_EQ(payload.n_bits, layout.payload_bits);
  const auto [packed, unpacked] = [&] {
    const rt::RtScope scope;
    return std::pair(pack(layout, dci), unpack(layout, payload));
  }();
  EXPECT_EQ(text_of(packed), plain(groups));
  EXPECT_TRUE(unpacked == dci);
}

// === 1_0 =====================================================================================
// RIV, TS 38.214 V17.16.0 5.1.2.2.2, N = 48 (CORESET 0): 48 (L - 1) + S if L <= 25, otherwise
// 48 (49 - L) + 47 - S; 11 bits.

TEST(Dci10Si, HasTheFieldsOfTheStandard) {
  // FDRA, TDRA, VRB-to-PRB, MCS, RV, system information indicator, 15 reserved bits
  // 48 RBs from 0: 48 * 1 + 47 = 95
  check(pack_1_0_si, unpack_1_0_si, kNarrow.css,
        Dci10Si{.pdsch = {.rb = {0, 48}, .time_alloc = 0, .vrb_interleaved = false, .mcs = 5},
                .rv = 0,
                .other_si = false},
        "00001011111 0000 0 00101 00 0 000000000000000");
  // 10 RBs from 3: 48 * 9 + 3 = 435
  check(pack_1_0_si, unpack_1_0_si, kWide.css,
        Dci10Si{.pdsch = {.rb = {3, 10}, .time_alloc = 1, .vrb_interleaved = false, .mcs = 9},
                .rv = 2,
                .other_si = true},
        "00110110011 0001 0 01001 10 1 000000000000000");
}

TEST(Dci10Ra, HasTheFieldsOfTheStandard) {
  // FDRA, TDRA, VRB-to-PRB, MCS, TB scaling, 16 reserved bits (no LSBs of SFN)
  // 30 RBs from 0: 48 * 19 + 47 = 959
  check(pack_1_0_ra, unpack_1_0_ra, kNarrow.css,
        Dci10Ra{.pdsch = {.rb = {0, 30}, .time_alloc = 1, .vrb_interleaved = false, .mcs = 0},
                .tb_scaling = phy::kTbScalingQuarter},
        "01110111111 0001 0 00000 10 0000000000000000");
  // 8 RBs from 40: 48 * 7 + 40 = 376
  check(pack_1_0_ra, unpack_1_0_ra, kWide.css,
        Dci10Ra{.pdsch = {.rb = {40, 8}, .time_alloc = 0, .vrb_interleaved = true, .mcs = 3},
                .tb_scaling = phy::kTbScalingHalf},
        "00101111000 0000 1 00011 01 0000000000000000");
}

TEST(Dci10Paging, HasTheFieldsOfTheStandard) {
  // Short messages indicator, short messages, FDRA, TDRA, VRB-to-PRB, MCS, TB scaling, 6 reserved
  // bits (no TRS availability indication)
  // 20 RBs from 5: 48 * 19 + 5 = 917
  const PdschAlloc pdsch{.rb = {5, 20}, .time_alloc = 1, .vrb_interleaved = false, .mcs = 4};
  check(pack_1_0_paging, unpack_1_0_paging, kNarrow.css,
        Dci10Paging{.has_short_message = false,
                    .has_scheduling = true,
                    .short_message = 0,
                    .pdsch = pdsch,
                    .tb_scaling = phy::kTbScalingQuarter},
        "01 00000000 01110010101 0001 0 00100 10 000000");
  // systemInfoModification, bit 1 of TS 38.331 V17.18.0 Table 6.5-1
  check(pack_1_0_paging, unpack_1_0_paging, kWide.css,
        Dci10Paging{.has_short_message = true,
                    .has_scheduling = true,
                    .short_message = 0x80,
                    .pdsch = pdsch,
                    .tb_scaling = phy::kTbScalingHalf},
        "11 10000000 01110010101 0001 0 00100 01 000000");
  check(pack_1_0_paging, unpack_1_0_paging, kWide.css,
        Dci10Paging{.has_short_message = true,
                    .has_scheduling = false,
                    .short_message = 0x40,
                    .pdsch = {},
                    .tb_scaling = 0},
        "10 01000000 00000000000 0000 0 00000 00 000000");
}

TEST(Dci10Paging, LeavesReservedFieldsZero) {
  Dci10Paging dci{.has_short_message = true,
                  .has_scheduling = false,
                  .short_message = 0x80,
                  .pdsch = {.rb = {5, 20}, .time_alloc = 1, .vrb_interleaved = true, .mcs = 4},
                  .tb_scaling = 1};
  EXPECT_EQ(text_of(pack_1_0_paging(kNarrow.css, dci)),
            plain("10 10000000 00000000000 0000 0 00000 00 000000"));
  dci.has_short_message = false;
  EXPECT_FALSE(pack_1_0_paging(kNarrow.css, dci));  // indicator 00 is reserved
  dci.has_scheduling = true;
  EXPECT_EQ(text_of(pack_1_0_paging(kNarrow.css, dci)),
            plain("01 00000000 01110010101 0001 1 00100 01 000000"));
  // A UE does not read what is reserved.
  EXPECT_FALSE(
      unpack_1_0_paging(kNarrow.css, payload_of("00 10000000 01110010101 0001 1 00100 01 000000")));
  const auto message =
      unpack_1_0_paging(kNarrow.css, payload_of("10 10000000 11111111111 0001 1 00100 01 000000"));
  ASSERT_TRUE(message);
  EXPECT_EQ(message->short_message, 0x80);
  EXPECT_TRUE(message->pdsch == PdschAlloc{});
  const auto scheduling =
      unpack_1_0_paging(kNarrow.css, payload_of("01 11111111 01110010101 0001 1 00100 01 000000"));
  ASSERT_TRUE(scheduling);
  EXPECT_EQ(scheduling->short_message, 0);
}

TEST(Dci10, HasTheFieldsOfTheStandard) {
  // Identifier, FDRA, TDRA, VRB-to-PRB, MCS, NDI, RV, HARQ process, DAI, TPC, PUCCH resource,
  // PDSCH-to-HARQ_feedback timing
  // TC-RNTI (Msg4), 12 RBs from 8: 48 * 11 + 8 = 536; the DAI is reserved
  check(pack_1_0, unpack_1_0, kNarrow.css,
        Dci10{.pdsch = {.rb = {8, 12}, .time_alloc = 0, .vrb_interleaved = false, .mcs = 2},
              .ndi = true,
              .rv = 0,
              .harq_id = 0,
              .dai = 0,
              .tpc = 1,
              .pucch_resource = 2,
              .harq_timing = 7},
        "1 01000011000 0000 0 00010 1 00 0000 00 01 010 111");
  // C-RNTI in a common search space, 47 RBs from 1: 48 * 2 + 46 = 142
  const Dci10 dci{.pdsch = {.rb = {1, 47}, .time_alloc = 1, .vrb_interleaved = true, .mcs = 27},
                  .ndi = false,
                  .rv = 3,
                  .harq_id = 10,
                  .dai = 2,
                  .tpc = 3,
                  .pucch_resource = 5,
                  .harq_timing = 4};
  check(pack_1_0, unpack_1_0, kWide.css, dci, "1 00010001110 0001 1 11011 0 11 1010 10 11 101 100");
  // C-RNTI in a UE-specific search space. 20 MHz: N = 51, 51 RBs from 0: 51 * 1 + 50 = 101
  Dci10 uss = dci;
  uss.pdsch.rb = {0, 51};
  check(pack_1_0, unpack_1_0, *kNarrow.uss, uss,
        "1 00001100101 0001 1 11011 0 11 1010 10 11 101 100");
  // 40 MHz: the size for CORESET 0, K = 2; 60 RBs from 10: S' = 5, L' = 30: 48 * 19 + 42 = 954
  uss.pdsch.rb = {10, 60};
  check(pack_1_0, unpack_1_0, *kWide.uss, uss,
        "1 01110111010 0001 1 11011 0 11 1010 10 11 101 100");
}

TEST(PdcchOrder, HasTheFieldsOfTheStandard) {
  // Identifier, FDRA of all ones, preamble index, UL/SUL, SS/PBCH index, PRACH mask index, 10
  // reserved bits
  check(pack_pdcch_order, unpack_pdcch_order, kNarrow.css,
        PdcchOrder{.preamble_index = 0, .ssb_index = 0, .prach_mask_index = 0},
        "1 11111111111 000000 0 000000 0000 0000000000");
  check(pack_pdcch_order, unpack_pdcch_order, kWide.css,
        PdcchOrder{.preamble_index = 33, .ssb_index = 2, .prach_mask_index = 5},
        "1 11111111111 100001 0 000010 0101 0000000000");
  // No assignment is mistaken for an order and no order for an assignment.
  EXPECT_FALSE(
      unpack_1_0(kNarrow.css, payload_of("1 11111111111 000000 0 000000 0000 0000000000")));
  EXPECT_FALSE(unpack_pdcch_order(
      kNarrow.css, payload_of("1 01000011000 0000 0 00010 1 00 0000 00 01 010 111")));
}

// === 0_0 =====================================================================================

TEST(Dci00, HasTheFieldsOfTheStandard) {
  // Identifier, FDRA, TDRA, frequency hopping flag, MCS, NDI, RV, HARQ process, TPC, padding
  // TC-RNTI (Msg3 again), N = 51, 2 RBs from 4: 51 * 1 + 4 = 55; NDI and process are reserved
  check(
      pack_0_0, unpack_0_0, kNarrow.css,
      Dci00{.rb = {4, 2}, .time_alloc = 3, .mcs = 0, .ndi = false, .rv = 2, .harq_id = 0, .tpc = 1},
      "0 00000110111 0011 0 00000 0 10 0000 01 00000000");
  // C-RNTI, N = 106, 98 RBs from 4: 106 * 9 + 101 = 1055
  const Dci00 dci{
      .rb = {4, 98}, .time_alloc = 6, .mcs = 28, .ndi = true, .rv = 0, .harq_id = 15, .tpc = 2};
  const std::string_view bits = "0 0010000011111 0110 0 11100 1 00 1111 10 000000";
  check(pack_0_0, unpack_0_0, kWide.css, dci, bits);
  check(pack_0_0, unpack_0_0, *kWide.uss, dci, bits);  // the initial UL BWP is the active one
}

TEST(Dci00, SaysOnlyWhatACutFrequencyFieldCanHold) {
  // 6 RBs in CORESET 0 and 273 in the UL BWP: 13 of 16 bits are left (sizes_test.cpp).
  const FallbackDci css = css_fallback_dci(cell_config(273, 6)).value();
  Dci00 dci{.rb = {1, 31},  // 273 * 30 + 1 = 8191
            .time_alloc = 2,
            .mcs = 17,
            .ndi = true,
            .rv = 1,
            .harq_id = 6,
            .tpc = 1};
  check(pack_0_0, unpack_0_0, css, dci, "0 1111111111111 0010 0 10001 1 01 0110 01");
  int n_packed = 0, n_encodable = 0;
  for (int length = 1; length <= 273; ++length) {
    for (int start = 0; start + length <= 273; ++start) {
      const int riv =
          length <= 137 ? 273 * (length - 1) + start : 273 * (274 - length) + 272 - start;
      dci.rb = {static_cast<uint16_t>(start), static_cast<uint16_t>(length)};
      const auto payload = pack_0_0(css, dci);
      ASSERT_EQ(payload.has_value(), riv < 8192) << start << ' ' << length;
      n_encodable += riv < 8192 ? 1 : 0;
      if (payload) {
        ++n_packed;
        ASSERT_TRUE(unpack_0_0(css, *payload) == dci);
      }
    }
  }
  EXPECT_EQ(n_packed, 8192);
  EXPECT_EQ(n_packed, n_encodable);
}

// === 0_1 =====================================================================================

TEST(Dci01, HasTheFieldsOfTheStandard) {
  // Identifier, FDRA, TDRA, MCS, NDI, RV, HARQ process, 1st DAI, TPC, antenna ports, SRS request,
  // DMRS sequence initialization, UL-SCH indicator
  // N = 51, 43 RBs from 4: 51 * 9 + 46 = 505
  check(pack_0_1, unpack_0_1, kNarrow.dci_0_1,
        Dci01{.rb = {4, 43},
              .time_alloc = 7,
              .mcs = 27,
              .ndi = true,
              .rv = 0,
              .harq_id = 9,
              .dai = 2,
              .tpc = 1,
              .antenna_ports = 2,
              .n_scid = 0},
        "0 00111111001 111 11011 1 00 1001 10 01 010 00 0 1");
  // N = 106, 86 RBs from 16: 106 * 21 + 89 = 2315
  check(pack_0_1, unpack_0_1, kWide.dci_0_1,
        Dci01{.rb = {16, 86},
              .time_alloc = 2,
              .mcs = 5,
              .ndi = false,
              .rv = 3,
              .harq_id = 4,
              .dai = 3,
              .tpc = 0,
              .antenna_ports = 3,
              .n_scid = 1},
        "0 0100100001011 010 00101 0 11 0100 11 00 011 00 1 1");
}

TEST(Dci01, FollowsTheConfiguration) {
  // One time allocation: no field. DMRS type 2: 4 bits of antenna ports.
  const Dci01 dci{.rb = {4, 43},
                  .time_alloc = 0,
                  .mcs = 27,
                  .ndi = true,
                  .rv = 0,
                  .harq_id = 9,
                  .dai = 2,
                  .tpc = 1,
                  .antenna_ports = 11,
                  .n_scid = 0};
  check(pack_0_1, unpack_0_1, dci_sizes(cell_config(51), ue_config(2, 1, 8, 1, 2)).value().dci_0_1,
        dci, "0 00111111001 11011 1 00 1001 10 01 1011 00 0 1");
  // 4 time allocations at 106 RBs: 2 bits, 39 in all, the size of 1_0. Fallback DCIs in a
  // UE-specific search space do not have 39 but 28 + 13 = 41 bits, so nothing is appended.
  // With DMRS type 2 and 8 allocations the format has 41 bits itself: one bit of padding, taken
  // back in step 4A since 39, 41, 42 and 44 would be 4 sizes.
  EXPECT_EQ(dci_sizes(cell_config(106), ue_config(2, 4), true).value().dci_0_1.payload_bits, 39);
  EXPECT_EQ(
      dci_sizes(cell_config(106), ue_config(2, 8, 8, 1, 2), true).value().dci_0_1.payload_bits, 41);
}

TEST(Dci01, EndsWithThePaddingOfStep2) {
  // 20 MHz, 5 to 8 time allocations and DMRS type 2: 39 bits, as many as 1_0 in the UE-specific
  // search space.
  const Dci01Layout layout =
      dci_sizes(cell_config(51), ue_config(2, 5, 8, 1, 2), true).value().dci_0_1;
  EXPECT_EQ(dci_sizes(cell_config(51), ue_config(2, 5, 8, 1, 2)).value().dci_0_1.payload_bits, 39);
  check(pack_0_1, unpack_0_1, layout,
        Dci01{.rb = {4, 43},
              .time_alloc = 4,
              .mcs = 27,
              .ndi = true,
              .rv = 0,
              .harq_id = 9,
              .dai = 2,
              .tpc = 1,
              .antenna_ports = 11,
              .n_scid = 0},
        "0 00111111001 100 11011 1 00 1001 10 01 1011 00 0 1 0");
}

// === 1_1 =====================================================================================

TEST(Dci11, HasTheFieldsOfTheStandard) {
  // Identifier, FDRA, TDRA, MCS, NDI, RV, HARQ process, DAI, TPC, PUCCH resource,
  // PDSCH-to-HARQ_feedback timing, antenna ports, SRS request, DMRS sequence initialization
  // N = 51, 51 RBs from 0: 51 * 1 + 50 = 101
  check(pack_1_1, unpack_1_1, kNarrow.dci_1_1,
        Dci11{.rb = {0, 51},
              .time_alloc = 0,
              .mcs = 27,
              .ndi = true,
              .rv = 0,
              .harq_id = 5,
              .dai = 1,
              .tpc = 2,
              .pucch_resource = 1,
              .harq_timing = 3,
              .antenna_ports = 3,
              .n_scid = 0},
        "1 00001100101 0 11011 1 00 0101 01 10 001 011 0011 00 0");
  // N = 106, 43 RBs from 63: 106 * 42 + 63 = 4515
  check(pack_1_1, unpack_1_1, kWide.dci_1_1,
        Dci11{.rb = {63, 43},
              .time_alloc = 1,
              .mcs = 20,
              .ndi = false,
              .rv = 1,
              .harq_id = 15,
              .dai = 0,
              .tpc = 3,
              .pucch_resource = 7,
              .harq_timing = 0,
              .antenna_ports = 4,
              .n_scid = 1},
        "1 1000110100011 1 10100 0 01 1111 00 11 111 000 0100 00 1");
}

TEST(Dci11, FollowsTheConfiguration) {
  // One time allocation: no field. 3 values of K1: 2 bits. DMRS type 2: 5 bits of antenna ports.
  check(pack_1_1, unpack_1_1, dci_sizes(cell_config(51), ue_config(1, 8, 3, 2)).value().dci_1_1,
        Dci11{.rb = {0, 51},
              .time_alloc = 0,
              .mcs = 27,
              .ndi = true,
              .rv = 0,
              .harq_id = 5,
              .dai = 1,
              .tpc = 2,
              .pucch_resource = 1,
              .harq_timing = 2,
              .antenna_ports = 19,
              .n_scid = 0},
        "1 00001100101 11011 1 00 0101 01 10 001 10 10011 00 0");
}

// === Values that a format cannot carry =======================================================

template <class Layout, class Dci, class Change>
void expect_rejected(Pack<Layout, Dci> pack, const Layout& layout, Dci dci, Change change) {
  EXPECT_TRUE(pack(layout, dci));
  change(dci);
  const std::optional<DciPayload> packed = [&] {
    const rt::RtScope scope;
    return pack(layout, dci);
  }();
  EXPECT_FALSE(packed);
}

TEST(Pack, RejectsWhatDoesNotFit) {
  const Dci00 dci00{
      .rb = {0, 1}, .time_alloc = 15, .mcs = 31, .ndi = true, .rv = 3, .harq_id = 15, .tpc = 3};
  const auto reject00 = [&](auto change) { expect_rejected(pack_0_0, kNarrow.css, dci00, change); };
  reject00([](Dci00& d) { d.rb = {0, 0}; });
  reject00([](Dci00& d) { d.rb = {50, 2}; });
  reject00([](Dci00& d) { d.time_alloc = 16; });
  reject00([](Dci00& d) { d.mcs = 32; });
  reject00([](Dci00& d) { d.rv = 4; });
  reject00([](Dci00& d) { d.harq_id = 16; });
  reject00([](Dci00& d) { d.tpc = 4; });

  const Dci01 dci01{.rb = {0, 1},
                    .time_alloc = 7,
                    .mcs = 31,
                    .ndi = true,
                    .rv = 3,
                    .harq_id = 15,
                    .dai = 3,
                    .tpc = 3,
                    .antenna_ports = 7,
                    .n_scid = 1};
  const auto reject01 = [&](auto change) {
    expect_rejected(pack_0_1, kNarrow.dci_0_1, dci01, change);
  };
  reject01([](Dci01& d) { d.rb = {51, 1}; });
  reject01([](Dci01& d) { d.time_alloc = 8; });
  reject01([](Dci01& d) { d.mcs = 32; });
  reject01([](Dci01& d) { d.rv = 4; });
  reject01([](Dci01& d) { d.harq_id = 16; });
  reject01([](Dci01& d) { d.dai = 4; });
  reject01([](Dci01& d) { d.tpc = 4; });
  reject01([](Dci01& d) { d.antenna_ports = 8; });
  reject01([](Dci01& d) { d.n_scid = 2; });

  const Dci10 dci10{.pdsch = {.rb = {0, 1}, .time_alloc = 15, .vrb_interleaved = true, .mcs = 31},
                    .ndi = true,
                    .rv = 3,
                    .harq_id = 15,
                    .dai = 3,
                    .tpc = 3,
                    .pucch_resource = 7,
                    .harq_timing = 7};
  const auto reject10 = [&](auto change) { expect_rejected(pack_1_0, kNarrow.css, dci10, change); };
  reject10([](Dci10& d) { d.pdsch.rb = {0, 49}; });
  reject10([](Dci10& d) { d.pdsch.time_alloc = 16; });
  reject10([](Dci10& d) { d.pdsch.mcs = 32; });
  reject10([](Dci10& d) { d.rv = 4; });
  reject10([](Dci10& d) { d.harq_id = 16; });
  reject10([](Dci10& d) { d.dai = 4; });
  reject10([](Dci10& d) { d.tpc = 4; });
  reject10([](Dci10& d) { d.pucch_resource = 8; });
  reject10([](Dci10& d) { d.harq_timing = 8; });

  const Dci11 dci11{.rb = {0, 1},
                    .time_alloc = 1,
                    .mcs = 31,
                    .ndi = true,
                    .rv = 3,
                    .harq_id = 15,
                    .dai = 3,
                    .tpc = 3,
                    .pucch_resource = 7,
                    .harq_timing = 7,
                    .antenna_ports = 15,
                    .n_scid = 1};
  const auto reject11 = [&](auto change) {
    expect_rejected(pack_1_1, kNarrow.dci_1_1, dci11, change);
  };
  reject11([](Dci11& d) { d.rb = {0, 52}; });
  reject11([](Dci11& d) { d.time_alloc = 2; });
  reject11([](Dci11& d) { d.mcs = 32; });
  reject11([](Dci11& d) { d.rv = 4; });
  reject11([](Dci11& d) { d.harq_id = 16; });
  reject11([](Dci11& d) { d.dai = 4; });
  reject11([](Dci11& d) { d.tpc = 4; });
  reject11([](Dci11& d) { d.pucch_resource = 8; });
  reject11([](Dci11& d) { d.harq_timing = 8; });
  reject11([](Dci11& d) { d.antenna_ports = 16; });
  reject11([](Dci11& d) { d.n_scid = 2; });

  const PdschAlloc pdsch = dci10.pdsch;
  expect_rejected(pack_1_0_si, kNarrow.css, Dci10Si{.pdsch = pdsch, .rv = 3, .other_si = true},
                  [](Dci10Si& d) { d.rv = 4; });
  expect_rejected(pack_1_0_ra, kNarrow.css, Dci10Ra{.pdsch = pdsch, .tb_scaling = 3},
                  [](Dci10Ra& d) { d.tb_scaling = 4; });
  expect_rejected(pack_1_0_paging, kNarrow.css,
                  Dci10Paging{.has_short_message = true,
                              .has_scheduling = true,
                              .short_message = 0xFF,
                              .pdsch = pdsch,
                              .tb_scaling = 3},
                  [](Dci10Paging& d) { d.tb_scaling = 4; });
  const PdcchOrder order{.preamble_index = 63, .ssb_index = 63, .prach_mask_index = 15};
  expect_rejected(pack_pdcch_order, kNarrow.css, order,
                  [](PdcchOrder& d) { d.preamble_index = 64; });
  expect_rejected(pack_pdcch_order, kNarrow.css, order, [](PdcchOrder& d) { d.ssb_index = 64; });
  expect_rejected(pack_pdcch_order, kNarrow.css, order,
                  [](PdcchOrder& d) { d.prach_mask_index = 16; });
}

TEST(Unpack, RejectsAnotherFormat) {
  // Size
  EXPECT_FALSE(unpack_0_0(kNarrow.css, DciPayload{.n_bits = 38, .bits = {}}));
  EXPECT_FALSE(unpack_1_0_si(kNarrow.css, DciPayload{.n_bits = 40, .bits = {}}));
  EXPECT_FALSE(unpack_1_0_ra(kNarrow.css, DciPayload{.n_bits = 0, .bits = {}}));
  EXPECT_FALSE(unpack_1_0_paging(kNarrow.css,
                                 payload_of("01 00000000 01110010101 0001 0 00100 10 0000000")));
  EXPECT_FALSE(unpack_0_1(kNarrow.dci_0_1, DciPayload{.n_bits = 39, .bits = {}}));
  EXPECT_FALSE(unpack_1_1(kNarrow.dci_1_1, DciPayload{.n_bits = 44, .bits = {}}));
  // Identifier
  EXPECT_FALSE(
      unpack_0_0(kNarrow.css, payload_of("1 00000110111 0011 0 00000 0 10 0000 01 00000000")));
  EXPECT_FALSE(
      unpack_1_0(kNarrow.css, payload_of("0 01000011000 0000 0 00010 1 00 0000 00 01 010 111")));
  EXPECT_FALSE(unpack_0_1(kNarrow.dci_0_1,
                          payload_of("1 00111111001 111 11011 1 00 1001 10 01 010 00 0 1")));
  EXPECT_FALSE(unpack_1_1(kNarrow.dci_1_1,
                          payload_of("0 00001100101 0 11011 1 00 0101 01 10 001 011 0011 00 0")));
  // RIV: 1176 for 48 RBs, 1326 for 51 RBs
  EXPECT_FALSE(
      unpack_1_0(kNarrow.css, payload_of("1 10010011000 0000 0 00010 1 00 0000 00 01 010 111")));
  EXPECT_FALSE(
      unpack_0_0(kNarrow.css, payload_of("0 10100101110 0011 0 00000 0 10 0000 01 00000000")));
  // A hopping PUSCH, an SRS request, no UL-SCH: the gNB never sends them
  EXPECT_FALSE(
      unpack_0_0(kNarrow.css, payload_of("0 00000110111 0011 1 00000 0 10 0000 01 00000000")));
  EXPECT_FALSE(unpack_0_1(kNarrow.dci_0_1,
                          payload_of("0 00111111001 111 11011 1 00 1001 10 01 010 01 0 1")));
  EXPECT_FALSE(unpack_0_1(kNarrow.dci_0_1,
                          payload_of("0 00111111001 111 11011 1 00 1001 10 01 010 00 0 0")));
  EXPECT_FALSE(unpack_1_1(kNarrow.dci_1_1,
                          payload_of("1 00001100101 0 11011 1 00 0101 01 10 001 011 0011 10 0")));
}

TEST(Unpack, DoesNotReadReservedAndPaddingBits) {
  EXPECT_TRUE(
      unpack_1_0_si(kNarrow.css, payload_of("00001011111 0000 0 00101 00 0 111111111111111")) ==
      unpack_1_0_si(kNarrow.css, payload_of("00001011111 0000 0 00101 00 0 000000000000000")));
  EXPECT_TRUE(
      unpack_1_0_ra(kNarrow.css, payload_of("01110111111 0001 0 00000 10 1111111111111111")) ==
      unpack_1_0_ra(kNarrow.css, payload_of("01110111111 0001 0 00000 10 0000000000000000")));
  EXPECT_TRUE(
      unpack_0_0(kNarrow.css, payload_of("0 00000110111 0011 0 00000 0 10 0000 01 11111111")) ==
      unpack_0_0(kNarrow.css, payload_of("0 00000110111 0011 0 00000 0 10 0000 01 00000000")));
}

}  // namespace
}  // namespace gstack::ran
