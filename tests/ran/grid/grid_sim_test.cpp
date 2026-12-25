#include <gtest/gtest.h>

#include <cstdint>
#include <cstdio>
#include <string>
#include <tuple>

#include "tests/common/rt_guard/require.h"
#include "tests/common/tsan_scaled.h"
#include "tests/ran/grid/expect_clean.h"
#include "tests/ran/grid/random_mac.h"
#include "tests/ran/grid/test_cell.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::ran::test {
namespace {

// ran-protocols.md 13.1: 32 UEs, 20 and 40 MHz, 10^6 slots each, in parts of 10^5.
class Load : public testing::TestWithParam<std::tuple<uint16_t, int>> {};
constexpr const auto part_name = [](const auto& info) {
  return std::to_string(std::get<0>(info.param)) + "_" + std::to_string(std::get<1>(info.param));
};

TEST_P(Load, NothingCollides) {
  const auto [n_rb, part] = GetParam();
  LoadChoice choice;
  choice.cell = make_test_cell({.n_rb = n_rb,
                                .ssb_on_rb = part % 2 == 0,
                                .phys_cell_id = static_cast<uint16_t>(101 * part)});
  choice.max_cb = part % 3 == 0 ? 8 : 14;
  choice.seed = uint64_t{1000} * n_rb + static_cast<uint64_t>(part);
  choice.dl_load = part % 4 == 3 ? 0.3 : 0.9;
  choice.air.dci_missed = part % 5 == 4 ? 0.1 : 0.02;
  RandomMac mac(choice);
  mac.run(tsan_scaled(100'000));
  expect_clean(mac);

  EXPECT_GT(mac.seen().doubted_acks, 0U);

  // Every kind of signal and event was there. In 20 MHz both CORESETs have the same RBs, and with
  // an odd PCI one common DCI closes the search space of all UEs, so less gets through
  // (pdcch_test).
  const bool crowded = n_rb == 51 && part % 2 == 1;
  const ReAuditor::Seen& air = mac.auditor.seen();
  EXPECT_EQ(air.dl_slots, tsan_scaled(80'000U));
  EXPECT_EQ(air.ul_slots, tsan_scaled(30'000U));
  EXPECT_GT(air.pdsch_in_ssb_slot, tsan_scaled(500U));
  EXPECT_GT(air.pdsch_with_csi_rs, tsan_scaled(1000U));
  EXPECT_GT(air.pdsch_interleaved, tsan_scaled(1000U));
  EXPECT_GT(air.pusch_with_uci, tsan_scaled(crowded ? 100U : 1000U));
  EXPECT_GT(air.pucch_f0, tsan_scaled(10'000U));
  EXPECT_GT(air.pucch_f2, tsan_scaled(5000U));
  EXPECT_EQ(air.prach, tsan_scaled(5000U));
  const RandomMac::Seen& seen = mac.seen();
  EXPECT_GT(seen.dl_delivered, tsan_scaled(crowded ? 20'000U : 50'000U));
  EXPECT_GT(seen.ul_delivered, tsan_scaled(crowded ? 1000U : 5000U));
  EXPECT_GT(seen.dl_given_up, 0U);
  EXPECT_GT(seen.ul_given_up, 0U);
  if (!crowded) {  // there DL, which comes first, leaves no common place for UL
    EXPECT_GT(seen.dci_0_0, tsan_scaled(50U));
  }
  EXPECT_GT(seen.dci_0_1, tsan_scaled(crowded ? 1000U : 5000U));
  EXPECT_GT(seen.dci_1_0, tsan_scaled(1000U));
  EXPECT_GT(seen.dci_1_1, tsan_scaled(crowded ? 10'000U : 50'000U));
  EXPECT_GT(seen.msg4_delivered, tsan_scaled(50U));
  EXPECT_GT(seen.expired_accesses, tsan_scaled(10U));
  EXPECT_GT(seen.removed_ues, tsan_scaled(50U));
  EXPECT_GT(seen.resets, tsan_scaled(50U));
  EXPECT_GT(seen.timing_losses, tsan_scaled(50U));
  EXPECT_GT(seen.reconfigured, tsan_scaled(50U));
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
                         testing::Combine(testing::Values(uint16_t{51}, uint16_t{106}),
                                          testing::Range(0, 10)),
                         part_name);

}  // namespace
}  // namespace gstack::ran::test
