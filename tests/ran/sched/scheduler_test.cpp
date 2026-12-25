#include "ran/mac/sched/policy/scheduler.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdio>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "tests/ran/sched/closed_loop.h"
#include "tests/ran/sched/scenarios.h"

namespace gstack::ran::test {
namespace {

// --- One UE --------------------------------------------------------------------------------------

struct Peak {
  uint16_t n_rb;
  double dl_mbps, ul_mbps;  // ran-protocols.md 2.4 with the SSB slot, 2.13 for 64QAM
};
class OneUe : public testing::TestWithParam<Peak> {};

// The SNR is enough for the highest MCS, so a UE alone reaches the peak rates of the design; what
// is missing is the CSI-RS and the MCS for them, headers and TA.
TEST_P(OneUe, ReachesThePeakRate) {
  LoopSetup setup;
  setup.n_rb = GetParam().n_rb;
  setup.ues = std::vector<UeSetup>{full_buffer(40)};
  ClosedLoop loop(setup);
  loop.run(kSecond);
  loop.restart_counters();
  loop.run(4 * kSecond);
  std::printf("%u RBs: DL %.1f of %.1f Mb/s, UL %.1f of %.1f Mb/s, BLER %.3f %.3f\n",
              unsigned{setup.n_rb}, loop.dl_mbps(0), GetParam().dl_mbps, loop.ul_mbps(0),
              GetParam().ul_mbps, loop.seen(0).dl.bler(), loop.seen(0).ul.bler());
  EXPECT_GT(loop.dl_mbps(0), 0.96 * GetParam().dl_mbps);
  EXPECT_LT(loop.dl_mbps(0), GetParam().dl_mbps);
  EXPECT_GT(loop.ul_mbps(0), 0.95 * GetParam().ul_mbps);
  EXPECT_LT(loop.ul_mbps(0), GetParam().ul_mbps);
  EXPECT_GT(loop.auditor().seen().pusch_whole_carrier, 100U);
  expect_clean(loop);
}
INSTANTIATE_TEST_SUITE_P(Bandwidths, OneUe,
                         testing::Values(Peak{51, 72.1, 15.1}, Peak{106, 150.7, 32.4}),
                         [](const testing::TestParamInfo<Peak>& peak) {
                           return std::to_string(peak.param.n_rb) + "Rbs";
                         });

// --- What the outer loops may count (2.3) --------------------------------------------------------

class Reports : public testing::Test {
 protected:
  // One UE with traffic in both directions; from the second slot of `change` on L1 reports what the
  // test wants.
  Reports() {
    LoopSetup setup;
    setup.n_rb = 51;
    setup.ues = std::vector<UeSetup>{full_buffer(12, 10, 40)};
    loop_ = std::make_unique<ClosedLoop>(setup);
    loop_->run(kSecond);
  }
  const UeLink& link() { return loop_->scheduler().link(UeIndex{0}); }
  // Lets the loop run while every PUSCH ends like this.
  void run_with_pusch(phy::DetState state, bool tb_ok, bool deadline_hit, bool exhausted) {
    loop_->on_crc = [=](size_t, phy::CrcEntry& crc, bool& pool_exhausted) {
      if (crc.pusch.state != phy::DetState::Present) return;
      crc.pusch.state = state;
      crc.tb_ok = tb_ok;
      crc.deadline_hit = deadline_hit;
      pool_exhausted = exhausted;
    };
    loop_->run(40);
    ul_before_ = link().ul_offset_db();
    dl_before_ = link().dl_offset_db();
  }
  std::unique_ptr<ClosedLoop> loop_;
  float ul_before_ = 0, dl_before_ = 0;
};

TEST_F(Reports, CrcErrorLowersTheMcs) {
  run_with_pusch(phy::DetState::Present, false, false, false);
  loop_->run(200);
  EXPECT_LT(link().ul_offset_db(), ul_before_ - 1);
}

// The TB was cut short or had no buffer: that says nothing about the channel.
TEST_F(Reports, DeadlineAndPoolChangeNothing) {
  run_with_pusch(phy::DetState::Present, false, true, false);
  loop_->run(400);
  EXPECT_FLOAT_EQ(link().ul_offset_db(), ul_before_);
  run_with_pusch(phy::DetState::Present, false, false, true);
  loop_->run(400);
  EXPECT_FLOAT_EQ(link().ul_offset_db(), ul_before_);
  EXPECT_GT(loop_->seen(0).ul.repeats, 20U);
}

TEST_F(Reports, NotProcessedChangesNothing) {
  const uint8_t level = link().aggregation_level(45);
  run_with_pusch(phy::DetState::NotProcessed, false, false, false);
  loop_->run(400);
  EXPECT_FLOAT_EQ(link().ul_offset_db(), ul_before_);
  EXPECT_EQ(link().aggregation_level(45), level);
}

TEST_F(Reports, DtxRaisesTheAggregationLevelOnly) {
  loop_->on_uci = [](size_t, phy::UciEntry& uci) {
    uci.harq.detection.state = phy::DetState::Dtx;  // nothing else tells of the UE
  };
  EXPECT_EQ(link().aggregation_level(45), 2);
  run_with_pusch(phy::DetState::Dtx, false, false, false);
  loop_->run(400);
  EXPECT_FLOAT_EQ(link().ul_offset_db(), ul_before_);
  EXPECT_FLOAT_EQ(link().dl_offset_db(), dl_before_);
  EXPECT_EQ(link().aggregation_level(45), 4);  // half of the CORESET
}

// --- Grants --------------------------------------------------------------------------------------

// A grant in an earlier DL slot than needed would take DL slots from the UE (TS 38.213 9).
TEST(Grants, ComeInTheLastSlotIfThereIsRoom) {
  // Early results would let the UE have its next grant from slot 4 on.
  for (const bool at_deadline : {true, false}) {
    LoopSetup setup;
    setup.pusch_at_deadline = at_deadline;
    setup.ues = std::vector<UeSetup>{full_buffer(25)};
    ClosedLoop loop(setup);
    loop.run(200);
    loop.recorded.emplace();
    loop.run(200);
    size_t n = 0;
    for (const phy::DlSlotRequest& request : loop.recorded->dl) {
      if (!request.ul_dci.pdcch.empty()) {
        ++n;
        // 2.2: slot 6 for UL slot 8, slot 7 for slot 9
        EXPECT_GE(request.dl_tti.slot.slot % 10, 6);
      }
      // DL data in every DL slot all the same
      if (request.dl_tti.slot.slot % 10 <= 7) {
        EXPECT_FALSE(request.dl_tti.pdsch.empty()) << int{request.dl_tti.slot.slot};
      }
    }
    EXPECT_EQ(n, 40U);  // every UL slot of 100 ms
  }
}

TEST(Grants, ManySmallUplinksFillTheSlots) {
  LoopSetup setup;
  setup.n_rb = 106;
  setup.proactive = false;
  for (size_t i = 0; i < 24; ++i) {
    UeSetup ue = full_buffer(22);
    ue.flows = std::vector<Flow>{signalling(1), best_effort(1, Traffic::None, Traffic::Periodic)};
    ue.flows.at(1).packet_bytes = 100;
    ue.flows.at(1).period_slots = 40;
    setup.ues.push_back(ue);
  }
  ClosedLoop loop(setup);
  loop.run(kSecond);
  loop.restart_counters();
  loop.run(4 * kSecond);
  double worst = 0;
  for (size_t i = 0; i < 24; ++i) {
    // 50 packets a second
    const auto& delays = loop.seen(i).ul.delay_ms.at(drb_lcid(1));
    EXPECT_GE(delays.size(), 198U) << i;
    worst = std::max(worst, percentile(delays, 0.98));
  }
  std::printf("24 UEs with a packet every 20 ms: 98 %% within %.1f ms\n", worst);
  EXPECT_LT(worst, 25);
  expect_clean(loop);
}

// 2.4: with ul_proactive_grant a UE that has just sent need not ask.
TEST(Grants, ProactiveGrantsSaveTheRequest) {
  std::array<double, 2> median{};
  for (const bool proactive : {false, true}) {
    LoopSetup setup;
    setup.proactive = proactive;
    UeSetup ue = full_buffer(25);
    ue.flows = std::vector<Flow>{signalling(1), best_effort(1, Traffic::None, Traffic::Periodic)};
    ue.flows.at(1).period_slots = 13;
    setup.ues = std::vector<UeSetup>{ue};
    ClosedLoop loop(setup);
    loop.run(4 * kSecond);
    median.at(proactive ? 1U : 0U) = percentile(loop.seen(0).ul.delay_ms.at(drb_lcid(1)), 0.5);
    expect_clean(loop);
  }
  std::printf("median UL delay: %.1f ms on request, %.1f ms with proactive grants\n", median[0],
              median[1]);
  EXPECT_LT(median[1], median[0] - 2);
}

// A TB on all 51 RBs finds only 43 when another UE begins to send PUCCH in every UL slot (2.13). It
// must not wait for the others to stop: if L1 has heard it, it is repeated without a code rate; if
// the UE has missed the DCI, another TB takes its place. If L1 has not looked, nothing tells that
// it has, so the TB is repeated, too: RLC UM would not send its data again.
TEST(Grants, WholeCarrierTbDoesNotWaitForItsRbs) {
  for (const phy::DetState first :
       {phy::DetState::Present, phy::DetState::Dtx, phy::DetState::NotProcessed}) {
    const bool misses_the_dci = first == phy::DetState::Dtx;
    LoopSetup setup;
    setup.n_rb = 51;
    setup.ues = std::vector<UeSetup>{full_buffer(25), full_buffer(25)};
    ClosedLoop loop(setup);
    loop.set_traffic(1, Traffic::None, Traffic::None);
    loop.run(kSecond);
    loop.recorded.emplace();
    const auto has_whole_carrier = [&] {
      const auto& requests = loop.recorded->ul;
      return !requests.empty() && !requests.back().pusch.empty() &&
             requests.back().pusch[0].new_data && requests.back().pusch[0].freq.n_vrb == 51;
    };
    for (int i = 0; i < 400 && !has_whole_carrier(); ++i) {
      loop.run(1);
    }
    ASSERT_TRUE(has_whole_carrier());
    if (misses_the_dci) {
      loop.drop_dcis(0, 1);
    } else {
      loop.on_crc = [first](size_t, phy::CrcEntry& crc, bool&) {
        crc.tb_ok = false;
        crc.pusch.state = first;
      };
    }
    loop.run(5);
    loop.drop_dcis(0, 0);
    loop.on_crc = nullptr;
    loop.set_traffic(1, Traffic::Full, Traffic::None);
    loop.recorded.emplace();
    loop.run(200);
    size_t without_rate = 0;
    for (const phy::UlTtiRequest& request : loop.recorded->ul) {
      for (const phy::PuschPdu& pdu : request.pusch) {
        // TS 38.214 Table 5.1.3.1-1: 29 to 31 leave the TB size as it was
        without_rate += pdu.mcs_index > 28 ? 1U : 0U;
        // As a new TB L1 would calculate the size, for which it needs the code rate.
        EXPECT_TRUE(pdu.mcs_index <= 28 || !pdu.new_data);
      }
    }
    EXPECT_EQ(without_rate != 0, !misses_the_dci);
    loop.set_traffic(0, Traffic::None, Traffic::None);
    loop.run(kSecond);
    EXPECT_EQ(loop.scheduler().state(UeIndex{0}).ul_free_harq, 16);
    EXPECT_EQ(loop.scheduler().state(UeIndex{0}).ul_granted_bytes, 0U);
    expect_clean(loop);
  }
}

// TS 38.321 5.2, 5.4.2.1: the UE has emptied its buffers after L1 has heard its TBs on all RBs.
// With DCI 0_0 they do not fit into any slot, so they are repeated without a code rate, and the UE
// cannot know the size. That must not go on until the fallback ends.
TEST(Grants, EmptiedBuffersEndRepetitionsWithoutARate) {
  LoopSetup setup;
  setup.n_rb = 51;
  setup.ues = std::vector<UeSetup>{full_buffer(25), full_buffer(25)};
  ClosedLoop loop(setup);
  loop.set_traffic(1, Traffic::None, Traffic::None);
  loop.run(kSecond);
  loop.on_crc = [](size_t, phy::CrcEntry& crc, bool&) { crc.tb_ok = false; };
  loop.run(12);
  loop.on_crc = nullptr;
  loop.empty_buffers(0);
  loop.set_traffic(1, Traffic::Full, Traffic::None);
  loop.set_fallback(0, true);
  loop.recorded.emplace();
  loop.run(200);
  size_t without_rate = 0;
  for (const phy::UlTtiRequest& request : loop.recorded->ul) {
    for (const phy::PuschPdu& pdu : request.pusch) {
      without_rate += pdu.mcs_index > 28 ? 1U : 0U;
    }
  }
  EXPECT_GE(without_rate, 1U);
  EXPECT_LE(without_rate, 2U * 2);  // two for each of the TBs that were on the way
  EXPECT_GT(loop.ul_mbps(0), 1);
  expect_clean(loop);
}

// 2.3: a UE that misses the grant of a TB which is then given up must not send an old one again.
TEST(Grants, DeliveredTbsDoNotComeAgain) {
  LoopSetup setup;
  setup.n_rb = 51;  // TBs on all RBs often find fewer
  setup.ues = std::vector<UeSetup>{full_buffer(25)};
  ClosedLoop loop(setup);
  loop.drop_dcis(0, 0.08);
  loop.run(30 * kSecond);
  EXPECT_GT(loop.ul_mbps(0), 10);
  expect_clean(loop);
}

// DL comes first in a tick, so the grants have their CCEs before it, but no more than half of them:
// in the last DL slots for a UL slot many UEs want one.
TEST(Grants, LeaveHalfOfTheCoresetToTheDownlink) {
  LoopSetup setup;
  setup.n_rb = 51;
  setup.proactive = false;
  for (size_t i = 0; i < 25; ++i) {
    UeSetup ue = full_buffer(25);
    if (i != 0) {
      ue.flows = std::vector<Flow>{signalling(1), best_effort(1, Traffic::None, Traffic::Periodic)};
      ue.flows.at(1).packet_bytes = 100;
      ue.flows.at(1).period_slots = 30;
    }
    setup.ues.push_back(ue);
  }
  ClosedLoop loop(setup);
  loop.set_traffic(0, Traffic::Full, Traffic::None);
  loop.run(kSecond);
  loop.recorded.emplace();
  loop.run(kSecond);
  size_t n_slots = 0;
  size_t n_with_data = 0;
  for (const phy::DlSlotRequest& request : loop.recorded->dl) {
    size_t n_grants = 0;
    for (const phy::PdcchPdu& pdcch : request.ul_dci.pdcch) {
      n_grants += pdcch.dci.size();
    }
    const int slot = request.dl_tti.slot.slot % 10;
    if ((slot == 6 || slot == 7) && n_grants >= 2) {
      ++n_slots;
      n_with_data += request.dl_tti.pdsch.empty() ? 0U : 1U;
    }
  }
  std::printf("%zu of %zu slots with two grants and more have a PDSCH\n", n_with_data, n_slots);
  EXPECT_GE(n_slots, 100U);
  // 8 CCEs are 48 PRBs.
  EXPECT_EQ(loop.most_held_rbs(), 24U);
  expect_clean(loop);
}

// 2.2, rule 3: a grant that goes out before the results of the period before are there leaves the
// RBs of those PUSCHs alone, or their repetitions would have to wait for another period.
TEST(Grants, RepetitionsFindTheirRbs) {
  LoopSetup setup;
  setup.n_rb = 51;
  setup.proactive = false;
  // Each DCI takes the whole CORESET, so the grants spread over all DL slots.
  setup.ues.assign(4, full_buffer(-4, 15.4, 45));
  ClosedLoop loop(setup);
  for (size_t i = 0; i < 4; ++i) {
    loop.set_traffic(i, Traffic::None, Traffic::Full);
  }
  loop.run(kSecond);
  std::mt19937_64 engine(5);
  loop.on_crc = [&](size_t, phy::CrcEntry& crc, bool&) {
    crc.tb_ok = crc.tb_ok && std::uniform_real_distribution<>(0, 1)(engine) > 0.3;
  };
  loop.recorded.emplace();
  loop.run(2 * kSecond);
  std::map<std::pair<Rnti, uint8_t>, int64_t> last;
  size_t n = 0;
  size_t n_in_time = 0;
  for (const phy::UlTtiRequest& request : loop.recorded->ul) {
    for (const phy::PuschPdu& pdu : request.pusch) {
      const int64_t slot = slot_index(request.slot);
      int64_t& before = last[{pdu.rnti, pdu.harq_id}];
      if (!pdu.new_data && before != 0) {
        ++n;
        n_in_time += slot - before == 10 ? 1U : 0U;
      }
      before = slot;
    }
  }
  std::printf("%zu of %zu repetitions one period after the PUSCH before\n", n_in_time, n);
  EXPECT_GE(n, 200U);
  EXPECT_GE(n_in_time, n * 95 / 100);
  expect_clean(loop);
}

// 2.12: Dtx leaves the UE a grant for its requests, RlcMaxRetx nothing at all.
TEST(Grants, ServiceAfterALinkFailure) {
  LoopSetup setup;
  setup.ues = std::vector<UeSetup>{full_buffer(25)};
  ClosedLoop loop(setup);
  loop.run(200);
  loop.scheduler().set_service(UeIndex{0}, Service::RequestsOnly);
  loop.run(kSecond / 10);
  loop.recorded.emplace();
  loop.run(400);
  size_t grants = 0;
  for (const phy::DlSlotRequest& request : loop.recorded->dl) {
    EXPECT_TRUE(request.dl_tti.pdsch.empty());
    grants += request.ul_dci.pdcch.empty() ? 0U : 1U;
  }
  for (const phy::UlTtiRequest& request : loop.recorded->ul) {
    for (const phy::PuschPdu& pdu : request.pusch) {
      EXPECT_LE(pdu.freq.n_vrb, 2U);  // 128 bytes with 64QAM
    }
  }
  EXPECT_GT(grants, 0U);
  loop.scheduler().set_service(UeIndex{0}, Service::None);
  loop.run(40);
  loop.recorded.emplace();
  loop.run(400);
  for (const phy::DlSlotRequest& request : loop.recorded->dl) {
    EXPECT_TRUE(request.dl_tti.pdsch.empty() && request.ul_dci.pdcch.empty());
  }
  loop.scheduler().set_service(UeIndex{0}, Service::Full);
  loop.restart_counters();
  loop.run(kSecond);
  EXPECT_GT(loop.dl_mbps(0), 50);
  EXPECT_GT(loop.ul_mbps(0), 10);
  expect_clean(loop);
}

// 2.6: a UE that has lost its SR resource is asked instead.
TEST(Grants, UeWithoutRequestsIsAsked) {
  LoopSetup setup;
  setup.proactive = false;
  UeSetup ue = full_buffer(25);
  ue.flows = std::vector<Flow>{signalling(1)};
  setup.ues = std::vector<UeSetup>{ue};
  ClosedLoop loop(setup);
  loop.run(200);
  loop.recorded.emplace();
  loop.run(400);
  EXPECT_TRUE(std::all_of(loop.recorded->ul.begin(), loop.recorded->ul.end(),
                          [](const phy::UlTtiRequest& request) { return request.pusch.empty(); }));
  loop.release_periodic(0);
  loop.run(40);
  loop.recorded.emplace();
  loop.run(400);
  size_t n = 0;
  for (const phy::UlTtiRequest& request : loop.recorded->ul) {
    n += request.pusch.size();
  }
  EXPECT_EQ(n, 20U);  // every 10 ms
  loop.add_ul_packet(0, 1, 100);
  loop.run(60);
  EXPECT_EQ(loop.seen(0).ul.delay_ms.at(1).size(), 1U);
  EXPECT_LE(loop.seen(0).ul.delay_ms.at(1).at(0), 20);
  expect_clean(loop);
}

// 2.11: is_active() is all that DRX changes here.
TEST(Grants, NothingForASleepingUe) {
  LoopSetup setup;
  setup.ues = std::vector<UeSetup>{full_buffer(25)};
  ClosedLoop loop(setup);
  loop.run(200);
  loop.config(0).sched.drx.enabled = true;  // its active time is over
  loop.recorded.emplace();
  loop.run(400);
  for (const phy::DlSlotRequest& request : loop.recorded->dl) {
    EXPECT_TRUE(request.dl_tti.pdcch.empty() && request.ul_dci.pdcch.empty());
  }
}

// --- Place in the slot --------------------------------------------------------------------------

// 2.4: an SSB in the middle of the carrier leaves 43 RBs below and 42 above it. A PDSCH is on one
// side: the wider one for the first UE, the other one for the second.
TEST(Place, BothSidesOfTheSsb) {
  LoopSetup setup;
  setup.ues = std::vector<UeSetup>{full_buffer(25), full_buffer(25)};
  ClosedLoop loop(setup);
  loop.run(400);
  loop.recorded.emplace();
  loop.run(800);
  size_t n = 0;
  for (const phy::DlSlotRequest& request : loop.recorded->dl) {
    if (request.dl_tti.ssb.empty()) {
      continue;
    }
    ++n;
    ASSERT_EQ(request.dl_tti.pdsch.size(), 2U);
    EXPECT_NE(request.dl_tti.pdsch[0].rnti, request.dl_tti.pdsch[1].rnti);
    const bool repeats = !request.dl_tti.pdsch[0].new_data || !request.dl_tti.pdsch[1].new_data;
    if (!repeats) {
      EXPECT_EQ(request.dl_tti.pdsch[0].freq.n_vrb, 43);
      EXPECT_EQ(request.dl_tti.pdsch[1].freq.n_vrb, 42);
    }
  }
  EXPECT_EQ(n, 20U);  // every 20 ms
  expect_clean(loop);
}

// Every item of CellConfig.periodic_csi_rs is spared, whatever its row and type, and counts for the
// code rate: a UE need not decode an initial transmission above 0.95 (TS 38.214 5.1.3). In slot 11
// the TRS take 6 REs of an RB, the resource for CQI 1 and the zero power one of the CSI-IM, row 4,
// 4 more: MCS 27 would be at 0.926 * 132 / 121 = 1.01. The TB size knows nothing of them, because
// RRC configures no xOverhead (2.4).
// What is urgent goes first, but it does not bring the other data of the UE to the front: that
// comes after the UE that has nothing else.
TEST(Place, UrgentDataLeavesTheRestToOthers) {
  LoopSetup setup;
  setup.ues = std::vector<UeSetup>{full_buffer(25), full_buffer(25)};
  setup.ues[0].flows.push_back(voice(2, 80, false, false));
  ClosedLoop loop(setup);
  loop.set_traffic(1, Traffic::Full, Traffic::None);
  loop.run(400);
  size_t n = 0;
  for (int i = 0; i < 60; ++i) {
    loop.add_dl_packet(0, drb_lcid(2), 80);
    loop.recorded.emplace();
    loop.run(1);
    if (loop.recorded->dl.size() == 1 && loop.recorded->dl[0].dl_tti.pdsch.size() == 2) {
      const auto& pdsch = loop.recorded->dl[0].dl_tti.pdsch;
      const bool first_is_0 = pdsch[0].rnti == kFirstRefreshRnti;
      const phy::PdschPdu& urgent = pdsch[first_is_0 ? 0 : 1];
      const phy::PdschPdu& other = pdsch[first_is_0 ? 1 : 0];
      if (urgent.new_data && other.new_data && urgent.reserved.empty() &&
          loop.recorded->dl[0].dl_tti.ssb.empty()) {
        ++n;
        EXPECT_LE(urgent.freq.n_vrb, 3U);
        EXPECT_GE(other.freq.n_vrb, 100U);
      }
    }
    loop.run(12);
  }
  EXPECT_GE(n, 20U);
  expect_clean(loop);
}

// TS 38.214 5.1.3: the CSI-RS may lift the code rate of a repetition above 0.95, and for a UE that
// has missed the DCIs before it is an initial transmission. ClosedLoop complains then.
TEST(Place, RepetitionsBesideTheCsiRsCanBeDecoded) {
  LoopSetup setup;
  setup.n_rb = 51;
  setup.ues = std::vector<UeSetup>{full_buffer(40)};
  ClosedLoop loop(setup);
  // Less than the 0.1 of the outer loop, so the MCS stays as high as it can be.
  loop.drop_dcis(0, 0.08);
  loop.run(30 * kSecond);
  std::printf("8 %% of the DCIs lost: DL %.1f Mb/s\n", loop.dl_mbps(0));
  EXPECT_GT(loop.dl_mbps(0), 40);
  expect_clean(loop);
}

TEST(Place, CsiRsLowerTheMcs) {
  LoopSetup setup;
  setup.ues = std::vector<UeSetup>{full_buffer(40)};
  ClosedLoop loop(setup);
  loop.run(kSecond);
  loop.recorded.emplace();
  loop.run(400);
  size_t n = 0;
  for (const phy::DlSlotRequest& request : loop.recorded->dl) {
    const uint32_t place = slot_index(request.dl_tti.slot) % 40;
    for (const phy::PdschPdu& pdu : request.dl_tti.pdsch) {
      uint32_t taken = 0;
      uint32_t zero_power = 0;
      for (const phy::ReservedRe& reserved : pdu.reserved) {
        taken += static_cast<uint32_t>(std::popcount(unsigned{reserved.re_mask}));
        zero_power += reserved.symbol_mask == 1U << 12 && reserved.re_mask == 0xF0 ? 1U : 0U;
        EXPECT_LE(reserved.start_crb, pdu.bwp_start_crb);
        EXPECT_GE(reserved.start_crb + reserved.n_rb, pdu.bwp_start_crb + pdu.bwp_size);
      }
      EXPECT_EQ(taken, place == 11 ? 11U : place == 12 ? 6U : 0U) << place;
      EXPECT_EQ(zero_power, place == 11 ? 1U : 0U);
      const auto n_data_symbols =
          static_cast<uint32_t>(pdu.n_symbols - std::popcount(unsigned{pdu.dmrs_symbol_mask}));
      const uint32_t n_bits = pdu.freq.n_vrb * (12 * n_data_symbols - taken) * pdu.qam_order;
      EXPECT_LE(8 * pdu.tb_size_bytes + 24, 0.95 * n_bits);
      if (taken != 0) {
        ++n;
        // and not lower than it has to be: the next MCS is about 5 % more
        EXPECT_GE(8 * pdu.tb_size_bytes + 24, 0.88 * n_bits);
      }
    }
  }
  EXPECT_EQ(n, 20U);  // slots 11 and 12 of 40
}

// --- UEs come and go ----------------------------------------------------------------------------

TEST(Ues, ConfigurationKeepsWhatIsKnown) {
  LoopSetup setup;
  setup.n_rb = 51;
  UeSetup ue = full_buffer(20);
  ue.flows = std::vector<Flow>{signalling(1), voice(1, 80, true, true)};
  setup.ues = std::vector<UeSetup>{ue, full_buffer(20), full_buffer(20)};
  ClosedLoop loop(setup);
  loop.run(kSecond);
  Scheduler& scheduler = loop.scheduler();
  const LcSchedState before = scheduler.channels(UeIndex{0})[1];
  EXPECT_LT(before.gfbr_dl_tokens, 8000);  // 80 bytes in 20 ms over 2 s
  EXPECT_GT(before.gfbr_dl_tokens, 7000);
  const UeSchedState used = scheduler.state(UeIndex{0});

  // The same with one more channel
  UeL2Config config = loop.config(0);
  config.channels.push_back(best_effort(2, Traffic::None, Traffic::None).channel);
  scheduler.set_config(UeIndex{0}, config, true);
  EXPECT_TRUE(scheduler.state(UeIndex{0}).fallback_only);
  ASSERT_EQ(scheduler.channels(UeIndex{0}).size(), 3U);
  EXPECT_EQ(scheduler.channels(UeIndex{0})[1].gfbr_dl_tokens, before.gfbr_dl_tokens);
  EXPECT_EQ(scheduler.state(UeIndex{0}).ambr_dl_tokens, used.ambr_dl_tokens);
  EXPECT_TRUE(scheduler.channels(UeIndex{0})[1].dl_open);
  EXPECT_FALSE(scheduler.channels(UeIndex{0})[2].dl_open);  // until ResumeBearers

  // The others are still found after one has left.
  scheduler.remove_ue(UeIndex{1});
  EXPECT_EQ(scheduler.state(UeIndex{0}).ue.index, UeIndex{0});
  EXPECT_EQ(scheduler.state(UeIndex{2}).ue.index, UeIndex{2});
  scheduler.add_ue({UeIndex{1}, 2}, loop.config(1), slot_point(5000));
  EXPECT_EQ(scheduler.state(UeIndex{1}).ue.generation, 2);
  EXPECT_TRUE(scheduler.state(UeIndex{1}).fallback_only);
  EXPECT_TRUE(scheduler.channels(UeIndex{1})[0].dl_open);
}

// 2.6: contention is resolved by a grant for new data to the C-RNTI, and what Msg3 says about the
// buffers counts.
TEST(Ues, RandomAccessGetsAGrant) {
  LoopSetup setup;
  setup.proactive = false;
  UeSetup ue = full_buffer(25);
  ue.flows = std::vector<Flow>{signalling(1)};
  setup.ues = std::vector<UeSetup>{ue};
  ClosedLoop loop(setup);
  loop.run(200);
  UlControl msg3{};
  msg3.bsr = BsrReport{.format = BsrReport::Format::Short,
                       .lcg_mask = 1,
                       .n_sizes = 1,
                       .sizes = {12}};  // up to 384 bytes in LCG 0 (TS 38.321 Table 6.1.3.1-1)
  loop.scheduler().on_random_access(UeIndex{0}, msg3, slot_point(203));
  EXPECT_FALSE(loop.scheduler().is_out_of_sync(UeIndex{0}));
  loop.recorded.emplace();
  loop.run(20);
  size_t n = 0;
  for (const phy::UlTtiRequest& request : loop.recorded->ul) {
    for (const phy::PuschPdu& pdu : request.pusch) {
      EXPECT_TRUE(pdu.new_data);
      if (n++ == 0) {
        EXPECT_GE(pdu.tb_size_bytes, 384U);
      }
    }
  }
  EXPECT_GE(n, 1U);
}

// A UE that comes back by random access waits for another TB (TS 38.321 5.1.5). What waits for a
// repetition does not help it, and neither does process 0: after a DCI that the UE has missed, the
// next one there has the NDI that it knows.
TEST(Ues, ReturningUeGetsANewTbFirst) {
  struct Case {
    bool undecodable;    // before: L1 hears the PUSCHs, but the TBs are lost
    int64_t deaf_slots;  // in which the cell has not noticed yet that the UE is gone
  };
  for (const Case& c : {Case{true, 1}, Case{true, 60}, Case{false, 60}}) {
    LoopSetup setup;
    setup.n_rb = 51;
    setup.ues = std::vector<UeSetup>{full_buffer(25), full_buffer(25)};
    ClosedLoop loop(setup);
    loop.set_traffic(1, Traffic::Full, Traffic::None);  // two PUSCHs in a period for the first one
    loop.run(400);
    loop.on_crc = [&](size_t ue, phy::CrcEntry& crc, bool&) {
      crc.tb_ok = crc.tb_ok && (ue != 0 || !c.undecodable);
    };
    loop.run(20);
    loop.drop_dcis(0, 1);
    loop.run(c.deaf_slots);
    loop.scheduler().set_service(UeIndex{0}, Service::RequestsOnly);
    loop.run(120);
    loop.on_crc = nullptr;
    EXPECT_NE(loop.harq(0).ul_repeat() & ~1U, 0U);
    EXPECT_TRUE(c.undecodable || (loop.harq(0).ul_repeat() & 1U) != 0);

    // Its SR resource is gone, and it gets fallback DCIs until RRC has given it another (2.6).
    loop.drop_dcis(0, 0);
    loop.scheduler().set_service(UeIndex{0}, Service::Full);
    loop.release_periodic(0);
    loop.set_fallback(0, true);
    loop.return_by_random_access(0);
    loop.run(40);
    EXPECT_EQ(loop.unhelpful_grants(0), 0);
    EXPECT_GE(loop.slots_to_new_grant(0), 0);
    // Within a period of the TDD pattern: the result of a PUSCH one period before comes first (2.2,
    // rule 3).
    EXPECT_LE(loop.slots_to_new_grant(0), 10);
    // The old TBs follow, also with DCI 0_0 only. The grants that ask the UE come and go.
    loop.set_traffic(0, Traffic::None, Traffic::None);
    loop.run(400);
    uint8_t most_free = 0;
    for (int i = 0; i < 40; ++i) {
      loop.run(1);
      most_free = std::max(most_free, loop.scheduler().state(UeIndex{0}).ul_free_harq);
    }
    EXPECT_EQ(most_free, 16);
    expect_clean(loop);
  }
}

// 2.10, 2.12: while the UE is lost it gets no PDSCH, repetitions included. The TBs that it has not
// acknowledged go first when it is back, as they were: same NDI, RV 0. It has missed their DCIs, so
// with another toggled NDI it would take the next TB for one that it has, and drop it. Only the
// Timing Advance Command after a random access goes before them.
TEST(Ues, UnacknowledgedDlTbsWaitForTheUe) {
  enum class Way { Sr, RandomAccess, LostTiming };
  for (const Way way : {Way::Sr, Way::RandomAccess, Way::LostTiming}) {
    LoopSetup setup;
    UeSetup ue = full_buffer(25);
    ue.flows = std::vector<Flow>{signalling(1), best_effort(1, Traffic::None, Traffic::None)};
    setup.ues = std::vector<UeSetup>{ue};
    ClosedLoop loop(setup);
    loop.run(400);
    loop.restart_counters();
    loop.drop_dcis(0, 1);
    constexpr size_t kTbs = 3;
    for (size_t i = 0; i < kTbs; ++i) {
      loop.add_dl_packet(0, drb_lcid(1), 1000);
      loop.run(1);
    }
    loop.run(20);
    loop.scheduler().set_service(UeIndex{0}, Service::RequestsOnly);
    if (way == Way::LostTiming) {
      loop.lose_timing(0);
    }
    loop.run(10);  // what was sent before is on the air and its results come
    const uint32_t waiting = loop.harq(0).dl_repeat();
    EXPECT_EQ(std::popcount(waiting), int{kTbs});
    loop.add_dl_packet(0, drb_lcid(1), 1000);  // new data has to wait, too
    loop.recorded.emplace();
    loop.run(200);
    for (const phy::DlSlotRequest& request : loop.recorded->dl) {
      EXPECT_TRUE(request.dl_tti.pdsch.empty() && request.dl_tti.pdcch.empty());
    }
    EXPECT_EQ(loop.harq(0).dl_repeat(), waiting);

    loop.set_dl_snr(0, 40);  // one repetition of each is enough
    loop.drop_dcis(0, 0);
    loop.scheduler().set_service(UeIndex{0}, Service::Full);
    if (way != Way::Sr) {
      loop.release_periodic(0);
      loop.set_fallback(0, true);
      loop.return_by_random_access(0);
    }
    loop.recorded.emplace();
    loop.run(60);
    loop.set_fallback(0, false);
    loop.run(100);
    std::vector<bool> are_new;
    for (const phy::DlSlotRequest& request : loop.recorded->dl) {
      for (const phy::PdschPdu& pdu : request.dl_tti.pdsch) {
        are_new.push_back(pdu.new_data);
        EXPECT_EQ(pdu.rv, 0);
      }
    }
    const std::vector<bool> expected = way == Way::Sr
                                           ? std::vector<bool>{false, false, false, true}
                                           : std::vector<bool>{true, false, false, false};
    ASSERT_GE(are_new.size(), expected.size());
    EXPECT_TRUE(std::equal(expected.begin(), expected.end(), are_new.begin()));
    // The rest is what the new data still needs with a careful MCS (2.9).
    EXPECT_EQ(std::count(are_new.begin(), are_new.end(), false), 3);
    EXPECT_EQ(loop.harq(0).dl_repeat(), 0U);
    // Nothing is lost: ClosedLoop delivers a TB only if the UE takes it for a new one.
    EXPECT_EQ(loop.seen(0).dl.delay_ms.at(drb_lcid(1)).size(), kTbs + 1);
    EXPECT_EQ(loop.seen(0).t_a_commands, way == Way::Sr ? 0U : 1U);
    expect_clean(loop);
  }
}

// 2.6, 2.10: the timer of the UE has expired between the RAR, whose timing it has ignored for that
// reason, and Msg3. It cannot even send a HARQ-ACK before it has a command. That goes before the
// TBs that wait, also as a repetition, or the UE would stay mute.
TEST(Ues, CommandComesFirstAfterARandomAccess) {
  for (const bool misses_the_first : {false, true}) {
    LoopSetup setup;
    setup.n_rb = 51;
    setup.ues = std::vector<UeSetup>{full_buffer(25)};
    ClosedLoop loop(setup);
    loop.run(400);
    loop.drop_dcis(0, 1);
    loop.run(60);
    loop.scheduler().set_service(UeIndex{0}, Service::RequestsOnly);
    loop.lose_timing(0);
    loop.run(20);
    EXPECT_GE(std::popcount(unsigned{loop.harq(0).dl_repeat()}), 10);
    loop.scheduler().set_service(UeIndex{0}, Service::Full);
    loop.return_by_random_access(0, false);
    if (misses_the_first) {
      loop.run(10);
    }
    loop.drop_dcis(0, 0);
    loop.restart_counters();
    int n_slots = 0;
    for (; n_slots < 200 && !loop.is_aligned(0); ++n_slots) {
      loop.run(1);
    }
    // The lead of 3 slots and 2 UL slots. With a repetition 8 more to the HARQ-ACK, 2 to its
    // result, and the lead again; 10 of them are over.
    EXPECT_LE(n_slots, misses_the_first ? 8 : 6);
    loop.run(100);
    EXPECT_GT(loop.dl_mbps(0), 20);
    EXPECT_GT(loop.ul_mbps(0), 5);
    EXPECT_FALSE(loop.scheduler().is_out_of_sync(UeIndex{0}));
    expect_clean(loop);
  }
}

// The timer of the gNB expires before that of the UE, whose buffers are still full then. It has
// missed the last DCIs, so for some processes the next toggled NDI is the one that it knows, and
// would mean the old TB again.
TEST(Ues, GrantsAfterALostTimingAreNewOnes) {
  LoopSetup setup;
  setup.n_rb = 51;
  setup.ues = std::vector<UeSetup>{full_buffer(25)};
  ClosedLoop loop(setup);
  loop.run(400);
  loop.drop_dcis(0, 1);
  loop.run(20);
  loop.scheduler().set_service(UeIndex{0}, Service::RequestsOnly);
  loop.lose_timing(0, false);
  loop.run(20);
  EXPECT_EQ(loop.harq(0).ul_free(), 0xFFFFU);
  loop.drop_dcis(0, 0);
  loop.scheduler().set_service(UeIndex{0}, Service::Full);
  loop.return_by_random_access(0);
  loop.restart_counters();
  loop.run(200);
  EXPECT_EQ(loop.unhelpful_grants(0), 0);
  EXPECT_GT(loop.ul_mbps(0), 8);
  expect_clean(loop);
}

// The UE is lost with TBs on all RBs in all its processes. No DCI 1_0, which reaches the RBs of
// CORESET 0 alone, can say their size, so they wait for the end of the fallback, which only an RRC
// message can bring (2.6). For that one TB has to give way, and no more than one: the UE may have
// missed its first DCI. With 8 processes the time of a HARQ-ACK is enough to take them all.
TEST(Ues, RrcGetsAProcessInTheFallback) {
  // The TBs of the second UE differ from those of DCI 1_0 in nothing but the RBs.
  for (const bool dl_qam256 : {true, false}) {
    LoopSetup setup;
    setup.ues = std::vector<UeSetup>{full_buffer(40)};
    setup.ues[0].dl_qam256 = dl_qam256;
    setup.ues[0].dl_additional_pos = dl_qam256 ? 1 : 2;
    setup.ues[0].dl_processes = 8;
    ClosedLoop loop(setup);
    loop.run(400);
    loop.drop_dcis(0, 1);
    loop.run(100);
    ASSERT_EQ(loop.harq(0).dl_free(), 0U);
    loop.scheduler().set_service(UeIndex{0}, Service::RequestsOnly);
    loop.lose_timing(0);
    loop.run(100);
    ASSERT_EQ(loop.harq(0).dl_repeat(), 0xFFU);

    loop.drop_dcis(0, 0);
    loop.set_traffic(0, Traffic::None, Traffic::None);
    loop.scheduler().set_service(UeIndex{0}, Service::Full);
    loop.release_periodic(0);
    loop.set_fallback(0, true);
    loop.return_by_random_access(0);
    loop.restart_counters();
    loop.add_dl_packet(0, 1, 300);
    loop.run(100);
    ASSERT_EQ(loop.seen(0).dl.delay_ms.at(1).size(), 1U);
    // 4 transmissions with a HARQ-ACK (2.3), each a period of the TDD pattern, then the message.
    // The first one waits for a DL slot whose HARQ-ACK goes into the right UL slot.
    EXPECT_LE(loop.seen(0).dl.delay_ms.at(1).front(), 6 * 5);
    EXPECT_EQ(std::popcount(unsigned{loop.harq(0).dl_repeat()}), 7);

    loop.set_fallback(0, false);
    loop.run(100);
    EXPECT_EQ(loop.harq(0).dl_repeat(), 0U);
    expect_clean(loop, 1);
  }
}

// The same with TBs of one RB from MCS 22 of the 256QAM table: 101 bytes. With the 64QAM of DCI 1_0
// their code rate is above 0.95 in every slot (TS 38.214 5.1.3), so there is nothing to wait for.
TEST(Ues, DenseTbsDoNotBlockRrc) {
  constexpr uint8_t kMcs = 22;  // of the 256QAM table
  LoopSetup setup;
  UeSetup ue = full_buffer(21);
  ue.dl_processes = 8;
  ue.flows = std::vector<Flow>{signalling(1), best_effort(1, Traffic::Periodic, Traffic::None)};
  ue.flows.at(1).packet_bytes = 80;
  ue.flows.at(1).period_slots = 1;
  setup.ues = std::vector<UeSetup>{ue};
  ClosedLoop loop(setup);
  loop.recorded.emplace();
  loop.run(400);
  std::set<int64_t> csi_rs;  // the slots with CSI-RS, of 40
  for (const phy::DlSlotRequest& request : loop.recorded->dl) {
    for (const phy::PdschPdu& pdu : request.dl_tti.pdsch) {
      if (!pdu.reserved.empty()) csi_rs.insert(slot_index(request.dl_tti.slot) % 40);
    }
  }
  // The outer loop moves the MCS around this one.
  for (int i = 0; i < 400; ++i) {
    loop.set_traffic(0, Traffic::None, Traffic::None);
    loop.run(20);
    if (loop.scheduler().state(UeIndex{0}).dl_mcs == kMcs) break;
    loop.set_traffic(0, Traffic::Periodic, Traffic::None);
    loop.run(50);
  }
  ASSERT_EQ(loop.scheduler().state(UeIndex{0}).dl_mcs, kMcs);
  loop.drop_dcis(0, 1);
  for (int i = 0; i < 1000 && loop.harq(0).dl_free() != 0; ++i) {
    loop.recorded.emplace();
    loop.run(1);
    const int64_t next = slot_index(loop.recorded->dl.at(0).dl_tti.slot) + 1;
    // One packet for each TB: repetitions may have the slots before.
    if (next % 10 < 7 && csi_rs.count(next % 40) == 0 &&
        loop.scheduler().state(UeIndex{0}).channels[1].pending_bytes == 0) {
      loop.add_dl_packet(0, drb_lcid(1), 80);
    }
  }
  loop.scheduler().set_service(UeIndex{0}, Service::RequestsOnly);
  loop.lose_timing(0);
  loop.run(100);
  ASSERT_EQ(loop.harq(0).dl_repeat(), 0xFFU);
  for (uint8_t id = 0; id < 8; ++id) {
    ASSERT_EQ(loop.harq(0).dl_tb(id).mcs, kMcs);
    ASSERT_EQ(loop.harq(0).dl_tb(id).n_rb, 1);
  }
  loop.drop_dcis(0, 0);
  loop.scheduler().set_service(UeIndex{0}, Service::Full);
  loop.release_periodic(0);
  loop.set_fallback(0, true);
  loop.return_by_random_access(0);
  loop.restart_counters();
  loop.add_dl_packet(0, 1, 300);
  loop.run(100);
  ASSERT_EQ(loop.seen(0).dl.delay_ms.at(1).size(), 1U);
  EXPECT_LE(loop.seen(0).dl.delay_ms.at(1).front(), 6 * 5);
  loop.set_fallback(0, false);
  loop.run(100);
  EXPECT_EQ(loop.harq(0).dl_repeat(), 0U);
  expect_clean(loop, 1);
}

// 2.9: a UE comes back in a much worse place, by a re-establishment or by a random access. It has
// no CSI resources, so nothing tells but what it answers. The RRC message that gives it new ones
// must arrive before RLC and RRC lose their patience (6.6: 1 s).
TEST(Ues, RrcReachesAUeInAWorsePlace) {
  for (const bool by_random_access : {false, true}) {
    for (const double snr_db : {0.0, -4.0}) {
      std::vector<double> delays;
      for (uint64_t seed = 1; seed <= 20; ++seed) {
        LoopSetup setup;
        setup.n_rb = 51;
        setup.seed = seed;
        setup.ues = std::vector<UeSetup>{full_buffer(25), full_buffer(20)};
        ClosedLoop loop(setup);
        loop.run(400);
        loop.set_traffic(0, Traffic::None, Traffic::None);
        loop.run(400);
        // Out of reach, so no CQI tells of the new place.
        loop.on_uci = [](size_t ue, phy::UciEntry& uci) {
          if (ue == 0) {
            uci.harq.detection.state = uci.csi1.detection.state = phy::DetState::Dtx;
          }
        };
        loop.set_dl_snr(0, snr_db);
        if (by_random_access) {
          loop.scheduler().set_service(UeIndex{0}, Service::RequestsOnly);
          loop.lose_timing(0);
          loop.run(20);
          loop.scheduler().set_service(UeIndex{0}, Service::Full);
          loop.release_periodic(0);
          loop.set_fallback(0, true);
          loop.return_by_random_access(0);
        } else {
          loop.reestablish(0);
        }
        loop.on_uci = nullptr;
        loop.restart_counters();
        loop.add_dl_packet(0, 1, 400);
        loop.run(kSecond);
        const auto& all = loop.seen(0).dl.delay_ms;
        delays.push_back(all.count(1) != 0 ? all.at(1).front() : 1000);
        expect_clean(loop);
      }
      std::printf("%s at %.0f dB instead of 25: median %.1f, worst %.1f ms\n",
                  by_random_access ? "random access" : "re-establishment", snr_db,
                  percentile(delays, 0.5), percentile(delays, 1));
      EXPECT_LE(percentile(delays, 0.5), snr_db == 0 ? 20 : 60);
      EXPECT_LE(percentile(delays, 1), 200);
    }
  }
}

// 2.10: the timer has expired and the UL processes are released, so nothing is on the air any more
// that would count against what the UE has reported.
TEST(Ues, LostTimingEndsAllGrants) {
  LoopSetup setup;
  setup.ues = std::vector<UeSetup>{full_buffer(25)};
  ClosedLoop loop(setup);
  loop.run(400);
  while (loop.scheduler().state(UeIndex{0}).ul_granted_bytes == 0) {
    loop.run(1);
  }
  loop.lose_timing(0);
  loop.run(1);
  EXPECT_EQ(loop.scheduler().state(UeIndex{0}).ul_granted_bytes, 0U);
}

// The TB of process 0 is gone with Msg3, so its bytes are not on the air any more.
TEST(Ues, RandomAccessEndsTheGrantOfProcessZero) {
  LoopSetup setup;
  setup.proactive = false;
  UeSetup ue = full_buffer(25);
  ue.flows = std::vector<Flow>{signalling(1)};
  setup.ues = std::vector<UeSetup>{ue};
  ClosedLoop loop(setup);
  loop.run(200);
  loop.drop_dcis(0, 1);
  loop.add_ul_packet(0, 1, 100);
  loop.run(40);
  EXPECT_GE(loop.scheduler().state(UeIndex{0}).ul_granted_bytes, 128U);
  loop.return_by_random_access(0);
  loop.run(1);
  EXPECT_EQ(loop.scheduler().state(UeIndex{0}).ul_granted_bytes, 0U);
}

// --- The first connection (2.6)
// -------------------------------------------------------------------

// Msg4 has its HARQ-ACK on the common resources, and is repeated while the HARQ-ACK does not come.
// Once the UE has applied the RRCSetup, it answers on resources of its own, and only its SR tells
// that it is there. From then on, while Msg4 is repeated and when the PUSCH has ended that, the UE
// must not get a grant for the slot of such a HARQ-ACK: it cannot send both.
TEST(Connection, NoPuschWithTheHarqAckOfMsg4) {
  for (const size_t ue : {0U, 6U}) {  // SR in slot 8 and 18, SR in slot 9 and 19
    LoopSetup setup;
    setup.n_rb = 51;
    setup.connections = true;
    setup.ues.assign(7, full_buffer(20));
    ClosedLoop loop(setup);
    for (size_t i = 0; i < setup.ues.size(); ++i) {
      loop.set_traffic(i, Traffic::None, i == 3 ? Traffic::Full : Traffic::None);
    }
    loop.run(100);
    int to_lose = 0;
    loop.on_uci = [&](size_t sender, phy::UciEntry& uci) {
      if (sender == ue && uci.harq.n_bits != 0 && to_lose > 0) {
        --to_lose;
        uci.harq.detection.state = phy::DetState::Dtx;
      }
    };
    for (int i = 0; i < 60; ++i) {
      to_lose = i % 3 == 0 ? 0 : 20;
      loop.restart_counters();
      loop.connect(ue, 2 + i % 20);  // Msg4 and its repetitions in all slots of a period
      loop.run(150);
      ASSERT_EQ(loop.seen(ue).ul.delay_ms.count(1), 1U) << i;  // the RRCSetupComplete
      EXPECT_LE(loop.seen(ue).ul.delay_ms.at(1).front(), 20) << i;
      to_lose = 0;
      loop.set_fallback(ue, false);
      loop.add_dl_packet(ue, 1, 300);
      loop.add_ul_packet(ue, 1, 100);
      loop.run(60);
      EXPECT_EQ(loop.seen(ue).dl.delay_ms.at(1).size(), 1U) << i;
      EXPECT_EQ(loop.seen(ue).ul.delay_ms.at(1).size(), 2U) << i;
    }
    EXPECT_EQ(loop.random_access()->msg4_lost, 0U);
    expect_clean(loop);
  }
}

// --- Re-establishment (6.5) ---------------------------------------------------------------------

// The UE has released spCellConfig (TS 38.331 5.3.7.2) and expects data in the REs of the CSI-RS.
// The RRCReconfiguration that would tell it of them comes to the MAC when slot 11 of an even frame
// is scheduled, the first one with CSI-RS; it goes out in slot 13.
TEST(Reestablishment, NoPdschInTheSlotsWithCsiRs) {
  constexpr size_t kUe = 6;  // Its HARQ-ACKs have slot 8 and 18, so its PDSCHs slots 0 to 3.
  for (const int64_t first_slot : {11, 12}) {
    LoopSetup setup;
    // The other UE needs no repetitions, which would go first.
    setup.ues.assign(kUe + 1, full_buffer(40));
    ClosedLoop loop(setup);
    loop.run(400);
    loop.set_traffic(kUe, Traffic::None, Traffic::None);
    loop.run(400);
    loop.reestablish(kUe);
    loop.restart_counters();
    loop.run(37 + first_slot);  // the tick n schedules slot n + 3
    loop.add_dl_packet(kUe, 1, 300);
    loop.recorded.emplace();
    loop.run(20);
    std::vector<int64_t> slots;
    size_t others = 0;
    for (const phy::DlSlotRequest& request : loop.recorded->dl) {
      const int64_t place = slot_index(request.dl_tti.slot) % 40;
      for (const phy::PdschPdu& pdu : request.dl_tti.pdsch) {
        if (pdu.rnti == loop.harq(kUe).rnti()) {
          slots.push_back(place);
        } else if (place == 11 || place == 12) {
          ++others;
        }
      }
    }
    ASSERT_FALSE(slots.empty());
    EXPECT_EQ(slots.front(), 13);
    EXPECT_GE(others, 1U);  // the UE that knows the CSI-RS
    EXPECT_EQ(loop.seen(kUe).dl.delay_ms.at(1).size(), 1U);
    expect_clean(loop);
  }
}

// Seconds with nothing but SIB1, both directions, lost DCIs and slots: every PDSCH, HARQ-ACK and
// PUSCH is where the UE expects it. ClosedLoop complains otherwise.
TEST(Reestablishment, UeLivesOnTheCommonConfiguration) {
  LoopSetup setup;
  setup.n_rb = 51;
  setup.lost_dl_slots = 0.01;
  setup.ues = std::vector<UeSetup>{full_buffer(15), full_buffer(20)};
  ClosedLoop loop(setup);
  loop.run(400);
  loop.set_traffic(0, Traffic::None, Traffic::None);
  loop.run(400);
  loop.reestablish(0);
  loop.drop_dcis(0, 0.05);
  loop.restart_counters();
  constexpr int kPackets = 200;
  for (int i = 0; i < kPackets; ++i) {
    loop.add_dl_packet(0, 1, 300);  // more than one TB for the two
    loop.add_dl_packet(0, 1, 300);
    loop.add_ul_packet(0, 1, 60);
    loop.run(37);
  }
  loop.run(200);
  EXPECT_EQ(loop.seen(0).dl.delay_ms.at(1).size(), size_t{2} * kPackets);
  EXPECT_EQ(loop.seen(0).ul.delay_ms.at(1).size(), size_t{kPackets});
  EXPECT_GT(loop.seen(0).dl.repeats, 5U);
  std::printf("without a configuration: 98 %% of the packets within %.1f ms DL, %.1f ms UL\n",
              percentile(loop.seen(0).dl.delay_ms.at(1), 0.98),
              percentile(loop.seen(0).ul.delay_ms.at(1), 0.98));

  // With the new configuration it is as before, CSI-RS slots included.
  loop.complete_reconfiguration(0);
  loop.drop_dcis(0, 0);
  loop.set_traffic(0, Traffic::Full, Traffic::Full);
  loop.run(100);
  loop.recorded.emplace();
  loop.run(400);
  size_t in_csi_rs_slots = 0;
  for (const phy::DlSlotRequest& request : loop.recorded->dl) {
    for (const phy::PdschPdu& pdu : request.dl_tti.pdsch) {
      in_csi_rs_slots += pdu.rnti == kFirstRefreshRnti + 1 && !pdu.reserved.empty() ? 1U : 0U;
      EXPECT_TRUE(pdu.rnti != kFirstRefreshRnti + 1 || pdu.vrb_context == phy::kVrbDedicated);
    }
  }
  EXPECT_GE(in_csi_rs_slots, 5U);  // about half of 20
  expect_clean(loop);
}

// --- While a configuration changes (2.4) ---------------------------------------------------------

TEST(Fallback, KeepsBothDirectionsGoing) {
  LoopSetup setup;
  setup.ues = std::vector<UeSetup>{full_buffer(22), full_buffer(22)};
  ClosedLoop loop(setup);
  loop.run(kSecond);
  // TBs of 256QAM are in HARQ when the change comes, and TBs of 64QAM when it is over.
  for (int i = 0; i < 40; ++i) {
    loop.set_fallback(0, true);
    loop.run(60 + i);
    loop.recorded.emplace();
    loop.run(20);
    for (const phy::DlSlotRequest& request : loop.recorded->dl) {
      for (const phy::PdschPdu& pdu : request.dl_tti.pdsch) {
        if (pdu.rnti == kFirstRefreshRnti) {
          EXPECT_EQ(pdu.vrb_context, phy::kVrbCss);
          EXPECT_EQ(pdu.mcs_table, phy::kMcsTable64Qam);
        }
      }
    }
    loop.recorded.reset();
    loop.set_fallback(0, false);
    loop.run(80);
  }
  std::printf("half of the time in fallback: DL %.1f, UL %.1f Mb/s; the other UE %.1f, %.1f\n",
              loop.dl_mbps(0), loop.ul_mbps(0), loop.dl_mbps(1), loop.ul_mbps(1));
  EXPECT_GT(loop.dl_mbps(0), 15);
  EXPECT_GT(loop.ul_mbps(0), 3);
  expect_clean(loop);
}

// Some TBs of DCI 1_1 have a size that no DCI 1_0 can say. An MCS without a code rate is no way out
// if the UE has missed the first DCI: the TB waits for the end of the fallback.
TEST(Fallback, UeKnowsTheSizeOfEveryTb) {
  LoopSetup setup;
  setup.ues = std::vector<UeSetup>{full_buffer(5)};
  ClosedLoop loop(setup);
  loop.set_traffic(0, Traffic::None, Traffic::None);
  loop.run(100);
  constexpr uint32_t kTbs = 200;
  for (uint32_t i = 0; i < kTbs; ++i) {
    loop.set_dl_snr(0, 5 + 0.1 * i);
    loop.run(40);  // a CQI report
    loop.drop_dcis(0, 1);
    loop.add_dl_packet(0, 1, 100 + 7919 * i % 5000);
    loop.run(10);
    loop.set_fallback(0, true);
    loop.drop_dcis(0, 0);
    loop.run(40);
    loop.set_fallback(0, false);
    loop.run(20);
  }
  loop.run(100);
  // None is stuck. A few are given up after 4 transmissions on less than half of their RBs.
  EXPECT_EQ(loop.harq(0).dl_free(), 0xFFFFU);
  EXPECT_GE(loop.seen(0).dl.delay_ms.at(1).size(), 9 * size_t{kTbs} / 10);
  expect_clean(loop);
}

// DCI 0_0 has no DAI, so a UE that has missed its last DL DCI puts one HARQ-ACK bit less on the
// PUSCH than the gNB expects, and L1 may read an ACK that nobody has sent. Grants with 0_0 and
// HARQ-ACKs therefore never share an UL slot (2.4). A UE that gets no other grants has one of the
// two UL slots in a TDD period for each, and both directions go on.
TEST(Fallback, HarqAcksAndGrantsHaveSlotsOfTheirOwn) {
  enum class Why { Reconfiguration, NoSrs, Reestablishment };
  for (const Why why : {Why::Reconfiguration, Why::NoSrs, Why::Reestablishment}) {
    for (const size_t ue : {0U, 6U}) {  // SR in slot 8 and 18, SR in slot 9 and 19
      LoopSetup setup;
      setup.n_rb = 51;
      setup.ues.assign(7, full_buffer(25));
      ClosedLoop loop(setup);
      for (size_t i = 0; i < setup.ues.size(); ++i) {
        if (i != ue && i != 3) {  // UE 3 has DCI 0_1 and 1_1.
          loop.set_traffic(i, Traffic::None, Traffic::None);
        }
      }
      loop.run(400);
      if (why == Why::Reconfiguration) {
        loop.set_fallback(ue, true);
      } else if (why == Why::NoSrs) {
        loop.release_periodic(ue);
      } else {
        loop.reestablish(ue);
      }
      loop.run(40);
      loop.recorded.emplace();
      loop.run(400);
      const Rnti rnti = loop.harq(ue).rnti();
      const auto is_ours = [&](const auto& pdu) { return pdu.rnti == rnti; };
      std::vector<int64_t> dl;
      std::vector<int64_t> ul;
      for (const phy::DlSlotRequest& request : loop.recorded->dl) {
        const auto& pdsch = request.dl_tti.pdsch;
        if (std::any_of(pdsch.begin(), pdsch.end(), is_ours)) {
          dl.push_back(slot_index(request.dl_tti.slot));
        }
      }
      for (const phy::UlTtiRequest& request : loop.recorded->ul) {
        for (const phy::PuschPdu& pdu : request.pusch) {
          if (is_ours(pdu)) {
            ul.push_back(slot_index(request.slot));
            EXPECT_EQ(pdu.uci.harq_bits, 0);
          }
        }
      }
      for (const auto* list : {&dl, &ul}) {
        const std::vector<int64_t>& slots = *list;
        ASSERT_GE(slots.size(), 400U / 20)
            << (&slots == &dl ? "DL" : "UL") << ", case " << static_cast<int>(why) << ", UE " << ue;
        for (size_t k = 1; k < slots.size(); ++k) {
          EXPECT_LE(slots[k] - slots[k - 1], 20);  // two TDD periods
        }
      }
      loop.recorded.reset();
      loop.drop_dcis(ue, 0.2);
      loop.run(8000);
      expect_clean(loop);
    }
  }
}

// One UL slot of the period and one DCI in the common search space of a DL slot must do for all UEs
// without DCI 0_1: what the last DL slot cannot grant is granted before.
TEST(Fallback, GrantsOfSeveralUesFitIntoAPeriod) {
  constexpr size_t kUes = 4;
  LoopSetup setup;
  setup.ues.assign(kUes, full_buffer(25));
  ClosedLoop loop(setup);
  for (size_t i = 0; i < kUes; ++i) {
    loop.set_traffic(i, Traffic::None, Traffic::None);
  }
  loop.run(400);
  for (size_t i = 0; i < kUes; ++i) {
    loop.set_fallback(i, true);
  }
  loop.restart_counters();
  for (int round = 0; round < 20; ++round) {
    for (size_t i = 0; i < kUes; ++i) {
      loop.add_ul_packet(i, 1, 60);
    }
    loop.run(63);
  }
  for (size_t i = 0; i < kUes; ++i) {
    const std::vector<double>& delays = loop.seen(i).ul.delay_ms.at(1);
    EXPECT_EQ(delays.size(), 20U);
    // Up to a period until the SR, then the PUSCH one or two periods later
    EXPECT_LE(percentile(delays, 0.9), 15.5);
  }
  expect_clean(loop);
}

// The common search space has room for one DCI in a slot, and the DL would take it every time.
TEST(Fallback, AssignmentsDoNotCrowdOutTheGrants) {
  LoopSetup setup;
  setup.ues = std::vector<UeSetup>{full_buffer(22)};
  ClosedLoop loop(setup);
  loop.set_fallback(0, true);
  loop.run(400);
  loop.restart_counters();
  loop.run(kSecond);
  EXPECT_GE(loop.seen(0).pusch, 198U);  // of the 200 UL slots that it can have
  EXPECT_GT(loop.dl_mbps(0), 10);
  expect_clean(loop);
}

// --- Timing advance ------------------------------------------------------------------------------

TEST(Timing, FollowsAMovingUe) {
  LoopSetup setup;
  setup.ues = std::vector<UeSetup>{full_buffer(22), full_buffer(22)};
  // 500 km/h towards the edge and back: 2 * 139 m/s / c = 926 ns/s
  setup.ues.at(0).drift_ns_per_s = 926;
  setup.ues.at(1).drift_ns_per_s = -926;
  ClosedLoop loop(setup);
  loop.run(20 * kSecond);
  for (size_t i = 0; i < 2; ++i) {
    std::printf("offset at most %.0f ns with %lu commands\n", loop.seen(i).worst_offset_ns,
                loop.seen(i).t_a_commands);
    // A step of 260 ns, what the filter lags behind, 93 ns, and the way of the command
    EXPECT_LT(loop.seen(i).worst_offset_ns, 450);
    EXPECT_GT(loop.seen(i).t_a_commands, 60U);
    EXPECT_FALSE(loop.scheduler().is_out_of_sync(UeIndex{static_cast<uint16_t>(i)}));
  }
}

TEST(Timing, CommandWithoutDataBeforeTheTimerEnds) {
  LoopSetup setup;
  UeSetup ue = full_buffer(22);
  ue.flows = std::vector<Flow>{signalling(1)};
  setup.ues = std::vector<UeSetup>{ue};
  ClosedLoop loop(setup);
  loop.run(12 * kSecond);  // timeAlignmentTimer: 10.24 s
  EXPECT_FALSE(loop.scheduler().is_out_of_sync(UeIndex{0}));
  EXPECT_EQ(loop.seen(0).t_a_commands, 2U);  // at half of the timer
  loop.drop_dcis(0, 1);
  loop.run(12 * kSecond);
  EXPECT_TRUE(loop.scheduler().is_out_of_sync(UeIndex{0}));
}

// 2.4.1 needs what all PRBs would give: the peaks of 2.4 and 2.13 without the SSB.
TEST(LinkRate, IsThatOfTheWholeCarrier) {
  LoopSetup setup;
  setup.ues = std::vector<UeSetup>{full_buffer(40)};
  ClosedLoop loop(setup);
  loop.run(kSecond);
  const Scheduler::Rate rate = loop.scheduler().link_rate(UeIndex{0});
  EXPECT_NEAR(rate.dl_kbps, 153'900, 100);
  // 2 slots of 83976 bits in 5 ms: 64QAM on 106 PRBs
  EXPECT_NEAR(rate.ul_kbps, 2 * 83.976 / 5 * 1000, 40);
}

}  // namespace
}  // namespace gstack::ran::test
