#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <vector>

#include "common/rt/guard.h"
#include "ran/mac/sched/pdcch/pdcch_allocator.h"
#include "tests/ran/grid/re_auditor.h"
#include "tests/ran/grid/test_cell.h"

namespace gstack::ran {
namespace {

using test::make_test_cell;
using test::make_test_ue;

constexpr SlotPoint kSlot{0, 4, 3};
constexpr uint16_t kPhysCellId = 500;

class PdcchTest : public testing::TestWithParam<uint16_t> {
 protected:
  PdcchTest() {
    grid.advance(kSlot);
    for (uint16_t ue = 0; ue < 32; ++ue) {
      allocator.set_ue(UeIndex{ue}, rnti_of(ue), make_test_ue(cell, 0).pdcch);
    }
  }
  static Rnti rnti_of(uint16_t ue) { return static_cast<Rnti>(kFirstTcRnti + 37 * ue); }

  CellConfig cell = make_test_cell({.n_rb = GetParam(), .phys_cell_id = kPhysCellId});
  CellLayout layout = make_cell_layout(cell).value();
  DlGrid grid{layout};
  PdcchAllocator allocator{layout, grid};
  DciPayload payload{.n_bits = 39, .bits = {0xA5, 0x5A}};
};
INSTANTIATE_TEST_SUITE_P(Bandwidth, PdcchTest, testing::Values(51, 106));

// All DCIs of a slot until nothing fits any more: no REG is used twice, and none that is free by
// the REs of the auditor is refused.
TEST_P(PdcchTest, FillsASlot) {
  test::ReAuditor auditor(cell);
  phy::DlSlotRequest request{};
  request.dl_tti.slot = request.ul_dci.slot = request.tx_data.slot = kSlot;
  size_t n_dci = 0;
  {
    const rt::RtScope scope;
    const auto common = allocator.find_common(kSlot, SearchSpace::Common, 4);
    ASSERT_TRUE(common.has_value());
    allocator.add(kSlot, *common, 100, payload, request.dl_tti.pdcch);
    ++n_dci;
    // The only candidate of the search space starts with CCE 0, on both levels.
    EXPECT_FALSE(allocator.find_common(kSlot, SearchSpace::Common, 8).has_value());
    for (const uint8_t level : {uint8_t{8}, uint8_t{4}, uint8_t{2}}) {
      for (uint16_t ue = 0; ue < 32; ++ue) {
        const auto place = allocator.find_ue(kSlot, UeIndex{ue}, level);
        if (place) {
          allocator.add(kSlot, *place, rnti_of(ue), payload,
                        ue % 2 == 0 ? request.dl_tti.pdcch : request.ul_dci.pdcch);
          ++n_dci;
        }
      }
    }
  }
  auditor.check(request);
  EXPECT_EQ(auditor.count(), 0U);
  EXPECT_EQ(auditor.seen().dci, n_dci);
  EXPECT_EQ(n_dci, 3U);

  // What find_ue() refuses now would really collide.
  for (uint16_t ue = 0; ue < 32; ++ue) {
    ASSERT_FALSE(allocator.find_ue(kSlot, UeIndex{ue}, 2).has_value());
    for (const uint8_t cce : cce_candidates(uss_hash(rnti_of(ue), 1, kSlot.slot),
                                            static_cast<uint8_t>(GetParam() / 6), 2, 2)) {
      phy::DlSlotRequest more = request;
      phy::DciPdu dci{};
      dci.cce_index = cce;
      dci.aggregation_level = 2;
      bool added = false;
      for (auto* list : {&more.dl_tti.pdcch, &more.ul_dci.pdcch}) {
        for (phy::PdcchPdu& pdu : *list) {
          if (pdu.coreset_type == phy::kCoresetOther && !added) {
            pdu.dci.push_back(dci);
            added = true;
          }
        }
      }
      ASSERT_TRUE(added);
      test::ReAuditor fresh(cell);
      fresh.check(more);
      EXPECT_GT(fresh.count(), 0U);
    }
  }
}

// A place that is held back for a later DCI: the next candidate of the same level, or none
TEST_P(PdcchTest, KeepFree) {
  const auto n_cce = static_cast<uint8_t>(GetParam() / 6);
  int n_moved = 0;
  int n_refused = 0;
  for (uint16_t ue = 0; ue < 32; ++ue) {
    const CceList candidates = cce_candidates(uss_hash(rnti_of(ue), 1, kSlot.slot), n_cce, 2, 2);
    const auto cce_rbs = [](uint8_t cce) { return RbMask::range(size_t{6} * cce, 12); };
    const rt::RtScope scope;
    const auto first = allocator.find_ue(kSlot, UeIndex{ue}, 2);
    ASSERT_TRUE(first.has_value());
    ASSERT_EQ(first->first_cce, candidates[0]);
    // RBs next to it do not matter; a single one of its own does.
    EXPECT_EQ(
        allocator.find_ue(kSlot, UeIndex{ue}, 2, layout.carrier.without(first->prbs))->first_cce,
        candidates[0]);
    const RbMask last_rb = RbMask::range(size_t{6} * candidates[0] + 11, 1);
    const auto second = allocator.find_ue(kSlot, UeIndex{ue}, 2, last_rb);
    if (candidates[1] == candidates[0]) {
      EXPECT_FALSE(second.has_value());
      ++n_refused;
    } else {
      ASSERT_TRUE(second.has_value());
      EXPECT_EQ(second->first_cce, candidates[1]);
      EXPECT_EQ(second->prbs, cce_rbs(candidates[1]));
      ++n_moved;
    }
    EXPECT_FALSE(allocator.find_ue(kSlot, UeIndex{ue}, 2, layout.carrier).has_value());
  }
  EXPECT_GT(n_moved, 0);
  RecordProperty("refused", n_refused);

  const auto common = allocator.find_common(kSlot, SearchSpace::Common, 4);
  ASSERT_TRUE(common.has_value());
  EXPECT_FALSE(allocator.find_common(kSlot, SearchSpace::Common, 4, RbMask::range(0, GetParam()))
                   .has_value());
  EXPECT_TRUE(
      allocator.find_common(kSlot, SearchSpace::Common, 4, layout.carrier.without(common->prbs))
          .has_value());
  // Holding back takes nothing.
  EXPECT_FALSE(grid.pdcch_busy(kSlot, 1).intersects(layout.carrier));
}

TEST_P(PdcchTest, PdusForL1) {
  phy::DlSlotRequest request{};
  PdcchAllocator::Pdcchs& pdcchs = request.dl_tti.pdcch;
  allocator.add(kSlot, *allocator.find_common(kSlot, SearchSpace::Common, 4), 0x4601, payload,
                pdcchs);
  auto place = allocator.find_ue(kSlot, UeIndex{5}, 2);
  for (uint16_t ue = 5; !place; ++ue) place = allocator.find_ue(kSlot, UeIndex{ue}, 2);
  const auto ue = static_cast<uint16_t>(place->ue);
  allocator.add(kSlot, *place, rnti_of(ue), payload, pdcchs);
  ASSERT_EQ(pdcchs.size(), 2U);

  // phy.md 2.2: L = 6, R = 2, n_shift = N_ID; n_RNTI only in the UE-specific search space
  const phy::PdcchPdu& common = pdcchs[0];
  EXPECT_EQ(common.coreset_type, phy::kCoreset0);
  EXPECT_EQ(common.bwp_start_crb, cell.coreset0_start_rb);
  EXPECT_EQ(common.bwp_size, 48);
  EXPECT_EQ(common.start_symbol, 0);
  EXPECT_EQ(common.n_symbols, 1);
  EXPECT_EQ(common.cce_reg_mapping, phy::kCceRegInterleaved);
  EXPECT_EQ(common.reg_bundle_size, 6);
  EXPECT_EQ(common.interleaver_size, 2);
  EXPECT_EQ(common.shift_index, kPhysCellId);
  ASSERT_EQ(common.dci.size(), 1U);
  EXPECT_EQ(common.dci[0].rnti, 0x4601);
  EXPECT_EQ(common.dci[0].scrambling_id, kPhysCellId);
  EXPECT_EQ(common.dci[0].scrambling_rnti, 0);
  EXPECT_EQ(common.dci[0].aggregation_level, 4);
  EXPECT_EQ(common.dci[0].payload_bits, 39);
  EXPECT_EQ(common.dci[0].payload, payload.bits);

  const phy::PdcchPdu& dedicated = pdcchs[1];
  EXPECT_EQ(dedicated.coreset_type, phy::kCoresetOther);
  EXPECT_EQ(dedicated.bwp_start_crb, 0);
  EXPECT_EQ(dedicated.bwp_size, GetParam());
  EXPECT_EQ(dedicated.cce_reg_mapping, phy::kCceRegNonInterleaved);
  EXPECT_EQ(dedicated.freq_domain_bitmap, make_test_ue(cell, 0).pdcch.coreset_rb_bitmap);
  ASSERT_EQ(dedicated.dci.size(), 1U);
  EXPECT_EQ(dedicated.dci[0].scrambling_id, 77);
  EXPECT_EQ(dedicated.dci[0].scrambling_rnti, rnti_of(ue));
}

// 20 MHz: both CORESETs are the same 48 RBs. One DCI on level 4 in the common search space takes
// REG bundles n, n + 1, n + 4 and n + 5 with n = PCI mod 8. An odd PCI so leaves no place at all in
// the search space of the UE, an even one two of four.
TEST(Pdcch, CommonDciAndParityOfThePci) {
  for (const uint16_t pci : {uint16_t{0}, uint16_t{1}, uint16_t{6}, uint16_t{7}}) {
    const CellConfig cell = make_test_cell({.n_rb = 51, .phys_cell_id = pci});
    const CellLayout layout = make_cell_layout(cell).value();
    DlGrid grid(layout);
    grid.advance(kSlot);
    PdcchAllocator allocator(layout, grid);
    PdcchAllocator::Pdcchs pdcchs;
    allocator.add(kSlot, *allocator.find_common(kSlot, SearchSpace::Common, 4), 1, DciPayload{},
                  pdcchs);
    int n_places = 0;
    for (uint32_t first = 0; first < 8; first += 2) {
      n_places +=
          grid.pdcch_busy(kSlot, 1).intersects(RbMask::range(size_t{6} * first, 12)) ? 0 : 1;
    }
    EXPECT_EQ(n_places, pci % 2 == 0 ? 2 : 0) << pci;
  }
}

// 2.5: searchSpaceZero 0 is monitored in slots 0 and 1 of even frames. TS 38.213 V17.14.0
// Table 10.1-1: 4 candidates of 4 CCEs, on CCE 0 and 4 of 8.
TEST_P(PdcchTest, Type0) {
  const auto n_dci_in = [&](SlotPoint slot) {
    DlGrid fresh(layout);
    fresh.advance(slot);
    PdcchAllocator pdcch(layout, fresh);
    PdcchAllocator::Pdcchs pdcchs;
    int n = 0;
    while (const auto place = pdcch.find_common(slot, SearchSpace::Type0, 4)) {
      EXPECT_EQ(place->first_cce, 4 * n);
      pdcch.add(slot, *place, 0xFFFF, payload, pdcchs);
      ++n;
    }
    return n;
  };
  EXPECT_EQ(n_dci_in({0, 2, 0}), 2);
  EXPECT_EQ(n_dci_in({0, 2, 1}), 2);
  EXPECT_EQ(n_dci_in({0, 2, 2}), 0);
  EXPECT_EQ(n_dci_in({0, 3, 1}), 0);
}

TEST_P(PdcchTest, NoDciInUlSlots) {
  const SlotPoint slot = kSlot + 5;  // slot 8
  EXPECT_FALSE(allocator.find_common(slot, SearchSpace::Common, 4).has_value());
  EXPECT_FALSE(allocator.find_ue(slot, UeIndex{0}, 2).has_value());
}

// A CORESET may leave groups out.
TEST_P(PdcchTest, CoresetWithHoles) {
  PdcchConfig config = make_test_ue(cell, 0).pdcch;
  config.coreset_rb_bitmap = uint64_t{0b1011} << 41;  // groups 0, 2, 3
  config.candidates = {0, 1, 0, 0, 0};
  allocator.set_ue(UeIndex{0}, 1, config);
  // N_CCE = 3: one position for level 2, CCEs 0 and 1
  const auto place = allocator.find_ue(kSlot, UeIndex{0}, 2);
  ASSERT_TRUE(place.has_value());
  EXPECT_EQ(place->first_cce, 0);
  EXPECT_EQ(place->prbs, RbMask::range(0, 6) | RbMask::range(12, 6));
}

}  // namespace
}  // namespace gstack::ran
