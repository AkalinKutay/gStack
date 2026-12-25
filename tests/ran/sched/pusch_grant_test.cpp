// Every PUSCH that the scheduler asks for must be one that L1 takes: make_pusch_grant() is its
// check.

#include "phy/uplink/pusch_grant.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <vector>

#include "phy/api/messages.h"
#include "tests/ran/sched/closed_loop.h"
#include "tests/ran/sched/scenarios.h"

namespace gstack::ran::test {
namespace {

struct Count {
  size_t n = 0, without_rate = 0, refused = 0;
};

Count check(const ClosedLoop& loop, uint8_t n_processes) {
  const phy::ConfigRequest& config = loop.layout().cell.phy;
  const phy::PuschCell cell{.offset_to_carrier = config.offset_to_carrier,
                            .carrier_n_rb = config.carrier_n_rb,
                            .dmrs_type_a_position = config.dmrs_type_a_position,
                            .ul_harq_processes = n_processes};
  Count count;
  for (const phy::UlTtiRequest& request : loop.recorded->ul) {
    for (const phy::PuschPdu& pdu : request.pusch) {
      phy::PuschGrant grant;
      ++count.n;
      count.without_rate += pdu.mcs_index > 28 ? 1U : 0U;
      count.refused += phy::make_pusch_grant(cell, request.slot.slot, pdu, grant) ? 0U : 1U;
    }
  }
  return count;
}

// phy.md 2.3: L1 calculates the size of a new TB, which needs a code rate. A TB on all RBs finds
// only 43 of them once another UE sends PUCCH. If L1 has not looked at its first PUSCH, the
// repetition without a code rate is the first one that it takes.
TEST(PuschGrants, RepetitionOfWhatL1HasNotLookedAt) {
  LoopSetup setup;
  setup.n_rb = 51;
  setup.ues = std::vector<UeSetup>{full_buffer(25), full_buffer(25)};
  ClosedLoop loop(setup);
  loop.set_traffic(1, Traffic::None, Traffic::None);
  loop.run(kSecond);
  const auto has_whole_carrier = [&loop] {
    const auto& requests = loop.recorded->ul;
    return !requests.empty() && !requests.back().pusch.empty() &&
           requests.back().pusch[0].new_data && requests.back().pusch[0].freq.n_vrb == 51;
  };
  size_t without_rate = 0;
  for (int round = 0; round < 20; ++round) {
    loop.recorded.emplace();
    for (int i = 0; i < 400 && !has_whole_carrier(); ++i) {
      loop.run(1);
    }
    ASSERT_TRUE(has_whole_carrier());
    loop.on_crc = [](size_t, phy::CrcEntry& crc, bool&) {
      crc.tb_ok = false;
      crc.pusch.state = phy::DetState::NotProcessed;
    };
    loop.run(5);
    loop.on_crc = nullptr;
    loop.set_traffic(1, Traffic::Full, Traffic::None);
    loop.recorded.emplace();
    loop.run(100);
    const Count count = check(loop, 16);
    EXPECT_EQ(count.refused, 0U) << round;
    without_rate += count.without_rate;
    loop.set_traffic(1, Traffic::None, Traffic::None);
    loop.run(100);
  }
  EXPECT_GE(without_rate, 10U);
  expect_clean(loop);
}

// Seconds with many UEs, lost DCIs, errors, and PUSCHs that L1 does not look at
TEST(PuschGrants, OfABusyCell) {
  for (const uint16_t n_rb : {uint16_t{51}, uint16_t{106}}) {
    LoopSetup setup;
    setup.n_rb = n_rb;
    setup.not_processed = 0.05;
    for (size_t i = 0; i < 12; ++i) {
      setup.ues.push_back(
          full_buffer(5.0 + 2.0 * static_cast<double>(i), 8, 20.0 + 4.0 * static_cast<double>(i)));
    }
    ClosedLoop loop(setup);
    for (size_t i = 0; i < 12; ++i) {
      loop.drop_dcis(i, 0.03);
    }
    loop.run(kSecond);
    loop.recorded.emplace();
    loop.run(2 * kSecond);
    const Count count = check(loop, 16);
    EXPECT_GT(count.n, 500U);
    EXPECT_EQ(count.refused, 0U) << n_rb;
    expect_clean(loop);
  }
}

}  // namespace
}  // namespace gstack::ran::test
