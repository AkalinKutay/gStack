// Where UCI lies on a PUSCH: every case of tests/vectors/uplink/uci_mapping.vec (T3), which comes
// from an independent model of TS 38.212 V17.13.0 6.2.7 and 6.3.2.4, and the PDUs without answer.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <vector>

#include "phy/api/messages.h"
#include "phy/uplink/pusch_uci_layout.h"
#include "tests/phy/pusch/pusch_transmitter.h"
#include "tests/vectors/io/vector_file.h"

namespace gstack::phy {
namespace {

using detail::make_pusch_uci_layout;
using detail::PuschUciLayout;
using detail::PuschUciPart;
using detail::PuschUciRun;
using test::Owner;
using vectors::Case;
using vectors::VectorFile;

struct Placed {
  // By OFDM symbol and number of the element among those that carry PUSCH there.
  std::vector<std::vector<Owner>> owner, owner_rate_matched;
  std::vector<std::vector<int>> order;  // of an element in the coded bits of its part, else -1
};

// The runs spelled out as the header describes them.
Placed place(const PuschUciLayout& layout, std::span<const uint16_t> n_re) {
  Placed p;
  std::vector<std::vector<bool>> reserved;
  for (const uint16_t n : n_re) {
    p.owner.emplace_back(n, Owner::ul_sch);
    p.owner_rate_matched.emplace_back(n, Owner::ul_sch);
    p.order.emplace_back(n, -1);
    reserved.emplace_back(n, false);
  }
  const auto go = [&](PuschUciPart part, Owner owner, const auto& is_open, const auto& take) {
    int next = 0;
    for (const PuschUciRun& run : layout.runs) {
      if (run.part != part) {
        continue;
      }
      std::vector<size_t> open;
      for (size_t k = 0; k < n_re[run.symbol]; ++k) {
        if (is_open(run.symbol, k)) {
          open.push_back(k);
        }
      }
      for (size_t j = 0; j < run.count; ++j) {
        const size_t k = open.at(j * run.step);
        take(run.symbol, k);
        if (owner != Owner::none) {
          p.owner[run.symbol][k] = owner;
          p.order[run.symbol][k] = next++;
        }
      }
    }
    return static_cast<size_t>(next);
  };
  const auto reserve = [&](size_t l, size_t k) { reserved[l][k] = true; };
  const auto take_rate_matched = [&](Owner owner) {
    return [&p, owner](size_t l, size_t k) { p.owner_rate_matched[l][k] = owner; };
  };
  const auto is_free = [&](size_t l, size_t k) {
    return p.owner_rate_matched[l][k] == Owner::ul_sch;
  };
  go(
      PuschUciPart::Reserved, Owner::none, [](size_t, size_t) { return true; }, reserve);
  if (!layout.punctured) {
    EXPECT_EQ(go(PuschUciPart::Harq, Owner::harq, is_free, take_rate_matched(Owner::harq)),
              layout.n_harq);
  }
  EXPECT_EQ(go(
                PuschUciPart::Csi1, Owner::csi1,
                [&](size_t l, size_t k) { return is_free(l, k) && !reserved[l][k]; },
                take_rate_matched(Owner::csi1)),
            layout.n_csi1);
  EXPECT_EQ(go(PuschUciPart::Csi2, Owner::csi2, is_free, take_rate_matched(Owner::csi2)),
            layout.n_csi2);
  if (layout.punctured) {
    EXPECT_EQ(
        go(
            PuschUciPart::Harq, Owner::harq,
            [&](size_t l, size_t k) -> bool { return reserved[l][k]; }, [](size_t, size_t) {}),
        layout.n_harq);
  }
  return p;
}

TEST(PuschUciLayout, AllVectors) {
  const VectorFile file = VectorFile::open("uplink/uci_mapping.vec");
  size_t with_order = 0;
  for (const Case& c : file.cases()) {
    SCOPED_TRACE(std::string(c.name()));
    const auto field = [&](const char* name) { return c[name].integer(); };
    const auto n_symbols = static_cast<size_t>(field("n_symbols"));
    const auto width = static_cast<size_t>(12 * field("n_rb"));
    const bool one_group = field("n_cdm_groups_no_data") == 1;
    const auto dmrs = static_cast<uint32_t>(field("dmrs_symbol_mask"));
    std::vector<uint16_t> n_re;
    std::vector<uint16_t> n_open;
    for (size_t l = 0; l < n_symbols; ++l) {
      const bool has_dmrs = (dmrs >> l & 1) != 0;
      n_re.push_back(static_cast<uint16_t>(!has_dmrs ? width : one_group ? width / 2 : 0));
      n_open.push_back(has_dmrs ? uint16_t{0} : n_re.back());
    }
    PuschUci uci{};
    uci.harq_bits = static_cast<uint16_t>(field("harq_bits"));
    uci.csi1_bits = static_cast<uint16_t>(field("csi1_bits"));
    uci.csi2_bits = static_cast<uint16_t>(field("csi2_bits"));
    uci.beta_offset_harq = static_cast<uint8_t>(field("beta_offset_harq"));
    uci.beta_offset_csi1 = static_cast<uint8_t>(field("beta_offset_csi1"));
    uci.beta_offset_csi2 = static_cast<uint8_t>(field("beta_offset_csi2"));
    uci.alpha_scaling = static_cast<uint8_t>(field("alpha_scaling"));
    const bool hopping = field("freq_hopping") != 0;
    PuschUciLayout layout;
    ASSERT_TRUE(make_pusch_uci_layout(
        uci,
        {.n_open = n_open,
         .first_hop_symbols = static_cast<uint8_t>(hopping ? n_symbols / 2 : n_symbols),
         .code_block_bits = static_cast<uint32_t>(field("code_block_bits")),
         .qam_order = static_cast<uint8_t>(field("qam_order"))},
        layout));
    EXPECT_EQ(layout.n_harq, field("q_harq"));
    if (uci.harq_bits + uci.csi1_bits != 0) {
      EXPECT_EQ(layout.n_reserved, field("q_harq_reserved"));
    }
    EXPECT_EQ(layout.n_csi1, field("q_csi1"));
    EXPECT_EQ(layout.n_csi2, field("q_csi2"));
    EXPECT_EQ(layout.punctured, uci.harq_bits == 1 || uci.harq_bits == 2);
    size_t n_ul_sch = 0;
    for (const uint16_t n : n_re) {
      n_ul_sch += n;
    }
    EXPECT_EQ(n_ul_sch - layout.n_taken, static_cast<size_t>(field("n_ul_sch")));

    const Placed placed = place(layout, n_re);
    const auto expect_owner = [&](const char* name, const std::vector<std::vector<Owner>>& owner) {
      const std::span<const uint8_t> expected = c[name].array<uint8_t>();
      for (size_t l = 0; l < n_symbols; ++l) {
        size_t next = 0;
        for (size_t k = 0; k < width; ++k) {
          // Beside the DM-RS of a single group the odd subcarriers have data.
          const bool carries = n_re[l] == width || (n_re[l] != 0 && k % 2 == 1);
          const Owner is = carries ? owner[l][next++] : Owner::dmrs;
          ASSERT_EQ(static_cast<int>(is), expected[l * width + k]) << name << " " << l << " " << k;
        }
      }
    };
    expect_owner("owner", placed.owner);
    if (uci.harq_bits == 1 || uci.harq_bits == 2) {
      expect_owner("owner_rate_matched", placed.owner_rate_matched);
    }
    // Without the field, every part fills its elements by symbol and subcarrier; HARQ-ACK that
    // overwrites others leaves gaps in their counts.
    const vectors::Field* const order = c.find("order");
    std::array<int, 6> next{};
    for (size_t l = 0; l < n_symbols; ++l) {
      size_t at = 0;
      for (size_t k = 0; k < width; ++k) {
        if (n_re[l] != width && (n_re[l] == 0 || k % 2 == 0)) {
          continue;
        }
        const Owner owner = placed.owner[l][at];
        const Owner before = placed.owner_rate_matched[l][at];
        const int is = placed.order[l][at++];
        int expected = next.at(static_cast<size_t>(before))++;
        if (owner != before) {
          expected = next.at(static_cast<size_t>(owner))++;
        }
        if (owner == Owner::ul_sch) {
          continue;
        }
        if (order != nullptr) {
          expected = order->array<int16_t>()[l * order->shape()[1] + k];
        }
        ASSERT_EQ(is, expected) << l << " " << k;
      }
    }
    with_order += order != nullptr ? 1 : 0;
  }
  EXPECT_GT(file.cases().size(), 400U);
  EXPECT_GT(with_order, 0U);
}

// The limits of TS 38.212 V17.13.0 6.3.2.4.1.2 and 6.3.2.4.1.3, by hand. 12 symbols of 12 elements,
// alpha = 0.5: 72 for all of the UCI. One bit of HARQ-ACK gets 1 * 20 * 144 / 288 = 10 elements,
// but 20 are reserved, as for two bits, and those count for CSI part 1: 52 of the 110 elements that
// 11 bits want. For CSI part 2, HARQ-ACK of up to two bits counts nothing: 20 of 40.
TEST(PuschUciLayout, OneBitOfHarqAckReservesForTwo) {
  std::vector<uint16_t> n_open(14, 12);
  n_open[2] = n_open[11] = 0;
  PuschUciLayout layout;
  ASSERT_TRUE(make_pusch_uci_layout(
      {.harq_bits = 1,
       .csi1_bits = 11,
       .csi2_bits = 4,
       .beta_offset_harq = 11,
       .beta_offset_csi1 = 18,
       .beta_offset_csi2 = 18,
       .alpha_scaling = 0},
      {.n_open = n_open, .first_hop_symbols = 14, .code_block_bits = 288, .qam_order = 2}, layout));
  EXPECT_EQ(layout.n_harq, 10);
  EXPECT_EQ(layout.n_reserved, 20);
  EXPECT_EQ(layout.n_csi1, 52);
  EXPECT_EQ(layout.n_csi2, 20);
}

}  // namespace
}  // namespace gstack::phy
