// Seconds of a cell with many UEs: error rates, shares, delays and limits.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <numeric>
#include <random>
#include <string>
#include <vector>

#include "tests/common/rt_guard/require.h"
#include "tests/ran/sched/closed_loop.h"
#include "tests/ran/sched/scenarios.h"

namespace gstack::ran::test {
namespace {

GSTACK_REQUIRE_RT_GUARD();

struct Radio {
  const char* name;
  double dl_snr_db, cqi_bias_db, ul_open_db, ul_max_db, fading_db;
};
class OuterLoopInTheCell : public testing::TestWithParam<Radio> {};

// 2.9: at the balance of the outer loops one initial transmission in ten is lost, whatever the CQI,
// the SNR of the receiver and the curves of the codes are off by.
TEST_P(OuterLoopInTheCell, BalancesAtTenPercent) {
  const Radio& radio = GetParam();
  LoopSetup setup;
  setup.n_rb = 51;
  UeSetup ue = full_buffer(radio.dl_snr_db, radio.ul_open_db, radio.ul_max_db);
  ue.cqi_bias_db = radio.cqi_bias_db;
  ue.fading_db = radio.fading_db;
  setup.ues = std::vector<UeSetup>{ue, ue};
  ClosedLoop loop(setup);
  loop.run(2 * kSecond);
  loop.restart_counters();
  loop.run(15 * kSecond);
  for (size_t i = 0; i < 2; ++i) {
    std::printf("%s: BLER DL %.3f of %lu, UL %.3f of %lu\n", radio.name, loop.seen(i).dl.bler(),
                loop.seen(i).dl.first, loop.seen(i).ul.bler(), loop.seen(i).ul.first);
    EXPECT_NEAR(loop.seen(i).dl.bler(), 0.1, 0.02);
    EXPECT_NEAR(loop.seen(i).ul.bler(), 0.1, 0.02);
  }
  expect_clean(loop);
}
INSTANTIATE_TEST_SUITE_P(
    Radios, OuterLoopInTheCell,
    testing::Values(Radio{"middle", 14, 0, 10, 30, 0}, Radio{"cqi_too_high", 14, 4, 10, 30, 0},
                    Radio{"cqi_too_low", 14, -5, 10, 30, 0}, Radio{"weak", 3, 0, 4, 18, 0},
                    Radio{"fading", 14, 1, 10, 32, 2}),
    [](const testing::TestParamInfo<Radio>& radio) { return std::string(radio.param.name); });

// --- 32 UEs with full buffers --------------------------------------------------------------------

TEST(ManyUes, EqualUesGetEqualShares) {
  LoopSetup setup;
  setup.ues.assign(kMaxUe, full_buffer(20, 15.4, 45));
  ClosedLoop loop(setup);
  loop.run(kSecond);
  loop.restart_counters();
  loop.run(5 * kSecond);
  std::vector<double> dl;
  std::vector<double> ul;
  for (size_t i = 0; i < kMaxUe; ++i) {
    dl.push_back(loop.dl_mbps(i));
    ul.push_back(loop.ul_mbps(i));
  }
  std::printf("32 UEs: DL %.1f Mb/s, Jain %.4f; UL %.1f Mb/s, Jain %.4f\n",
              std::accumulate(dl.begin(), dl.end(), 0.0), fairness(dl),
              std::accumulate(ul.begin(), ul.end(), 0.0), fairness(ul));
  EXPECT_GT(fairness(dl), 0.99);
  EXPECT_GT(fairness(ul), 0.99);
  EXPECT_LE(loop.max_cb_in_slot(), 14U);
  expect_clean(loop);

  // The cell loses little by sharing: compare with one of them alone.
  LoopSetup alone;
  alone.ues = std::vector<UeSetup>{full_buffer(20, 15.4, 45)};
  ClosedLoop single(alone);
  single.run(kSecond);
  single.restart_counters();
  single.run(4 * kSecond);
  std::printf("one of them alone: DL %.1f, UL %.1f Mb/s\n", single.dl_mbps(0), single.ul_mbps(0));
  EXPECT_GT(std::accumulate(dl.begin(), dl.end(), 0.0), 0.9 * single.dl_mbps(0));
  EXPECT_GT(std::accumulate(ul.begin(), ul.end(), 0.0), 0.75 * single.ul_mbps(0));
}

// Proportional fair: UEs with a good and a bad channel get the same share of the RBs, and so rates
// in proportion to what their channels carry.
TEST(ManyUes, UnequalUesGetEqualRbs) {
  LoopSetup setup;
  for (size_t i = 0; i < kMaxUe; ++i) {
    setup.ues.push_back(i % 2 == 0 ? full_buffer(24) : full_buffer(5));
  }
  ClosedLoop loop(setup);
  loop.run(kSecond);
  loop.restart_counters();
  loop.run(5 * kSecond);
  std::array<double, 2> rbs{};
  std::array<double, 2> mbps{};
  for (size_t i = 0; i < kMaxUe; ++i) {
    rbs[i % 2] += static_cast<double>(loop.seen(i).rb_dl);
    mbps[i % 2] += loop.dl_mbps(i);
  }
  std::printf("24 dB: %.1f Mb/s, 5 dB: %.1f Mb/s, RBs %.2f : 1\n", mbps[0], mbps[1],
              rbs[0] / rbs[1]);
  EXPECT_NEAR(rbs[0] / rbs[1], 1.0, 0.15);
  EXPECT_GT(mbps[0], 3 * mbps[1]);
  expect_clean(loop);
}

// ΣC of a UL slot, counted from the requests; 8 is the limit for a slower decoder (orin-nx.md 6.2).
TEST(ManyUes, CodeBlockLimit) {
  for (const uint8_t max_cb : {uint8_t{14}, uint8_t{8}, uint8_t{3}}) {
    for (const size_t n_ue : {size_t{1}, size_t{8}}) {
      LoopSetup setup;
      setup.max_cb = max_cb;
      setup.pusch_at_deadline = false;
      UeSetup ue = full_buffer(25);
      ue.ul_qam256 = true;
      setup.ues.assign(n_ue, ue);
      ClosedLoop loop(setup);
      loop.run(4 * kSecond);
      std::printf("limit %u, %zu UEs: %u code blocks, UL %.1f Mb/s each\n", unsigned{max_cb}, n_ue,
                  loop.max_cb_in_slot(), loop.ul_mbps(0));
      EXPECT_LE(loop.max_cb_in_slot(), max_cb);
      EXPECT_GE(loop.max_cb_in_slot(), max_cb - 1U);
      expect_clean(loop);
    }
  }
}

// With 13 data symbols even MCS 0 has 2 code blocks on 106 PRBs, so the RBs have to give way, too:
// 13 * 12 * 0.2344 bits in a PRB are 3824 bits on 104.6 PRBs.
TEST(ManyUes, OneCodeBlock) {
  LoopSetup setup;
  setup.max_cb = 1;
  UeSetup ue = full_buffer(25);
  ue.ul_one_dmrs = true;
  setup.ues = std::vector<UeSetup>{ue};
  ClosedLoop loop(setup);
  loop.run(kSecond);
  loop.recorded.emplace();
  loop.run(kSecond);
  uint32_t largest = 0;
  for (const phy::UlTtiRequest& request : loop.recorded->ul) {
    for (const phy::PuschPdu& pdu : request.pusch) {
      largest = std::max<uint32_t>(largest, pdu.freq.n_vrb);
    }
  }
  EXPECT_EQ(loop.max_cb_in_slot(), 1U);
  EXPECT_GE(largest, 100U);
  EXPECT_LT(largest, 106U);
  expect_clean(loop);
}

// --- The edge of the cell ------------------------------------------------------------------------

TEST(CellEdge, WeakUeStaysConnectedAndGetsData) {
  LoopSetup setup;
  // DL just enough for QPSK at rate 0.12, UL power for half a PRB at P0
  setup.ues = std::vector<UeSetup>{full_buffer(-4.5, 2, 12), full_buffer(24)};
  ClosedLoop loop(setup);
  loop.run(2 * kSecond);
  loop.restart_counters();
  loop.run(10 * kSecond);
  const UeSeen& weak = loop.seen(0);
  std::printf(
      "edge: DL %.2f Mb/s BLER %.3f, UL %.3f Mb/s BLER %.3f, %lu DCIs missed of %lu, "
      "AL8 %lu\n",
      loop.dl_mbps(0), weak.dl.bler(), loop.ul_mbps(0), weak.ul.bler(), weak.missed_dcis,
      std::accumulate(weak.levels.begin(), weak.levels.end(), uint64_t{0}), weak.levels[3]);
  EXPECT_GT(loop.dl_mbps(0), 1.0);
  EXPECT_GT(loop.ul_mbps(0), 0.1);
  EXPECT_GT(weak.levels[3], 10 * (weak.levels[1] + weak.levels[2]));
  // The other one keeps its half of the RBs at the least.
  EXPECT_GT(loop.dl_mbps(1), 40);
  expect_clean(loop);
}

// A UE alone at the edge of a 20 MHz cell: one DCI with 8 CCEs fills the CORESET, so DL and UL have
// to take turns in the slots that both want.
TEST(CellEdge, BothDirectionsShareASmallCoreset) {
  LoopSetup setup;
  setup.n_rb = 51;
  setup.ues = std::vector<UeSetup>{full_buffer(-3.5, 6, 12)};
  ClosedLoop loop(setup);
  loop.run(2 * kSecond);
  loop.restart_counters();
  loop.run(10 * kSecond);
  std::printf("20 MHz edge: DL %.2f Mb/s, UL %.3f Mb/s\n", loop.dl_mbps(0), loop.ul_mbps(0));
  // MCS 0 on 51 PRBs: 51 * 132 * 0.234 bits in a slot, 5 of 8 slots in 5 ms: 1.6 Mb/s
  EXPECT_GT(loop.dl_mbps(0), 1.2);
  // Alone it may raise its DCIs to 8 CCEs. With 4 at the most it was 1.87 Mb/s.
  EXPECT_GE(loop.dl_mbps(0), 2.45);
  // One PUSCH in every UL slot, 400 a second, of at least 24 bytes
  EXPECT_GT(loop.ul_mbps(0), 0.05);
  expect_clean(loop);
}

// 2.9: a UE that cannot fill the carrier with the SINR of P0 carries more bits with a lower one on
// more PRBs. Path loss L: 23 dBm - L over the noise of a PRB, -108.4 dBm, for all power in one.
struct WeakUplink {
  uint16_t n_rb;
  double path_loss_db;
  double least_mbps;
};
class PowerLimitedUplink : public testing::TestWithParam<WeakUplink> {};

TEST_P(PowerLimitedUplink, PutsItsPowerIntoPrbs) {
  const WeakUplink& weak = GetParam();
  LoopSetup setup;
  setup.n_rb = weak.n_rb;
  setup.ues = std::vector<UeSetup>{full_buffer(20, 15.4, 23 + 108.4 - weak.path_loss_db)};
  ClosedLoop loop(setup);
  loop.set_traffic(0, Traffic::None, Traffic::Full);
  loop.run(2 * kSecond);
  loop.restart_counters();
  loop.run(5 * kSecond);
  std::printf("%u RBs, path loss %.0f dB: UL %.2f Mb/s, BLER %.3f\n", unsigned{weak.n_rb},
              weak.path_loss_db, loop.ul_mbps(0), loop.seen(0).ul.bler());
  EXPECT_GE(loop.ul_mbps(0), weak.least_mbps);
  EXPECT_NEAR(loop.seen(0).ul.bler(), 0.1, 0.03);
  expect_clean(loop);
}
INSTANTIATE_TEST_SUITE_P(PathLoss, PowerLimitedUplink,
                         testing::Values(WeakUplink{106, 100, 11}, WeakUplink{106, 105, 6},
                                         WeakUplink{51, 110, 2.4}, WeakUplink{51, 115, 1}));

// 2.9: UEs with the power for 18 PRBs at P0. One alone gets twice as much out of all PRBs with a
// lower SINR (6.31 instead of 3.04 Mb/s). Several fill a slot together, so for them it would be a
// loss: they must keep what they had with P0, 6.10 to 8.22 Mb/s in all.
TEST(CellEdge, MiddleUplinksShareTheSlots) {
  struct Case {
    size_t n_ues;
    double least_mbps;
  };
  for (const Case& c : {Case{1, 0.9 * 6.31}, Case{2, 0.97 * 6.10}, Case{4, 0.97 * 8.22},
                        Case{8, 0.97 * 8.02}, Case{16, 0.97 * 8.03}}) {
    LoopSetup setup;
    setup.n_rb = 51;
    setup.ues.assign(c.n_ues, full_buffer(20, 15.4, 28));
    ClosedLoop loop(setup);
    double total = 0;
    for (size_t i = 0; i < c.n_ues; ++i) {
      loop.set_traffic(i, Traffic::None, Traffic::Full);
    }
    loop.run(2 * kSecond);
    loop.restart_counters();
    loop.run(5 * kSecond);
    for (size_t i = 0; i < c.n_ues; ++i) {
      total += loop.ul_mbps(i);
    }
    std::printf("%zu UEs with 28 dB for a PRB: UL %.2f Mb/s in all\n", c.n_ues, total);
    EXPECT_GE(total, c.least_mbps) << c.n_ues;
    expect_clean(loop);
  }
}

// 2.9: with 5 % of the DCIs lost, whatever their level, raised levels must not eat the CORESET.
TEST(CellEdge, LostDcisDoNotFillTheCoreset) {
  std::array<double, 2> total{};
  for (const bool lossy : {false, true}) {
    LoopSetup setup;
    setup.n_rb = 51;
    setup.ues.assign(8, full_buffer(24, 15.4, 45));
    ClosedLoop loop(setup);
    for (size_t i = 0; i < 8; ++i) {
      loop.drop_dcis(i, lossy ? 0.05 : 0);
    }
    loop.run(2 * kSecond);
    loop.restart_counters();
    loop.run(5 * kSecond);
    for (size_t i = 0; i < 8; ++i) {
      total.at(lossy ? 1U : 0U) += loop.dl_mbps(i);
    }
    expect_clean(loop);
  }
  std::printf("8 UEs: DL %.1f Mb/s, with 5 %% of the DCIs lost %.1f\n", total[0], total[1]);
  EXPECT_GE(total[1], 0.9 * total[0]);
}

// 2.4: UEs with the power for a PRB or two at P0 must not take all 8 places of a UL slot. But a few
// of them must not starve beside the others either.
struct WeakUplinks {
  size_t n_weak;           // of 32
  double least_weak_mbps;  // all of them together
  double least_mbps;       // all UEs
  double least_used;       // share of the PRBs
};
class WeakUplinksInACell : public testing::TestWithParam<WeakUplinks> {};

TEST_P(WeakUplinksInACell, ShareThePrbsWithTheOthers) {
  const WeakUplinks& c = GetParam();
  LoopSetup setup;
  setup.n_rb = 51;
  for (size_t i = 0; i < kMaxUe; ++i) {
    setup.ues.push_back(full_buffer(20, 15.4, i < c.n_weak ? 23 + 108.4 - 118 : 45));
  }
  ClosedLoop loop(setup);
  for (size_t i = 0; i < kMaxUe; ++i) {
    loop.set_traffic(i, Traffic::None, Traffic::Full);
  }
  loop.run(2 * kSecond);
  loop.restart_counters();
  loop.run(10 * kSecond);
  double weak = 0;
  double total = 0;
  double least = 1e9;
  uint64_t n_rb = 0;
  for (size_t i = 0; i < kMaxUe; ++i) {
    weak += i < c.n_weak ? loop.ul_mbps(i) : 0;
    total += loop.ul_mbps(i);
    least = std::min(least, loop.ul_mbps(i));
    n_rb += loop.seen(i).rb_ul;
  }
  // PUSCH has 43 PRBs in three UL slots of a frame and 31 in the fourth (2.13).
  const double used = static_cast<double>(n_rb) / (loop.seconds() * 100 * (3 * 43 + 31));
  std::printf("%zu weak UEs of 32: UL %.2f of %.2f Mb/s, the least %.3f, %.2f of the PRBs\n",
              c.n_weak, weak, total, least, used);
  EXPECT_GE(weak, c.least_weak_mbps);
  EXPECT_GE(total, c.least_mbps);
  EXPECT_GE(used, c.least_used);
  EXPECT_GT(least, 0.01);
  expect_clean(loop);
}
// By the MCS alone the 24 left three quarters of the PRBs empty, with 2.2 Mb/s in all; now it is
// one quarter, with 4.4. By all PRBs of their power it would be 8.4, but then the 4 would starve.
INSTANTIATE_TEST_SUITE_P(Cell, WeakUplinksInACell,
                         testing::Values(WeakUplinks{4, 0.25, 7.8, 0.85},
                                         WeakUplinks{24, 1.5, 4.0, 0.7}));

// --- Voice ---------------------------------------------------------------------------------------

// GoogleTest's macro has a parameter `info` of its own around a lambda, so the names are functions.
std::string rb_name(const testing::TestParamInfo<uint16_t>& param) {
  return std::to_string(param.param) + "Rbs";
}

class VoiceUnderLoad : public testing::TestWithParam<uint16_t> {};

// 2 calls and 30 UEs with full buffers. The limits come from ran-protocols.md 2.4.1:
//   all packets within the AN PDB of 5QI 1, 80 ms (TS 23.501 5.7.3.4 asks for 98 % of them)
//   98 % in DL within the three repetitions that HARQ has, 3 * 7 ms
//   98 % in UL within the way from the request to the PUSCH, 5 + 5 ms, and three repetitions of
//   5 ms each
// The second caller is so far away that its DCIs need 4 CCEs, and 8 after one that it has missed:
// all of the CORESET of 20 MHz. The data of the others must not take them before its grants.
TEST_P(VoiceUnderLoad, PacketsKeepTheirDelayBudget) {
  constexpr double kAnPdbMs = 80;
  constexpr double kDlMs = 3 * 7;
  constexpr double kUlMs = 5 + 5 + 3 * 5;
  LoopSetup setup;
  setup.n_rb = GetParam();
  for (size_t i = 0; i < kMaxUe; ++i) {
    UeSetup ue = full_buffer(18, 15.4, 45);
    if (i < 2) {
      ue.flows = std::vector<Flow>{signalling(1), voice(1, 80, true, true)};
      ue.dl_snr_db = i == 0 ? 18 : 0;
      ue.ul_max_db = i == 0 ? 45 : 22;
    }
    setup.ues.push_back(ue);
  }
  ClosedLoop loop(setup);
  loop.drop_dcis(1, 0.01);
  loop.run(kSecond);
  loop.restart_counters();
  loop.run(20 * kSecond);
  for (size_t i = 0; i < 2; ++i) {
    for (const bool is_dl : {true, false}) {
      const LinkSeen& link = is_dl ? loop.seen(i).dl : loop.seen(i).ul;
      const std::vector<double>& delays = link.delay_ms.at(drb_lcid(1));
      const double most = percentile(delays, 0.98);
      const double worst = percentile(delays, 1);
      std::printf("%u RBs, call %zu %s: %zu packets, median %.1f, 98 %% %.1f, worst %.1f ms\n",
                  unsigned{setup.n_rb}, i, is_dl ? "DL" : "UL", delays.size(),
                  percentile(delays, 0.5), most, worst);
      EXPECT_GE(delays.size(), 990U);
      EXPECT_LE(most, is_dl ? kDlMs : kUlMs);
      EXPECT_LE(worst, kAnPdbMs);
    }
  }
  const auto& levels = loop.seen(1).levels;
  EXPECT_GT(levels[2] + levels[3], 50 * levels[1]) << "the second caller is not far enough away";
  // The load gets the rest of the cell.
  double load = 0;
  for (size_t i = 2; i < kMaxUe; ++i) {
    load += loop.dl_mbps(i);
  }
  std::printf("%u RBs: 30 UEs share %.1f Mb/s\n", unsigned{setup.n_rb}, load);
  EXPECT_GT(load, setup.n_rb == 106 ? 60 : 28);
  expect_clean(loop);
}
INSTANTIATE_TEST_SUITE_P(Bandwidths, VoiceUnderLoad, testing::Values(51, 106), rb_name);

// 2.4.1, 2.8: a UE with full buffers in both directions has a call and signalling besides. It has
// reported its data, so only its request tells of the packet that is in a hurry.
TEST(Priorities, CallAndSignallingOfABusyUe) {
  LoopSetup setup;
  setup.n_rb = 51;
  setup.ues.assign(kMaxUe, full_buffer(18, 15.4, 45));
  setup.ues.at(0).flows.push_back(voice(2, 80, true, true));
  ClosedLoop loop(setup);
  loop.run(kSecond);
  loop.restart_counters();
  std::mt19937_64 engine(3);
  for (int i = 0; i < 300; ++i) {
    loop.add_ul_packet(0, 1, 100);
    loop.run(std::uniform_int_distribution<int64_t>(100, 200)(engine));
  }
  struct Expected {
    const char* name;
    const std::vector<double>& delays;
    double most_ms, worst_ms;
  };
  const UeSeen& seen = loop.seen(0);
  // From the request to the PUSCH 5 + 5 ms, and three repetitions of 5 ms (UL) or 7 ms (DL)
  for (const Expected& e :
       {Expected{"SRB1 UL", seen.ul.delay_ms.at(1), 5 + 5 + 3 * 5, 40},
        Expected{"voice UL", seen.ul.delay_ms.at(drb_lcid(2)), 5 + 5 + 3 * 5, 80},
        Expected{"voice DL", seen.dl.delay_ms.at(drb_lcid(2)), 3 * 7, 80}}) {
    std::printf("%s: %zu packets, median %.1f, 98 %% %.1f, worst %.1f ms\n", e.name,
                e.delays.size(), percentile(e.delays, 0.5), percentile(e.delays, 0.98),
                percentile(e.delays, 1));
    EXPECT_GE(e.delays.size(), 298U);
    EXPECT_LE(percentile(e.delays, 0.98), e.most_ms);
    EXPECT_LE(percentile(e.delays, 1), e.worst_ms);
  }
  EXPECT_GT(loop.dl_mbps(0), 0.7);  // and its data goes on: 1/32 of 45 Mb/s are 1.4
  expect_clean(loop);
}

// --- Random access ------------------------------------------------------------------------------

struct Flood {
  const char* name;
  uint16_t phys_cell_id;
  uint32_t ghost_preambles;
  bool collide;
};
class UnderAFlood : public testing::TestWithParam<Flood> {};

// Preambles that nobody has sent give an RAR each; those that several UEs have sent, three more
// grants for Msg3 as well, most of them due in the last DL slots that can grant a UL slot. In 20
// MHz one DCI in the common search space takes the CCEs of all others, with an odd PCI even one of
// 4 CCEs. It must not cost the UEs their UL slots.
TEST_P(UnderAFlood, UplinkGrantsGoOn) {
  LoopSetup setup;
  setup.n_rb = 51;
  setup.phys_cell_id = GetParam().phys_cell_id;
  setup.ghost_preambles = GetParam().ghost_preambles;
  setup.ghosts_collide = GetParam().collide;
  setup.ues.assign(4, full_buffer(20));
  ClosedLoop loop(setup);
  // Without DL data nothing else keeps the CCEs from the repetitions of Msg3.
  for (size_t i = 0; i < 4; ++i) {
    loop.set_traffic(i, Traffic::None, Traffic::Full);
  }
  loop.run(kSecond);
  loop.restart_counters();
  const RandomAccessCounters before = *loop.random_access();
  loop.run(5 * kSecond);
  uint64_t n_pusch = 0;
  double ul = 0;
  for (size_t i = 0; i < 4; ++i) {
    n_pusch += loop.seen(i).pusch;
    ul += loop.ul_mbps(i);
  }
  const RandomAccessCounters& after = *loop.random_access();
  const auto answered = static_cast<double>(after.rars - before.rars) /
                        static_cast<double>(after.preambles - before.preambles);
  std::printf("%s: %.3f PUSCHs in a UL slot, UL %.1f Mb/s, %.3f of the preambles answered\n",
              GetParam().name, static_cast<double>(n_pusch) / 2000, ul, answered);
  EXPECT_GE(n_pusch, 1960U);  // of 2 UL slots in 5 ms
  EXPECT_GT(ul, 9);
  EXPECT_GT(answered, 0.95);  // and random access is not shut out
  expect_clean(loop);
}
INSTANTIATE_TEST_SUITE_P(Floods, UnderAFlood,
                         testing::Values(Flood{"nobody", 1, 4, false},
                                         Flood{"collisions_odd_pci", 1, 2, true},
                                         Flood{"collisions_even_pci", 2, 2, true}),
                         [](const testing::TestParamInfo<Flood>& flood) {
                           return std::string(flood.param.name);
                         });

// --- Rates (2.4.1) -------------------------------------------------------------------------------

// A GBR flow that always has data gets its GFBR out of a full cell and never more than its MFBR.
TEST(Rates, GuaranteedAndHighestBitRate) {
  LoopSetup setup;
  setup.n_rb = 51;
  setup.ues.assign(12, full_buffer(12, 12, 45));
  Flow video = voice(1, 0, false, false);
  video.dl = video.ul = Traffic::Full;
  video.channel.qos.five_qi = 2;
  video.channel.qos.priority_level = 40;
  video.channel.qos.gfbr_dl = 6'000'000;
  video.channel.qos.mfbr_dl = 8'000'000;
  video.channel.qos.gfbr_ul = 1'000'000;
  video.channel.qos.mfbr_ul = 1'500'000;
  setup.ues.at(3).flows = std::vector<Flow>{signalling(1), video};
  ClosedLoop loop(setup);
  loop.run(10 * kSecond);  // the buckets start full
  loop.restart_counters();
  loop.run(10 * kSecond);
  std::printf("GBR 6-8 / 1-1.5 Mb/s: DL %.2f, UL %.2f; another UE %.2f, %.2f\n", loop.dl_mbps(3),
              loop.ul_mbps(3), loop.dl_mbps(4), loop.ul_mbps(4));
  EXPECT_GT(loop.dl_mbps(3), 5.9);
  EXPECT_LT(loop.dl_mbps(3), 8.1);
  EXPECT_GT(loop.ul_mbps(3), 0.98);
  EXPECT_LT(loop.ul_mbps(3), 1.55);
  EXPECT_GT(loop.dl_mbps(4), 1);
  expect_clean(loop);
}

struct Limit {
  const char* name;
  uint64_t ambr_dl, ambr_ul;  // bit/s
  uint64_t mfbr_dl, mfbr_ul;  // 0: the bearer has no guaranteed rate
  uint32_t integrity_kbps;    // 0: none
  double dl_mbps, ul_mbps;    // that should come out; 0: whatever the cell has
};
class RateLimit : public testing::TestWithParam<Limit> {};

// A UE with full buffers has the cell for itself, so nothing but the limit stands in its way: no
// grant that it has not asked for may lead around it. And it does not run up debts that it would
// have to pay when another UE comes.
TEST_P(RateLimit, HoldsForAUeAlone) {
  const Limit& limit = GetParam();
  LoopSetup setup;
  setup.n_rb = 51;
  UeSetup ue = full_buffer(25);
  ue.ambr_dl = limit.ambr_dl;
  ue.ambr_ul = limit.ambr_ul;
  Flow& flow = ue.flows.at(1);
  if (limit.mfbr_dl != 0) {
    flow = voice(1, 0, false, false);
    flow.dl = flow.ul = Traffic::Full;
    FlowQos& qos = flow.channel.qos;
    qos.five_qi = 2;
    qos.mfbr_dl = limit.mfbr_dl;
    qos.mfbr_ul = limit.mfbr_ul;
    qos.gfbr_dl = limit.mfbr_dl / 2;
    qos.gfbr_ul = limit.mfbr_ul / 2;
  }
  flow.channel.integrity = limit.integrity_kbps != 0;
  setup.ues = std::vector<UeSetup>{ue, full_buffer(25)};
  ClosedLoop loop(setup);
  loop.config(0).sched.integrity_max_kbps_ul = limit.integrity_kbps;
  loop.set_fallback(0, false);  // applies it
  loop.set_traffic(1, Traffic::None, Traffic::None);
  loop.run(20 * kSecond);  // the buckets start full
  loop.restart_counters();
  loop.run(20 * kSecond);
  const auto expect_limits = [&](const char* when) {
    std::printf("%s, %s: DL %.3f, UL %.3f Mb/s\n", limit.name, when, loop.dl_mbps(0),
                loop.ul_mbps(0));
    if (limit.dl_mbps != 0) {
      EXPECT_NEAR(loop.dl_mbps(0), limit.dl_mbps, 0.02 * limit.dl_mbps);
    }
    EXPECT_NEAR(loop.ul_mbps(0), limit.ul_mbps, 0.02 * limit.ul_mbps);
  };
  expect_limits("alone");
  loop.set_traffic(1, Traffic::Full, Traffic::Full);
  loop.run(kSecond);
  loop.restart_counters();
  loop.run(20 * kSecond);
  expect_limits("with another UE");
  EXPECT_GT(loop.dl_mbps(1), 20);
  EXPECT_GT(loop.ul_mbps(1), 5);
  expect_clean(loop);
}
INSTANTIATE_TEST_SUITE_P(
    Limits, RateLimit,
    testing::Values(Limit{"ambr", 5'000'000, 1'000'000, 0, 0, 0, 5, 1},
                    Limit{"mfbr", 10'000'000'000, 10'000'000'000, 8'000'000, 1'500'000, 0, 8, 1.5},
                    Limit{"integrity", 10'000'000'000, 10'000'000'000, 0, 0, 64, 0, 0.064}),
    [](const testing::TestParamInfo<Limit>& each) { return std::string(each.param.name); });

// A UE without known data gets grants that it has not asked for. If its packets always come just
// before such a grant, nothing is left to report, and only the tokens can end that: 1 Mb/s comes
// in, with an integrity limit of 0.512. What counts are the first 200 ms after the tokens have
// gone.
TEST(Rates, UnaskedGrantsKeepTheLimit) {
  double most = 0;
  for (int phase = 0; phase < 10; ++phase) {  // of the packets in the TDD pattern
    LoopSetup setup;
    setup.n_rb = 51;
    UeSetup ue = full_buffer(25);
    ue.flows = std::vector<Flow>{signalling(1), best_effort(1, Traffic::None, Traffic::None)};
    ue.flows.at(1).channel.integrity = true;
    setup.ues = std::vector<UeSetup>{ue};
    ClosedLoop loop(setup);
    loop.config(0).sched.integrity_max_kbps_ul = 512;
    loop.set_fallback(0, false);  // applies it
    loop.run(phase);
    // The first packet needs a request, and from then on the UE is one packet behind and reports
    // it. A break lets it catch up.
    const auto send = [&loop](int i) {
      if (i % 10 != 9) loop.add_ul_packet(0, drb_lcid(1), 700);
      loop.run(10);
    };
    int n = 0;
    for (; n < 4000 && loop.scheduler().state(UeIndex{0}).integrity_ul_tokens > 700; ++n) {
      send(n);
    }
    ASSERT_LT(n, 4000);
    loop.restart_counters();
    for (n = 0; n < 40; ++n) {
      send(n);
    }
    most = std::max(most, loop.ul_mbps(0));
    expect_clean(loop);
  }
  std::printf("integrity limit 0.512: at most %.3f of 1.0 Mb/s\n", most);
  EXPECT_LE(most, 0.512 + 2 * 700 * 8e-6 / 0.2);  // two packets may have been on their way
}

// An averaging window shorter than a portion of 10 ms: the bucket never has that much, but the flow
// must go on.
TEST(Rates, ShortAveragingWindow) {
  LoopSetup setup;
  setup.n_rb = 51;
  UeSetup ue = full_buffer(25);
  Flow flow = voice(1, 0, false, false);
  flow.dl = flow.ul = Traffic::Full;
  flow.channel.qos.five_qi = 2;
  flow.channel.qos.averaging_ms = 5;
  flow.channel.qos.gfbr_dl = flow.channel.qos.gfbr_ul = 750'000;
  flow.channel.qos.mfbr_dl = flow.channel.qos.mfbr_ul = 1'500'000;
  ue.flows = std::vector<Flow>{signalling(1), flow};
  setup.ues = std::vector<UeSetup>{ue};
  ClosedLoop loop(setup);
  loop.run(kSecond);
  loop.restart_counters();
  loop.run(5 * kSecond);
  std::printf("window of 5 ms, MFBR 1.5 Mb/s: DL %.3f, UL %.3f\n", loop.dl_mbps(0),
              loop.ul_mbps(0));
  EXPECT_GE(loop.dl_mbps(0), 0.98 * 1.5);
  EXPECT_LE(loop.dl_mbps(0), 1.02 * 1.5);
  // UL tokens go when the data arrive, two TDD periods after the grant, and the bucket holds one.
  EXPECT_GE(loop.ul_mbps(0), 0.75);
  EXPECT_LE(loop.ul_mbps(0), 1.02 * 1.5);
  expect_clean(loop);
}

// 2.4.1: UEs at their AMBR come first, because they get so little. They must not take a DCI in
// every slot for a few bytes, or nobody is left to fill the PRBs.
struct Limited {
  uint16_t n_rb;
  double least_dl_mbps, least_ul_mbps;  // of the 4 UEs without a limit
};
class LimitedUes : public testing::TestWithParam<Limited> {};

TEST_P(LimitedUes, LeaveTheCoresetToTheOthers) {
  LoopSetup setup;
  setup.n_rb = GetParam().n_rb;
  setup.ues.assign(12, full_buffer(22, 15.4, 45));
  for (size_t i = 4; i < 12; ++i) {
    setup.ues.at(i).ambr_dl = setup.ues.at(i).ambr_ul = 1'000'000;
  }
  ClosedLoop loop(setup);
  loop.run(20 * kSecond);  // the buckets start full
  loop.restart_counters();
  loop.run(5 * kSecond);
  double free_dl = 0;
  double free_ul = 0;
  for (size_t i = 0; i < 12; ++i) {
    free_dl += i < 4 ? loop.dl_mbps(i) : 0;
    free_ul += i < 4 ? loop.ul_mbps(i) : 0;
    if (i >= 4) {
      EXPECT_NEAR(loop.dl_mbps(i), 1, 0.02) << i;
      // Not the limit but the cell keeps them below it in UL, so their buckets of 2 s may be full.
      EXPECT_LE(loop.ul_mbps(i), 1.0 * (5 + 2) / 5) << i;
    }
  }
  std::printf("%u RBs, 4 UEs beside 8 with 1 Mb/s: DL %.1f, UL %.1f Mb/s\n",
              unsigned{GetParam().n_rb}, free_dl, free_ul);
  EXPECT_GE(free_dl, GetParam().least_dl_mbps);
  EXPECT_GE(free_ul, GetParam().least_ul_mbps);
  expect_clean(loop);
}
// 20 MHz: 11 Mb/s in UL are not even 1 Mb/s for each. 40 MHz: 31 less 8 for the others, and what
// more DCIs cost
INSTANTIATE_TEST_SUITE_P(Bandwidths, LimitedUes,
                         testing::Values(Limited{51, 40, 3.5}, Limited{106, 90, 18}));

// 2.4.1: the queues of flows at their MFBR are always older than half of the delay budget. That
// must not keep a call from its CCEs, of which it needs 4 of 8 here.
TEST(Priorities, CallBesideVideoAtItsHighestRate) {
  LoopSetup setup;
  setup.n_rb = 51;
  UeSetup call = full_buffer(-2, 15.4, 45);
  call.flows = std::vector<Flow>{signalling(1), voice(1, 80, true, true)};
  UeSetup video = full_buffer(22, 15.4, 45);
  Flow flow = voice(1, 0, false, false);
  flow.dl = flow.ul = Traffic::Full;
  flow.channel.qos.five_qi = 2;
  flow.channel.qos.priority_level = 40;
  flow.channel.qos.an_pdb_ms = 130;
  flow.channel.qos.gfbr_dl = flow.channel.qos.gfbr_ul = 500'000;
  flow.channel.qos.mfbr_dl = flow.channel.qos.mfbr_ul = 1'500'000;
  video.flows = std::vector<Flow>{signalling(1), flow};
  setup.ues.assign(7, video);
  setup.ues.at(0) = call;
  ClosedLoop loop(setup);
  loop.run(20 * kSecond);  // the buckets start full
  loop.restart_counters();
  loop.run(10 * kSecond);
  const auto& dl = loop.seen(0).dl.delay_ms.at(drb_lcid(1));
  const auto& ul = loop.seen(0).ul.delay_ms.at(drb_lcid(1));
  std::printf(
      "a call beside 6 videos: DL median %.1f, 98 %% %.1f, worst %.1f ms; UL %.1f, %.1f, %.1f\n",
      percentile(dl, 0.5), percentile(dl, 0.98), percentile(dl, 1), percentile(ul, 0.5),
      percentile(ul, 0.98), percentile(ul, 1));
  EXPECT_GE(dl.size(), 498U);
  EXPECT_GE(ul.size(), 498U);
  EXPECT_LE(percentile(dl, 0.98), 21);
  EXPECT_LE(percentile(ul, 0.98), 25);
  EXPECT_LE(percentile(dl, 1), 80);
  EXPECT_LE(percentile(ul, 1), 80);
  for (size_t i = 1; i < 7; ++i) {
    EXPECT_NEAR(loop.dl_mbps(i), 1.5, 0.03) << i;
  }
  expect_clean(loop);
}

// 2.9: a raised level has at most half of the CORESET while others wait. A UE that needs 4 of the 8
// CCEs by its SINR would take all of them after a lost DCI.
TEST(CellEdge, RaisedLevelsLeaveRoomForOthers) {
  LoopSetup setup;
  setup.n_rb = 51;
  setup.ues.assign(8, full_buffer(24, 15.4, 45));
  for (size_t i = 0; i < 4; ++i) {
    setup.ues.at(i) = full_buffer(0, 15.4, 45);
  }
  ClosedLoop loop(setup);
  for (size_t i = 0; i < 4; ++i) {
    loop.drop_dcis(i, 0.05);
  }
  loop.run(2 * kSecond);
  loop.restart_counters();
  loop.run(5 * kSecond);
  for (size_t i = 0; i < 4; ++i) {
    const auto& levels = loop.seen(i).levels;
    EXPECT_GT(levels[2], 100U) << i;
    EXPECT_LE(levels[3], levels[2] / 50) << i;  // only in slots where nobody else waits
  }
  expect_clean(loop);
}

// --- Disturbances --------------------------------------------------------------------------------

TEST(Disturbances, LostSlotsAndMissedDcis) {
  LoopSetup setup;
  setup.n_rb = 51;
  setup.lost_dl_slots = 0.01;
  setup.not_processed = 0.01;
  setup.pusch_at_deadline = false;
  for (size_t i = 0; i < 16; ++i) {
    UeSetup ue = full_buffer(3.0 + static_cast<double>(i), 8, 25.0 + static_cast<double>(i));
    ue.fading_db = 2;
    ue.flows.push_back(voice(2, 60, true, true));
    setup.ues.push_back(ue);
  }
  ClosedLoop loop(setup);
  for (size_t i = 0; i < 16; ++i) {
    loop.drop_dcis(i, 0.01);
  }
  loop.run(10 * kSecond);
  double dl = 0;
  double ul = 0;
  for (size_t i = 0; i < 16; ++i) {
    dl += loop.dl_mbps(i);
    ul += loop.ul_mbps(i);
    EXPECT_NEAR(loop.seen(i).dl.bler(), 0.1, 0.04) << i;
    EXPECT_GT(loop.dl_mbps(i), 0.2) << i;
  }
  std::printf("16 UEs with losses: DL %.1f, UL %.1f Mb/s\n", dl, ul);
  EXPECT_GT(dl, 15);
  EXPECT_GE(ul, 0.9 * 7.1);  // of what it was before requests came first
  expect_clean(loop);
}

}  // namespace
}  // namespace gstack::ran::test
