#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>

#include "tests/common/rt_guard/require.h"
#include "tests/common/tsan_scaled.h"
#include "tests/ran/grid/expect_clean.h"
#include "tests/ran/grid/random_mac.h"
#include "tests/ran/grid/test_cell.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::ran::test {
namespace {

LoadChoice one_ue() {
  LoadChoice choice;
  choice.cell = make_test_cell({});
  choice.n_ue = 1;
  choice.dl_load = choice.ul_load = 1;
  choice.event = choice.broadcast = choice.random_access = choice.fallback = 0;
  return choice;
}

// 2.3: with the UciEntry in tick u + 3 at most 12 DL processes are busy, whatever the results are.
TEST(OneUe, BusyDlProcesses) {
  for (const double decoded : {1.0, 0.7}) {
    LoadChoice choice = one_ue();
    choice.ul_load = 0;  // a grant would close the DL slots after it (2.2)
    choice.air.first_uci_tick = 3;
    choice.air.uci_late = 0;
    choice.air.pdsch_decoded = decoded;
    choice.lost_slot = choice.unreported_slot = choice.late_ul = 0;
    RandomMac mac(choice);
    mac.run(tsan_scaled(50'000));
    expect_clean(mac);
    EXPECT_EQ(mac.seen().max_dl_busy, 12U);
    // Every DL slot has a PDSCH; in slot 1 the DCI of SIB1 may be in the way.
    for (size_t place = 0; place < kGridSlots; ++place) {
      const uint32_t n = mac.seen().dl_by_place[place];
      EXPECT_EQ(n, place % 10 >= 8 ? 0U : place == 1 ? n : tsan_scaled(1250U)) << place;
    }
  }
}

// In a slot with CSI all DCIs have two resources to share, so the gNB must tell from the CSI
// whether the UE has missed some (2.13).
TEST(OneUe, MissedDciIsNeverAnAck) {
  for (const bool csi : {false, true}) {
    LoadChoice choice = one_ue();
    choice.csi = csi;
    choice.ul_load = 0.3;
    choice.air.dci_missed = 0.2;
    choice.air.positive_sr = 0.5;
    RandomMac mac(choice);
    mac.run(tsan_scaled(100'000));
    expect_clean(mac);  // a false ACK is a finding
    EXPECT_GT(mac.ue_seen().repetitions, tsan_scaled(10'000U));
    EXPECT_GT(mac.seen().dl_delivered, tsan_scaled(30'000U));
    EXPECT_EQ(mac.seen().doubted_acks != 0, csi);
    EXPECT_EQ(mac.seen().wrong_cqis != 0, csi);
  }
}

// With data in both directions all HARQ-ACKs go on PUSCHs, where a NACK never proves that the UE
// has the DCI (2.3). When the channel gets worse at once, the TBs must still leave the processes.
TEST(OneUe, BadChannelWithDataInBothDirections) {
  LoadChoice choice = one_ue();
  choice.air = {.dci_missed = 0,
                .pdsch_decoded = 0.1,
                .pusch_decoded = 0.9,
                .uci_missed = 0,
                .not_processed = 0,
                .uci_late = 0};
  choice.lost_slot = choice.unreported_slot = choice.late_ul = 0;
  RandomMac mac(choice);
  mac.run(tsan_scaled(100'000));
  expect_clean(mac);
  EXPECT_LE(mac.seen().max_dl_tx, 8U);
  EXPECT_GT(mac.seen().max_dl_tx, 4U);
  EXPECT_EQ(mac.seen().no_harq, 0U);
  EXPECT_GT(mac.seen().dl_given_up, tsan_scaled(1000U));
  EXPECT_GT(mac.seen().ul_delivered, tsan_scaled(10'000U));
}

// The UE misses DCIs and loses its timing again and again. No TB may come under the NDI of one that
// has never reached it: the UE would acknowledge it and drop it (TS 38.321 V17.15.0 5.3.2.2).
TEST(TimingLoss, NoTbIsLost) {
  uint64_t late_ul_tbs = 0;
  for (const size_t n_ue : {size_t{1}, size_t{6}}) {
    LoadChoice choice = one_ue();
    choice.n_ue = n_ue;
    choice.ul_load = 0.5;
    choice.csi = false;
    choice.events = {LoadChoice::Event::TimingLoss};
    choice.event = 0.01;
    choice.air.dci_missed = 0.2;
    choice.air.not_processed = 0.05;
    RandomMac mac(choice);
    mac.run(tsan_scaled(100'000));
    expect_clean(mac);
    EXPECT_GT(mac.seen().timing_losses, tsan_scaled(500U));
    EXPECT_GT(mac.seen().dl_delivered, tsan_scaled(10'000U));
    EXPECT_GT(mac.seen().dl_given_up, 0U);
    EXPECT_EQ(mac.seen().dl_dropped, 0U);
    late_ul_tbs += mac.seen().late_ul_tbs;
  }
#if !defined(__SANITIZE_THREAD__)  // five in all the slots, none in a fifth of them
  EXPECT_GT(late_ul_tbs, 0U);
#endif
}

// UEs lose SR and CSI and get them back (2.6), or get others (10.3), all the time. Every HARQ-ACK
// must be where its UE sends it, and no two UEs may meet, although the gNB does not know for a
// while which configuration they have.
TEST(Renewal, EveryAckIsFound) {
  LoadChoice choice;
  choice.cell = make_test_cell({});
  choice.n_ue = 16;
  choice.dl_load = 1;
  choice.ul_load = 0.3;
  choice.event = 0.2;
  choice.events = {LoadChoice::Event::ResourcesLost, LoadChoice::Event::Reconfigure};
  choice.random_access = choice.broadcast = 0;
  RandomMac mac(choice);
  mac.run(tsan_scaled(100'000));
  expect_clean(mac);
  EXPECT_GT(mac.seen().reconfigured, tsan_scaled(5'000U));
  EXPECT_GT(mac.seen().sent, tsan_scaled(100'000U));
}

// All UL slots with the whole carrier: grants in DL slots 3-6 and 7 (2.2, 2.13)
TEST(OneUe, PuschOnTheWholeCarrier) {
  RandomMac mac(one_ue());
  mac.run(tsan_scaled(20'000));
  expect_clean(mac);
  EXPECT_GT(mac.auditor.seen().pusch_whole_carrier, tsan_scaled(500U));
}

// Another TDD pattern: 2.5 ms, three DL slots, a special one with 10 DL symbols, one UL slot
TEST(OtherPattern, Dddsu) {
  LoadChoice choice;
  choice.cell = make_test_cell({});
  choice.cell.phy.tdd = {
      .period_slots = 5, .dl_slots = 3, .dl_symbols = 10, .ul_slots = 1, .ul_symbols = 2};
  RandomMac mac(choice);
  mac.run(tsan_scaled(50'000));
  expect_clean(mac);
  EXPECT_GT(mac.seen().dl_delivered, tsan_scaled(10'000U));
  EXPECT_GT(mac.seen().ul_delivered, tsan_scaled(1000U));
}

}  // namespace
}  // namespace gstack::ran::test
