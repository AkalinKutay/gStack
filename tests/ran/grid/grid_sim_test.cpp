#include <gtest/gtest.h>

#include <cstdint>
#include <cstdio>
#include <string>

#include "tests/common/rt_guard/require.h"
#include "tests/ran/grid/expect_clean.h"
#include "tests/ran/grid/random_mac.h"
#include "tests/ran/grid/test_cell.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::ran::test {
namespace {

// ran-protocols.md 13.1: 32 UEs, 20 and 40 MHz, 10^6 slots each, in parts of 10^5. Every program
// has five of the parts of one bandwidth (CMakeLists.txt).
class Load : public testing::TestWithParam<int> {};

TEST_P(Load, NothingCollides) {
  constexpr uint16_t n_rb = GSTACK_SIM_N_RB;
  const int part = GetParam();
  LoadChoice choice;
  choice.cell = make_test_cell({.n_rb = n_rb,
                                .ssb_on_rb = part % 2 == 0,
                                .phys_cell_id = static_cast<uint16_t>(101 * part)});
  choice.max_cb = part % 3 == 0 ? 8 : 14;
  choice.seed = uint64_t{1000} * n_rb + static_cast<uint64_t>(part);
  choice.dl_load = part % 4 == 3 ? 0.3 : 0.9;
  choice.air.dci_missed = part % 5 == 4 ? 0.1 : 0.02;
  RandomMac mac(choice);
  mac.run(100'000);
  expect_clean(mac);

  EXPECT_GT(mac.seen().doubted_acks, 0U);

  // Every kind of signal and event was there. In 20 MHz both CORESETs have the same RBs, and with
  // an odd PCI one common DCI closes the search space of all UEs, so less gets through
  // (pdcch_test).
  const bool crowded = n_rb == 51 && part % 2 == 1;
  const ReAuditor::Seen& air = mac.auditor.seen();
  EXPECT_EQ(air.dl_slots, 80'000U);
  EXPECT_EQ(air.ul_slots, 30'000U);
  EXPECT_GT(air.pdsch_in_ssb_slot, 500U);
  EXPECT_GT(air.pdsch_with_csi_rs, 1000U);
  EXPECT_GT(air.pdsch_interleaved, 1000U);
  EXPECT_GT(air.pusch_with_uci, crowded ? 100U : 1000U);
  EXPECT_GT(air.pucch_f0, 10'000U);
  EXPECT_GT(air.pucch_f2, 5000U);
  EXPECT_EQ(air.prach, 5000U);
  const RandomMac::Seen& seen = mac.seen();
  EXPECT_GT(seen.dl_delivered, crowded ? 20'000U : 50'000U);
  EXPECT_GT(seen.ul_delivered, crowded ? 1000U : 5000U);
  EXPECT_GT(seen.dl_given_up, 0U);
  EXPECT_GT(seen.ul_given_up, 0U);
  if (!crowded) {  // there DL, which comes first, leaves no common place for UL
    EXPECT_GT(seen.dci_0_0, 50U);
  }
  EXPECT_GT(seen.dci_0_1, crowded ? 1000U : 5000U);
  EXPECT_GT(seen.dci_1_0, 1000U);
  EXPECT_GT(seen.dci_1_1, crowded ? 10'000U : 50'000U);
  EXPECT_GT(seen.msg4_delivered, 50U);
  EXPECT_GT(seen.expired_accesses, 10U);
  EXPECT_GT(seen.removed_ues, 50U);
  EXPECT_GT(seen.resets, 50U);
  EXPECT_GT(seen.timing_losses, 50U);
  EXPECT_GT(seen.reconfigured, 50U);
  EXPECT_EQ(seen.max_cb_in_slot, choice.max_cb);
  // 2.3: about 80; results that come late add to it.
  EXPECT_LE(seen.max_records, 160U);
  std::printf(
      "DCIs %lu, 0_0 %lu, expired %lu; DL %lu TBs, UL %lu, doubted ACKs %lu, "
      "records %u\n",
      air.dci, seen.dci_0_0, seen.expired_accesses, seen.dl_tbs, seen.ul_tbs, seen.doubted_acks,
      seen.max_records);
}
INSTANTIATE_TEST_SUITE_P(Part, Load,
                         testing::Range(GSTACK_SIM_FIRST_PART, GSTACK_SIM_FIRST_PART + 5));

}  // namespace
}  // namespace gstack::ran::test
