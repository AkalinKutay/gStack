#include "ran/mac/ra/random_access.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "tests/common/rt_guard/require.h"
#include "tests/ran/grid/test_cell.h"
#include "tests/ran/ra/air.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::ran {
namespace {

using test::Bytes;
using test::Cell;
using test::RaUe;
using Cause = L2Event::RlfCause;
using Slots = std::vector<int64_t>;

constexpr std::array<uint8_t, 6> ccch(uint8_t n) { return {0x1C, 0x55, n, 0x40, 0x99, 0x06}; }

class RandomAccessTest : public testing::TestWithParam<int> {
 protected:
  RandomAccessTest() { cell.open(); }

  // The PRACH slot of the first attempt when random access starts now
  int64_t next_prach() const { return cell.now / 20 * 20 + 19; }

  // PUSCH transmissions for an RNTI
  std::vector<std::pair<int64_t, phy::PuschPdu>> puschs(Rnti rnti) const {
    std::vector<std::pair<int64_t, phy::PuschPdu>> found;
    std::copy_if(cell.puschs.begin(), cell.puschs.end(), std::back_inserter(found),
                 [&](const auto& pusch) { return pusch.second.rnti == rnti; });
    return found;
  }
  // PDCCHs for an RNTI on the air in [from, to)
  size_t n_pdcchs(Rnti rnti, int64_t from, int64_t to) const {
    return static_cast<size_t>(
        std::count_if(cell.pdcchs.begin(), cell.pdcchs.end(), [&](const Cell::Pdcch& pdcch) {
          return pdcch.rnti == rnti && pdcch.slot >= from && pdcch.slot < to;
        }));
  }
  // Those of random access: for the RA-RNTI and TC-RNTIs
  size_t n_common_dcis() const {
    return static_cast<size_t>(
        std::count_if(cell.pdcchs.begin(), cell.pdcchs.end(), [](const Cell::Pdcch& pdcch) {
          return pdcch.rnti == 276 || (pdcch.rnti >= 0x4601 && pdcch.rnti <= 0xEFFF);
        }));
  }
  void remove_all() {
    for (uint16_t i = 0; i < kMaxUe; ++i) {
      if (cell.sched.harq.ue(UeIndex{i}).rnti() != 0) {
        cell.remove(UeIndex{i});
      }
    }
  }
  std::vector<std::string> events_of(Rnti rnti) const {
    std::vector<std::string> found;
    for (const Cell::Event& event : cell.events) {
      if (event.rnti == rnti) {
        found.push_back(event.what);
      }
    }
    return found;
  }

  Cell cell{GetParam()};
};
INSTANTIATE_TEST_SUITE_P(Bandwidth, RandomAccessTest, testing::Values(20, 40));

using Events = std::vector<std::string>;

// --- Timelines ----------------------------------------------------------------------------------

// ran-protocols.md 2.6, by hand from TS 38.213 V17.14.0 8.2 to 8.4 with the 7D1S2U pattern and 3
// slots from the tick to the slot it schedules. Slots after that of the preamble, number 19 of its
// frame: RachEntry in tick 2, RAR in slot 5 (4 of the frame), Msg3 in slot 5 + K2 1 + 3 = 9 (8).
// Its result comes 2 or 5 ticks later. Msg4 is 3 slots after the answer of RRC, here in the same
// tick, and its ACK in the first UL slot that is 13 symbols + 0.5 ms later: from slot 13 of the
// frame slot 18, from slot 16 slot 19.
TEST_P(RandomAccessTest, TimelineOfASetup) {
  for (const auto& [ticks, msg4, ack] :
       std::vector<std::tuple<int, int, int>>{{2, 14, 19}, {5, 17, 20}}) {
    for (int frame = 0; frame < 2; ++frame) {
      cell.pusch_ticks = [ticks = ticks](int64_t) { return ticks; };
      cell.reply_ticks = 0;
      cell.run_to(cell.now / 40 * 40 + 40 + int64_t{20} * frame);
      const int64_t prach = next_prach();
      RaUe& ue = cell.add({.ccch = ccch(1)});
      ue.start(cell.now);
      const size_t before = cell.n_events("ContentionResolved");
      ASSERT_TRUE(cell.run_until([&] { return cell.n_events("ContentionResolved") > before; }, 60));
      EXPECT_EQ(ue.times().msg1, prach);
      EXPECT_EQ(ue.times().rar, prach + 5);
      EXPECT_EQ(ue.times().msg3, prach + 9);
      EXPECT_EQ(ue.times().resolved, prach + msg4);
      EXPECT_EQ(ue.times().ack, prach + ack);
      EXPECT_EQ(cell.now, prach + ack + 2 + 1);
      EXPECT_EQ(ue.rrc(), Bytes(150, 0x5A));
      EXPECT_EQ(ue.attempts(), 1);
      // The RAR in slot 4 and Msg4: nothing else wants a part of the CORESET.
      for (const Cell::Pdcch& pdcch : cell.pdcchs) {
        EXPECT_TRUE(pdcch.rnti == kSiRnti || pdcch.aggregation_level == 8) << pdcch.slot;
      }
      EXPECT_FALSE(cell.ra.awaits_msg4_ack(cell.index_of(ue.c_rnti())));
      EXPECT_EQ(cell.ra.n_open(), 0U);
      cell.remove(cell.index_of(ue.c_rnti()));
      EXPECT_EQ(cell.ra.n_rntis(), 0U);
      cell.ues.clear();
    }
  }
}

// TS 38.321 V17.15.0 5.1.5: a grant for a new transmission on the C-RNTI. The result of Msg3 comes
// in tick 10, the DCI is in slot 13 and its PUSCH in slot 18, both of the frame.
TEST_P(RandomAccessTest, TimelineWithTheCRnti) {
  const UeIndex index = cell.connect(0xF123);
  RaUe& ue = cell.add({.c_rnti = Rnti{0xF123}});
  const int64_t prach = next_prach();
  ue.start(cell.now);
  EXPECT_TRUE(cell.run_until([&] { return cell.n_events("Pusch") == 1; }, 60));
  EXPECT_EQ(ue.times().msg3, prach + 9);
  EXPECT_EQ(ue.times().resolved, prach + 14);
  EXPECT_EQ(cell.now, prach + 19 + 2 + 1);
  EXPECT_EQ(cell.ra.n_open(), 0U);
  EXPECT_EQ(cell.ra.n_rntis(), 0U);  // the TC-RNTI is back, and 0xF123 is not from there
  EXPECT_EQ(events_of(0xF123), (Events{"UlResourcesLost", "Answered", "Pusch"}));
  EXPECT_TRUE(cell.ra.links().is_up(index));
}

// Slots 11 and 12 of even frames have CSI-RS, which a UE without configuration does not know.
TEST_P(RandomAccessTest, Msg4AvoidsTheCsiRs) {
  for (int frame = 0; frame < 2; ++frame) {
    cell.run_to(cell.now / 40 * 40 + 40 + int64_t{20} * frame);
    const int64_t prach = next_prach();
    RaUe& ue = cell.add({.ccch = ccch(1)});
    ue.start(cell.now);
    // The RAR finds no room before slot 10, so Msg3 is in slot 18, its result in tick 20 and the
    // answer in tick 28, which schedules slot 31: number 11 of the frame after the next.
    cell.reply_ticks = 8;
    cell.occupy = [&](SlotPoint slot) {
      if (test::count_of(slot) < prach + 1 + 10) {
        const auto place = cell.sched.pdcch.find_common(slot, SearchSpace::Common, 8);
        if (place) {
          phy::DlSlotRequest unused{};
          cell.sched.pdcch.add(slot, *place, 1, {.n_bits = 39, .bits = {}}, unused.dl_tti.pdcch);
        }
      }
    };
    ASSERT_TRUE(cell.run_until([&] { return ue.connected(); }, 80));
    cell.occupy = nullptr;
    EXPECT_EQ(ue.times().rar, prach + 11);
    EXPECT_EQ(ue.times().msg3, prach + 19);
    // That frame is even if the one with the preamble is.
    EXPECT_EQ(ue.times().resolved, prach + 1 + 20 + (frame == 0 ? 13 : 11));
    cell.run_to(cell.now + 20);
    cell.remove(cell.index_of(ue.c_rnti()));
    cell.ues.clear();
  }
}

// Slot 0 of an even frame: 16 RBs of CORESET 0 are below the SSB. receive() checks that Msg4 does
// not touch it.
TEST_P(RandomAccessTest, Msg4BesideTheSsb) {
  cell.run_to(cell.now / 40 * 40 + 40);
  const int64_t prach = next_prach();
  cell.reply_ticks = 7;  // result in tick 10, answer in tick 17, which schedules slot 20
  RaUe& ue = cell.add({.ccch = ccch(1)});
  ue.start(cell.now);
  ASSERT_TRUE(cell.run_until([&] { return ue.connected(); }, 60));
  EXPECT_EQ(ue.times().resolved, prach + 21);
  EXPECT_EQ(ue.times().resolved % 40, 0);
  EXPECT_EQ(ue.rrc(), Bytes(150, 0x5A));
}

// --- Msg3 ---------------------------------------------------------------------------------------

// TS 38.213 V17.14.0 8.3: DCI 0_0 for the TC-RNTI. RVs 0, 2, 3, 1 (2.3); one TDD period apart: the
// result of slot 18 comes in tick 20 or 23, the DCI in slot 23 or 26, the PUSCH in slot 28.
TEST_P(RandomAccessTest, Msg3IsRepeated) {
  for (const int ticks : {2, 5}) {
    cell.pusch_ticks = [ticks](int64_t) { return ticks; };
    cell.puschs.clear();
    int n = 0;
    cell.pusch_fails = [&](const phy::PuschPdu&, int64_t) { return ++n < 4; };
    RaUe& ue = cell.add({.ccch = ccch(2)});
    const int64_t prach = next_prach();
    ue.start(cell.now);
    ASSERT_TRUE(cell.run_until([&] { return ue.connected(); }, 100));
    EXPECT_EQ(ue.attempts(), 1);
    const auto sent = puschs(ue.c_rnti());
    ASSERT_EQ(sent.size(), 4U);
    const std::array<uint8_t, 4> rvs = {0, 2, 3, 1};
    for (size_t i = 0; i < 4; ++i) {
      EXPECT_EQ(sent[i].first, prach + 9 + static_cast<int64_t>(10 * i));
      EXPECT_EQ(sent[i].second.rv, rvs[i]);
      EXPECT_EQ(sent[i].second.new_data, i == 0);
      EXPECT_EQ(sent[i].second.tb_size_bytes, 7U);
      EXPECT_EQ(sent[i].second.freq.n_vrb, 2);
    }
    cell.run_to(cell.now + 20);
    cell.remove(cell.index_of(ue.c_rnti()));
    cell.ues.clear();
  }
}

TEST_P(RandomAccessTest, Msg3IsGivenUpAfter4Transmissions) {
  cell.pusch_fails = [](const phy::PuschPdu&, int64_t) { return true; };
  RaUe& ue = cell.add({.ccch = ccch(2)});
  ue.start(cell.now);
  EXPECT_TRUE(cell.run_until([&] { return cell.ra.counters().msg3_lost == 1; }, 100));
  EXPECT_EQ(cell.puschs.size(), 4U);
  EXPECT_EQ(cell.ra.n_rntis(), 0U);
  // The UE listens until its timer ends, 64 ms after the last Msg3, and then begins anew.
  cell.pusch_fails = nullptr;
  const int64_t last = cell.puschs.back().first;
  EXPECT_TRUE(cell.run_until([&] { return ue.connected(); }, 300));
  EXPECT_EQ(ue.attempts(), 2);
  EXPECT_GE(ue.times().msg1, last + 1 + 128);
}

// The UE has not got its RAR and nobody sends (ran-protocols.md 2.6): the access ends with the
// first result, without any DCI for the TC-RNTI.
TEST_P(RandomAccessTest, UeThatMissesTheRar) {
  RaUe& ue = cell.add({.ccch = ccch(2)});
  ue.misses_dl = [&] { return ue.state() == RaUe::State::Rar && ue.attempts() == 1; };
  const int64_t prach = next_prach();
  ue.start(cell.now);
  ASSERT_TRUE(cell.run_until([&] { return cell.ra.counters().msg3_lost == 1; }, 40));
  EXPECT_EQ(cell.now, prach + 9 + 2 + 1);
  EXPECT_EQ(cell.ra.n_open(), 0U);
  EXPECT_EQ(cell.ra.n_rntis(), 0U);
  const Rnti tc_rnti = cell.puschs.at(0).second.rnti;
  ASSERT_TRUE(cell.run_until([&] { return ue.connected(); }, 100));
  EXPECT_EQ(ue.attempts(), 2);
  EXPECT_EQ(ue.times().msg1, prach + 40);  // the window ends with the next occasion
  EXPECT_EQ(puschs(tc_rnti).size(), 1U);
  EXPECT_EQ(n_pdcchs(tc_rnti, 0, cell.now), 0U);
}

// L1 has not looked, so the UE may have sent: again with RV 0 as new data (2.3).
TEST_P(RandomAccessTest, Msg3ThatL1DidNotLookAt) {
  for (const int skipped : {2, 100}) {
    cell.puschs.clear();
    int n = 0;
    cell.pusch_skipped = [&](const phy::PuschPdu&, int64_t) { return ++n <= skipped; };
    RaUe& ue = cell.add({.ccch = ccch(2), .max_attempts = 1});
    const int64_t prach = next_prach();
    const uint64_t lost = cell.ra.counters().msg3_lost;
    ue.start(cell.now);
    EXPECT_EQ(cell.run_until([&] { return ue.connected(); }, 250), skipped == 2);
    Slots slots;
    for (const auto& [slot, pdu] : cell.puschs) {
      slots.push_back(slot);
      EXPECT_EQ(pdu.rv, 0);
      EXPECT_TRUE(pdu.new_data);
    }
    EXPECT_EQ(slots, skipped == 2 ? (Slots{prach + 9, prach + 19, prach + 29})
                                  : (Slots{prach + 9, prach + 19, prach + 29, prach + 39}));
    EXPECT_EQ(cell.ra.counters().msg3_lost - lost, skipped == 2 ? 0U : 1U);
    cell.run_to(cell.now + 20);
    remove_all();
    EXPECT_EQ(cell.ra.n_open(), 0U);
    EXPECT_EQ(cell.ra.n_rntis(), 0U);
    cell.ues.clear();
  }
}

// It was heard once, so the UE has its RAR; now it misses the DCI of a repetition. The same RV goes
// again, and that transmission counts for the limit.
TEST_P(RandomAccessTest, UeThatMissesTheGrantOfARepetition) {
  for (const int missed : {1, 3}) {
    cell.puschs.clear();
    int n = 0;
    cell.pusch_fails = [&](const phy::PuschPdu&, int64_t) { return ++n == 1; };
    RaUe& ue = cell.add({.ccch = ccch(2), .max_attempts = 1});
    ue.misses_dl = [&] {
      return ue.state() == RaUe::State::Contention &&
             cell.puschs.size() <= static_cast<size_t>(missed);
    };
    const uint64_t lost = cell.ra.counters().msg3_lost;
    ue.start(cell.now);
    EXPECT_EQ(cell.run_until([&] { return ue.connected(); }, 250), missed == 1);
    std::vector<int> rvs;
    for (const auto& [slot, pdu] : cell.puschs) {
      rvs.push_back(pdu.rv);
    }
    EXPECT_EQ(rvs, missed == 1 ? (std::vector<int>{0, 2, 2}) : (std::vector<int>{0, 2, 2, 2}));
    EXPECT_EQ(cell.ra.counters().msg3_lost - lost, missed == 1 ? 0U : 1U);
    cell.run_to(cell.now + 20);
    remove_all();
    EXPECT_EQ(cell.ra.n_rntis(), 0U);
    cell.ues.clear();
  }
}

// No room for the DCI of a repetition until the ra-ContentionResolutionTimer of the UE is over, 128
// slots after its Msg3 in slot 9: the access ends in the tick that schedules slot 10 + 128.
TEST_P(RandomAccessTest, TimerEndsAnAccessBeforeTheLimit) {
  cell.pusch_fails = [](const phy::PuschPdu&, int64_t) { return true; };
  const int64_t prach = next_prach();
  RaUe& ue = cell.add({.ccch = ccch(2), .max_attempts = 1});
  ue.start(cell.now);
  cell.occupy = [&](SlotPoint slot) {
    const auto place = cell.sched.pdcch.find_common(slot, SearchSpace::Common, 8);
    if (test::count_of(slot) > prach + 5 && place) {
      phy::DlSlotRequest unused{};
      cell.sched.pdcch.add(slot, *place, 1, {.n_bits = 39, .bits = {}}, unused.dl_tti.pdcch);
    }
  };
  cell.run_to(prach + 138 - 3 - 1);
  EXPECT_EQ(cell.ra.n_open(), 1U);
  cell.run_to(prach + 138 - 3);
  EXPECT_EQ(cell.ra.n_open(), 0U);
  EXPECT_EQ(cell.ra.n_rntis(), 0U);
  EXPECT_EQ(cell.ra.counters().msg3_lost, 1U);
  EXPECT_EQ(cell.puschs.size(), 1U);
}

// Without its RAR on the air there is no use in repeating Msg3: the UE does not know the TC-RNTI.
TEST_P(RandomAccessTest, RarThatWasNotOnTheAir) {
  RaUe& ue = cell.add({.ccch = ccch(2)});
  const int64_t prach = next_prach();
  cell.dl_lost = [&](int64_t slot) { return slot == prach + 5; };
  ue.start(cell.now);
  EXPECT_TRUE(cell.run_until([&] { return cell.ra.counters().msg3_lost == 1; }, 40));
  EXPECT_EQ(cell.now, prach + 9 + 2 + 1);
  EXPECT_EQ(cell.puschs.size(), 1U);
  EXPECT_TRUE(cell.run_until([&] { return ue.connected(); }, 60));
}

TEST_P(RandomAccessTest, Msg3OfNoUse) {
  RaUe& unknown = cell.add({.c_rnti = Rnti{0x5000}, .max_attempts = 1});  // no UE has it
  unknown.start(cell.now);
  EXPECT_TRUE(cell.run_until([&] { return cell.n_events("Useless") == 1; }, 40));
  EXPECT_EQ(cell.ra.counters().msg3_useless, 1U);
  EXPECT_EQ(cell.ra.n_open(), 0U);
  EXPECT_EQ(cell.ra.n_rntis(), 0U);
  cell.run_to(cell.now + 200);
  EXPECT_TRUE(unknown.c_rnti_pdcchs.empty());
  EXPECT_EQ(unknown.state(), RaUe::State::GivenUp);
}

// --- Contention ---------------------------------------------------------------------------------

// Two UEs with one preamble read the same RAR and send on the same RBs.
TEST_P(RandomAccessTest, TwoUesWithOnePreamble) {
  for (const bool capture : {true, false}) {
    cell.capture = capture;
    cell.events.clear();
    RaUe& first = cell.add({.ccch = ccch(1), .preamble = uint8_t{17}});
    RaUe& second = cell.add({.ccch = ccch(2), .preamble = uint8_t{17}});
    first.start(cell.now);
    second.start(cell.now);
    ASSERT_TRUE(cell.run_until([&] { return first.connected() && second.connected(); }, 800));
    EXPECT_NE(first.c_rnti(), second.c_rnti());
    if (capture) {  // Msg4 has the identity of the first one, and the other one sees that
      EXPECT_EQ(first.attempts(), 1);
      EXPECT_GE(second.attempts(), 2);
    } else {  // nobody was heard; both begin anew with other preambles
      EXPECT_GE(first.attempts(), 2);
      EXPECT_GE(second.attempts(), 2);
    }
    cell.run_to(cell.now + 100);
    EXPECT_EQ(cell.n_events("ContentionResolved"), 2U);
    cell.remove(cell.index_of(first.c_rnti()));
    cell.remove(cell.index_of(second.c_rnti()));
    cell.ues.clear();
    EXPECT_EQ(cell.ra.n_rntis(), 0U);
  }
}

// Two preambles in one occasion: one RAR PDU for both
TEST_P(RandomAccessTest, TwoPreamblesInOneOccasion) {
  RaUe& first = cell.add({.ccch = ccch(1), .preamble = uint8_t{0}, .delay_ta = 0});
  RaUe& second = cell.add({.ccch = ccch(2), .preamble = uint8_t{63}, .delay_ta = 3846});
  first.start(cell.now);
  second.start(cell.now);
  ASSERT_TRUE(cell.run_until([&] { return first.connected() && second.connected(); }, 80));
  EXPECT_EQ(first.times().rar, second.times().rar);
  EXPECT_EQ(first.times().msg3, second.times().msg3);
  EXPECT_NE(first.times().resolved, second.times().resolved);  // one common DCI in a slot
  EXPECT_FALSE(first.backoff_ms.value());
}

// --- The RAR window -----------------------------------------------------------------------------

// TS 38.213 V17.14.0 8.2, ra-ResponseWindow sl20: slots 1 to 20 after that of the preamble. The
// last one in which a RAR can be is slot 17: 18 and 19 are UL.
TEST_P(RandomAccessTest, NoRarAfterTheWindow) {
  for (const int free_from : {17, 20}) {
    const int64_t prach = next_prach();
    cell.occupy = [&](SlotPoint slot) {
      const int64_t after = test::count_of(slot) - (prach + 1);
      const auto place = cell.sched.pdcch.find_common(slot, SearchSpace::Common, 8);
      if (after < free_from && place) {
        phy::DlSlotRequest unused{};
        cell.sched.pdcch.add(slot, *place, 1, {.n_bits = 39, .bits = {}}, unused.dl_tti.pdcch);
      }
    };
    RaUe& ue = cell.add({.ccch = ccch(1)});
    ue.start(cell.now);
    const uint64_t dropped = cell.ra.counters().preambles_dropped;
    ASSERT_TRUE(cell.run_until([&] { return ue.connected(); }, 100));
    if (free_from == 17) {
      EXPECT_EQ(ue.times().rar, prach + 18);
      EXPECT_EQ(ue.times().msg3, prach + 1 + 28);  // slot 17 + K2 8 + 3
      EXPECT_EQ(ue.attempts(), 1);
    } else {
      EXPECT_EQ(ue.attempts(), 2);
      EXPECT_EQ(ue.n_rars(), 1);
      EXPECT_EQ(cell.ra.counters().preambles_dropped, dropped + 1);
    }
    cell.occupy = nullptr;
    cell.run_to(cell.now + 20);
    cell.remove(cell.index_of(ue.c_rnti()));
    cell.ues.clear();
  }
}

// --- Msg4 ---------------------------------------------------------------------------------------

TEST_P(RandomAccessTest, RejectFreesTheRntiAfterItsAck) {
  cell.on_ccch = [](Rnti, const Bytes&) { return Cell::Reply::Reject; };
  RaUe& ue = cell.add({.ccch = ccch(1)});
  ue.start(cell.now);
  ASSERT_TRUE(cell.run_until([&] { return ue.connected(); }, 60));
  EXPECT_EQ(ue.rrc(), Bytes(4, 0x5A));
  EXPECT_EQ(cell.ra.n_rntis(), 1U);
  cell.run_to(ue.times().ack + 2);
  EXPECT_EQ(cell.ra.n_rntis(), 0U);
  EXPECT_EQ(cell.ra.n_open(), 0U);
  EXPECT_EQ(cell.n_events("ContentionResolved"), 0U);
}

TEST_P(RandomAccessTest, Msg4IsRepeatedUntilItsAck) {
  // The UE misses the TB twice, then its ACK is lost once.
  RaUe& ue = cell.add({.ccch = ccch(1)});
  int missed = 0;
  int lost = 0;
  ue.misses_msg4 = [&] { return ++missed <= 2; };
  // The first two answers are missing because the UE sends none: Dtx.
  cell.pucch_lost = [&](const phy::PucchPdu&, int64_t) { return ++lost <= 3; };
  ue.start(cell.now);
  ASSERT_TRUE(cell.run_until([&] { return cell.n_events("ContentionResolved") == 1; }, 140));
  EXPECT_EQ(ue.attempts(), 1);
  EXPECT_EQ(missed, 3);
  EXPECT_EQ(lost, 4);
  EXPECT_EQ(ue.rrc(), Bytes(150, 0x5A));
  EXPECT_EQ(cell.ra.counters().msg4_lost, 0U);
}

// Msg4 in slot 13 was not on the air, which tick 14 knows: it goes again without waiting for the
// ACK. Slot 17 is a special slot and too late for an ACK in slot 19, so slot 0 of the next frame
// has it. That is an odd one, without SSB and SIB1.
TEST_P(RandomAccessTest, Msg4ThatWasNotOnTheAir) {
  cell.run_to(cell.now / 40 * 40 + 20);
  RaUe& ue = cell.add({.ccch = ccch(1)});
  const int64_t prach = next_prach();
  cell.reply_ticks = 0;
  cell.dl_lost = [&](int64_t slot) { return slot == prach + 14; };
  ue.start(cell.now);
  ASSERT_TRUE(cell.run_until([&] { return cell.n_events("ContentionResolved") == 1; }, 80));
  EXPECT_EQ(ue.times().resolved, prach + 21);
}

// The first ACK is lost, and the UE gets a grant for an SR before Msg4 is repeated. The repetition
// waits if its ACK would be in the slot of the PUSCH (TS 38.213 V17.14.0 9); receive() checks that.
// Msg4 is in slot 13 of the frame, its ACK in slot 18, so the repetition is due in slot 23 and its
// ACK in slot 28, which DL slots 20 to 22 can grant before.
TEST_P(RandomAccessTest, Msg4IsNotRepeatedIntoAPusch) {
  cell.reply_ticks = 0;
  int n_grants_before = 0;
  for (int phase = 0; phase < 20; ++phase) {
    cell.events.clear();
    RaUe& ue = cell.add({.ccch = ccch(1)});
    int n_acks = 0;
    cell.pucch_lost = [&](const phy::PucchPdu&, int64_t) { return ++n_acks == 1; };
    ue.start(cell.now);
    ASSERT_TRUE(cell.run_until([&] { return ue.connected(); }, 60));
    const UeIndex index = cell.index_of(ue.c_rnti());
    cell.run_to(cell.now + phase);
    cell.uplink = {index};
    const HarqEntity& entity = cell.sched.harq.ue(index);
    ASSERT_TRUE(cell.run_until([&] { return entity.ul_free() != 0xFFFF; }, 20));
    cell.uplink.clear();
    n_grants_before += cell.now + 2 < ue.times().resolved + 10 ? 1 : 0;  // the slot scheduled last
    EXPECT_TRUE(cell.run_until([&] { return cell.n_events("ContentionResolved") == 1; }, 60));
    EXPECT_EQ(n_acks, 2);
    cell.pucch_lost = nullptr;
    cell.run_to(cell.now + 20);
    cell.remove(index);
    cell.ues.clear();
  }
  EXPECT_GE(n_grants_before, 3);
}

// The first ACKs of Msg4 are lost, and the UE goes on: it applies the RRCSetup, which takes it up
// to 10 ms (TS 38.331 V17.18.0 Table 12.1-1), answers repetitions on its own PUCCH resource from
// then on, and sends an SR for RRCSetupComplete. That one is heard in any case, whatever the phase
// of its SR (2.13), and the PUSCH ends the access: within two SR periods, or within three if the UL
// slot for the PUSCH is one with a CSI report, about which the gNB cannot know yet
// (PucchAllocator).
TEST_P(RandomAccessTest, SetupWithLostAcks) {
  constexpr int64_t kSrPeriod = 10;
  constexpr int kT300 = 2 * 1000;  // slots, ran-protocols.md 6.1
  cell.reply_ticks = 0;
  for (const bool has_csi : {false, true}) {
    int64_t longest = 0;
    int64_t longest_sr = 0;
    int n_by_sr = 0;
    int n_late = 0;
    for (const uint8_t u : std::array<uint8_t, 8>{0, 6, 13, 20, 27, 31, 34, 35}) {
      UeL2Config config = test::make_test_ue(*cell.config, u);
      config.csi.enabled = has_csi;
      cell.ue_config = &config;
      for (int phase = 0; phase < 5 * 2 * 2; ++phase) {
        const int n_lost = 1 + phase % 5;
        const int setup_slots = phase / 5 % 2 == 0 ? 20 : 6;
        cell.run_to(cell.now / 40 * 40 + 39 + int64_t{20} * (phase / 10));
        cell.events.clear();
        int n_acks = 0;
        cell.pucch_lost = [&](const phy::PucchPdu&, int64_t) { return ++n_acks <= n_lost; };
        RaUe& ue = cell.add(
            {.ccch = ccch(u), .max_attempts = 1, .config = &config, .setup_slots = setup_slots});
        ue.start(cell.now);
        ASSERT_TRUE(cell.run_until([&] { return ue.connected(); }, 60));
        const int64_t begin = ue.times().resolved + 1 + 20;
        ASSERT_TRUE(cell.run_until([&] { return cell.n_events("ContentionResolved") == 1; }, 120))
            << "UE " << int{u} << ", " << n_lost << " ACKs lost, applied after " << setup_slots;
        const int64_t end = cell.now - 1;
        longest = std::max(longest, end - begin);
        n_late += end - begin > 2 * kSrPeriod ? 1 : 0;
        EXPECT_LE(end - begin, (has_csi ? 3 : 2) * kSrPeriod);
        EXPECT_LT(end - ue.times().msg3, kT300);
        const auto sr = std::find_if(cell.events.begin(), cell.events.end(),
                                     [](const Cell::Event& event) { return event.what == "Sr"; });
        if (sr != cell.events.end()) {
          ++n_by_sr;
          longest_sr = std::max(longest_sr, sr->slot - 2 - begin);
          EXPECT_LE(sr->slot - 2 - begin, kSrPeriod);
        }
        cell.run_to(cell.now + 20);
        cell.remove(cell.index_of(ue.c_rnti()));
        cell.ues.clear();
        cell.pucch_lost = nullptr;
      }
      cell.ue_config = nullptr;
    }
    EXPECT_GT(n_by_sr, 50);
    RecordProperty(has_csi ? "slots_from_10_ms_with_csi" : "slots_from_10_ms",
                   "SR " + std::to_string(longest_sr) + ", end " + std::to_string(longest) + ", " +
                       std::to_string(n_late) + " of 160 later than 2 SR periods, " +
                       std::to_string(n_by_sr) + " by SR");
  }
  EXPECT_EQ(cell.ra.counters().msg4_lost, 0U);
}

// 10 ms after its first Msg4 a UE gets no repetition whose ACK would be in the slot of its SR. It
// has the earlier deadline, but the slot is not lost: Msg4 of the other UE takes it. Slots of the
// frame after the preamble: Msg4 of the first UE in 13, repeated in 23; its SR is in slots 8 of the
// TDD period, where the ACK for slot 33 would be, so it comes again in slot 34.
TEST_P(RandomAccessTest, Msg4OfAnotherUeTakesTheSlot) {
  const UeL2Config config = test::make_test_ue(*cell.config, 0);
  ASSERT_EQ(config.sr.offset_slots, 8);
  cell.ue_config = &config;
  RaUe& first = cell.add({.ccch = ccch(1), .preamble = uint8_t{3}, .config = &config});
  RaUe& second = cell.add({.ccch = ccch(2), .preamble = uint8_t{40}});
  const int64_t frame = next_prach() + 1;
  int n = 0;
  cell.on_ccch = [&](Rnti, const Bytes&) {
    cell.reply_ticks = ++n == 1 ? 0 : static_cast<int>(frame + 30 - cell.now);
    return Cell::Reply::Setup;
  };
  cell.pucch_lost = [&](const phy::PucchPdu& pdu, int64_t) { return pdu.rnti == first.c_rnti(); };
  first.start(cell.now);
  second.start(cell.now);
  cell.run_to(frame + 34);
  ASSERT_TRUE(first.connected() && second.connected());
  EXPECT_EQ(second.times().resolved, frame + 33);
  Slots of_first;
  for (const Cell::Pdcch& pdcch : cell.pdcchs) {
    if (pdcch.rnti == first.c_rnti() && !pdcch.ul) {
      of_first.push_back(pdcch.slot - frame);
    }
  }
  EXPECT_EQ(of_first, (Slots{13, 23, 34}));
}

// RRCReestablishment brings no PUCCH-Config, and the UE has released the one it had (6.5): all its
// ACKs come on the common resources, also after 10 ms.
TEST_P(RandomAccessTest, ReestablishmentWithLostAcks) {
  const UeIndex index = cell.connect(0xF123);
  EXPECT_TRUE(cell.ra.fail_link(index, Cause::RlcMaxRetx));
  cell.on_ccch = [&](Rnti tc_rnti, const Bytes&) {
    cell.commands.emplace_back(cell.now + 2, [&, tc_rnti] {
      cell.ra.reestablish_ue(index, tc_rnti);
      cell.sched.pucch.remove_ue(index);
      cell.srb1[index] = Bytes(12, 0x77);
    });
    return Cell::Reply::Nothing;
  };
  int n_acks = 0;
  cell.pucch_lost = [&](const phy::PucchPdu&, int64_t) { return ++n_acks <= 5; };
  RaUe& ue = cell.add({.ccch = ccch(9), .max_attempts = 1});
  ue.start(cell.now);
  ASSERT_TRUE(cell.run_until([&] { return ue.connected(); }, 100));
  EXPECT_TRUE(cell.run_until([&] { return !cell.ra.awaits_msg4_ack(index); }, 100));
  EXPECT_EQ(n_acks, 6);
  EXPECT_GT(cell.now, ue.times().resolved + 20);
  EXPECT_EQ(cell.ra.counters().msg4_lost, 0U);
}

// Where the ACK of a repetition goes if the UE has applied the RRCSetup: on that resource no other
// UE may have its ACK. n_others UEs have DL data, with 4 DCIs in every slot.
TEST_P(RandomAccessTest, OwnResourceForTheAckOfARepetition) {
  const auto measure = [&](uint8_t n_others, bool is_told) {
    const auto parts = std::make_unique<test::Scheduler>(*cell.config);
    test::Scheduler& sched = *parts;
    std::vector<UeL2Config> configs;
    for (uint8_t u = 0; u <= n_others; ++u) {
      configs.push_back(test::make_test_ue(*cell.config, u));
    }
    for (uint8_t u = 0; u <= n_others; ++u) {
      sched.harq.ue(UeIndex{u}).open(static_cast<Rnti>(0xF000 + u), 16, 16, 4);
      sched.pucch.set_ue(UeIndex{u}, configs[u], u == n_others ? &configs[u] : nullptr);
    }
    const UeL2Config& own = configs[n_others];
    std::mt19937 random(n_others);
    using Place = std::array<int, 3>;  // RBs of the two hops, first symbol
    std::map<int64_t, Place> of_msg4;
    std::map<int64_t, std::vector<Place>> of_others;
    int64_t last_repetition = 0;
    for (int64_t at = 2000; at < 2000 + 4000; ++at) {
      const SlotPoint slot = slot_point(at);
      sched.advance(slot);
      if (!test::is_dl_slot(slot)) {
        continue;
      }
      if (at >= last_repetition + 9) {
        const auto place = sched.pucch.find_common_ack(
            slot, 0, is_told ? std::optional(UeIndex{n_others}) : std::nullopt);
        if (place) {
          sched.pucch.add_common_ack(sched.harq.ue(UeIndex{n_others}), *place, 0);
          const int64_t ul = test::count_of(place->ul_slot);
          const bool csi = ul % 40 == own.csi.offset_slots;
          const auto& set = csi ? own.pucch.set1 : own.pucch.set0;
          if (place->pucch_resource < set.size()) {
            const PucchResource& resource = own.pucch.resources[set[place->pucch_resource]];
            of_msg4[ul] = {resource.start_rb, resource.second_hop_rb, resource.start_symbol};
          }
          last_repetition = at;
        }
      }
      for (int i = 0; i < 4; ++i) {
        const UeIndex ue{static_cast<uint16_t>(random() % n_others)};
        if (const auto place = sched.pucch.find_ack(ue, slot)) {
          sched.pucch.add_ack(ue, *place, 0);
          of_others[test::count_of(place->ul_slot)].push_back(
              {place->shape.first_hop_rb, place->shape.second_hop_rb, place->shape.start_symbol});
        }
      }
    }
    int n = 0;
    for (const auto& [ul, place] : of_msg4) {
      const auto& others = of_others[ul];
      n += std::find(others.begin(), others.end(), place) != others.end() ? 1 : 0;
    }
    EXPECT_GT(of_msg4.size(), 100U);
    return 100.0 * n / static_cast<double>(of_msg4.size());
  };
  std::string text;
  for (const uint8_t n_others : std::array<uint8_t, 5>{5, 6, 12, 18, 31}) {
    const double before = measure(n_others, false);
    const double after = measure(n_others, true);
    text += std::to_string(n_others) + ": " + std::to_string(before) + " -> " +
            std::to_string(after) + "  ";
    EXPECT_EQ(after, 0) << int{n_others} << " others";
  }
  RecordProperty("collisions_percent", text);
}

// L1 reads every ACK as a NACK. After 4 transmissions (2.3) HARQ has given up the TB, and the
// access ends at once, long before the ra-ContentionResolutionTimer.
TEST_P(RandomAccessTest, Msg4IsGivenUpAfter4Nacks) {
  RaUe& ue = cell.add({.ccch = ccch(1)});
  int n = 0;
  cell.pucch_inverted = [&](const phy::PucchPdu&, int64_t) { return ++n <= 100; };
  ue.start(cell.now);
  ASSERT_TRUE(cell.run_until([&] { return cell.ra.counters().msg4_lost == 1; }, 110));
  EXPECT_LT(cell.now, ue.times().msg3 + 1 + 128);
  EXPECT_EQ(n, 4);
  EXPECT_EQ(cell.ra.n_open(), 0U);
  EXPECT_EQ(cell.n_events("ContentionResolved"), 0U);
  EXPECT_EQ(cell.ra.n_rntis(), 1U);  // of the UE, which is ran-cp's to remove
}

// Two answers of RRC in one tick, and one common DCI in a slot: the UE whose
// ra-ContentionResolutionTimer ends first goes first, though its access was opened last.
TEST_P(RandomAccessTest, Msg4WithTheEarlierDeadlineGoesFirst) {
  RaUe& first = cell.add({.ccch = ccch(1), .preamble = uint8_t{3}});
  RaUe& second = cell.add({.ccch = ccch(2), .preamble = uint8_t{40}});
  // Msg3 of the first one is repeated 10 slots later, and its timer starts again.
  const int64_t prach = next_prach();
  Rnti repeated = 0;
  cell.pusch_fails = [&](const phy::PuschPdu& pdu, int64_t slot) {
    repeated = repeated == 0 ? pdu.rnti : repeated;
    return pdu.rnti == repeated && slot == prach + 9;
  };
  cell.on_ccch = [&](Rnti, const Bytes&) {
    cell.reply_ticks = static_cast<int>(prach + 30 - cell.now);
    return Cell::Reply::Setup;
  };
  first.start(cell.now);
  second.start(cell.now);
  ASSERT_TRUE(cell.run_until([&] { return first.connected() && second.connected(); }, 80));
  EXPECT_EQ(first.c_rnti(), repeated);
  EXPECT_LT(first.c_rnti(), second.c_rnti());  // opened in this order
  EXPECT_GE(second.times().resolved, prach + 33);
  EXPECT_LT(second.times().resolved, first.times().resolved);
}

// The TC-RNTI becomes the C-RNTI, so L1 must not get a HarqRelease for it as long as the UE is
// there (2.3). For an RRCReject it does, when the RNTI is given back.
TEST_P(RandomAccessTest, HarqReleaseOfTheTcRnti) {
  for (const bool reject : {false, true}) {
    cell.on_ccch = [reject](Rnti, const Bytes&) {
      return reject ? Cell::Reply::Reject : Cell::Reply::Setup;
    };
    RaUe& ue = cell.add({.ccch = ccch(1)});
    ue.start(cell.now);
    ASSERT_TRUE(cell.run_until([&] { return ue.connected(); }, 60));
    const auto masks = [&] {
      std::vector<int> found;
      for (const auto& [slot, release] : cell.releases) {
        if (release.rnti == ue.c_rnti()) {
          found.push_back(release.harq_mask);
        }
      }
      return found;
    };
    cell.run_to(cell.now + 40);
    EXPECT_EQ(masks(), reject ? std::vector<int>{1} : std::vector<int>{});
    if (!reject) {
      cell.remove(cell.index_of(ue.c_rnti()));
      cell.run_to(cell.now + 20);
      EXPECT_EQ(masks(), std::vector<int>{0xFFFF});
    }
    cell.ues.clear();
  }
}

TEST_P(RandomAccessTest, UeWhoseAcksAreLostIsHeardOnItsPusch) {
  RaUe& ue = cell.add({.ccch = ccch(1)});
  cell.pucch_lost = [](const phy::PucchPdu&, int64_t) { return true; };
  ue.start(cell.now);
  ASSERT_TRUE(cell.run_until([&] { return ue.connected(); }, 60));
  const UeIndex index = cell.index_of(ue.c_rnti());
  EXPECT_TRUE(cell.ra.awaits_msg4_ack(index));
  EXPECT_TRUE(cell.ra.links().answers_sr(index));
  const auto heard = cell.ra.on_pusch(index);
  EXPECT_TRUE(heard.contention_resolved && !heard.recovered);
  EXPECT_FALSE(cell.ra.awaits_msg4_ack(index));
  EXPECT_FALSE(cell.ra.on_pusch(index).contention_resolved);
}

TEST_P(RandomAccessTest, UeWhoseAcksAreLostIsHeardInItsNextMsg3) {
  RaUe& ue = cell.add({.ccch = ccch(1)});
  cell.pucch_lost = [](const phy::PucchPdu&, int64_t) { return true; };
  ue.start(cell.now);
  ASSERT_TRUE(cell.run_until([&] { return ue.connected(); }, 60));
  const Rnti rnti = ue.c_rnti();
  RaUe& again = cell.add({.c_rnti = rnti});
  again.start(cell.now);
  ASSERT_TRUE(cell.run_until([&] { return again.connected(); }, 60));
  EXPECT_EQ(events_of(rnti),
            (Events{"UlCcch", "ContentionResolved", "UlResourcesLost", "Answered"}));
  EXPECT_EQ(cell.ra.n_open(), 0U);
}

// ra-ContentionResolutionTimer sf64: the UE has discarded the TC-RNTI 128 slots after Msg3.
TEST_P(RandomAccessTest, AnswerOfRrcThatComesTooLate) {
  for (const int ticks : {120, 124, 126, 140}) {
    cell.ra.set_admission({.ra_enabled = true, .backoff_index = 0xFF});
    cell.reply_ticks = ticks;
    RaUe& ue = cell.add({.ccch = ccch(1), .max_attempts = 1});
    ue.start(cell.now);
    const uint64_t late = cell.ra.counters().late_answers;
    const uint64_t lost = cell.ra.counters().msg4_lost;
    cell.run_until([&] { return ue.state() == RaUe::State::GivenUp || ue.connected(); }, 300);
    cell.run_to(cell.now + 40);
    const int64_t msg3 = ue.times().msg3;
    // The last slot for Msg4 is msg3 + 128, with the PDCCH before the timer ends.
    for (const Cell::Pdcch& pdcch : cell.pdcchs) {
      EXPECT_FALSE(pdcch.rnti >= 0x4601 && pdcch.rnti <= 0xEFFF && !pdcch.ul &&
                   pdcch.slot > msg3 + 128 && pdcch.slot < msg3 + 200);
    }
    if (ticks == 120) {
      EXPECT_TRUE(ue.connected());
    }
    EXPECT_EQ(cell.ra.counters().late_answers + cell.ra.counters().msg4_lost - late - lost,
              ue.connected() ? 0U : 1U);
    if (ticks == 140) {
      EXPECT_FALSE(ue.connected());
      EXPECT_EQ(cell.ra.counters().late_answers, late + 1);
    }
    // ran-cp has made its UE in any case and removes it some time.
    EXPECT_EQ(cell.ra.n_open(), 0U);
    EXPECT_EQ(cell.ra.n_rntis(), 1U);
    cell.remove(UeIndex{0});
    EXPECT_EQ(cell.ra.n_rntis(), 0U);
    cell.ues.clear();
  }
}

// The UE starts its timer again with every repetition of Msg3. The last one is 30 slots after the
// first, and Msg4 comes when the timer of the first one would be over.
TEST_P(RandomAccessTest, TimerRunsFromTheLastMsg3) {
  int n = 0;
  cell.pusch_fails = [&](const phy::PuschPdu&, int64_t) { return ++n < 4; };
  cell.reply_ticks = 115;
  RaUe& ue = cell.add({.ccch = ccch(1), .max_attempts = 1});
  const int64_t prach = next_prach();
  ue.start(cell.now);
  EXPECT_TRUE(cell.run_until([&] { return ue.connected(); }, 300));
  EXPECT_EQ(ue.times().msg3, prach + 9);
  EXPECT_GE(ue.times().resolved, prach + 39 + 2 + 115 + 3);
  EXPECT_GT(ue.times().resolved, prach + 9 + 128);
}

TEST_P(RandomAccessTest, NoAnswerOfRrc) {
  cell.on_ccch = [](Rnti, const Bytes&) { return Cell::Reply::Nothing; };
  RaUe& ue = cell.add({.ccch = ccch(1), .max_attempts = 2});
  ue.start(cell.now);
  cell.run_until([&] { return ue.state() == RaUe::State::GivenUp; }, 400);
  EXPECT_EQ(cell.n_events("UlCcch"), 2U);
  EXPECT_EQ(cell.ra.n_open(), 0U);
  EXPECT_EQ(cell.ra.n_rntis(), 0U);
}

// The answer is as long as RRCSetup can be; it takes a higher MCS, still QPSK.
TEST_P(RandomAccessTest, LongMsg4) {
  cell.setup_bytes = 450;
  RaUe& ue = cell.add({.ccch = ccch(1)});
  ue.start(cell.now);
  EXPECT_TRUE(cell.run_until([&] { return ue.connected(); }, 80));
  EXPECT_EQ(ue.rrc().size(), 450U);
}

// --- Closed, backoff, flood ---------------------------------------------------------------------

TEST_P(RandomAccessTest, ClosedUntilTheFirstSetAdmission) {
  Cell closed(GetParam());
  RaUe& ue = closed.add({.ccch = ccch(1), .max_attempts = 3});
  const UeIndex lost = closed.connect(0x6000);
  EXPECT_TRUE(closed.ra.fail_link(lost, Cause::Dtx));
  ue.start(closed.now);
  closed.run_to(closed.now + 200);
  EXPECT_EQ(closed.ra.counters().preambles, 0U);  // no PRACH in any request
  EXPECT_TRUE(closed.orders(0x6000).empty());
  closed.open(3);
  ue.start(closed.now);
  EXPECT_TRUE(closed.run_until([&] { return ue.connected(); }, 60));
  EXPECT_EQ(ue.backoff_ms, 30);  // TS 38.321 V17.15.0 Table 7.2-1
  EXPECT_FALSE(closed.orders(0x6000).empty());
  closed.ra.set_admission({.ra_enabled = false, .backoff_index = 0xFF});
  const uint64_t preambles = closed.ra.counters().preambles;
  RaUe& late = closed.add({.ccch = ccch(2), .max_attempts = 3});
  closed.run_to(closed.now + 6);  // requests that were sent before
  late.start(closed.now);
  closed.run_to(closed.now + 100);
  EXPECT_EQ(closed.ra.counters().preambles, preambles);
}

phy::RachEntry preamble(uint8_t index) {
  return {.start_symbol = 9,
          .fd_occasion = 0,
          .preamble_index = index,
          .timing_advance = 1,
          .snr_db = 0,
          .power_dbfs = -40};
}

// All 64 preambles in every occasion for 2 s, none of them from a UE
TEST_P(RandomAccessTest, FloodOfPreambles) {
  const UeIndex connected = cell.connect(0xF123);
  const int64_t first = next_prach();
  constexpr int kFrames = 200;
  for (int frame = 0; frame < kFrames; ++frame) {
    for (uint8_t index = 0; index < 64; ++index) {
      cell.false_preambles.emplace_back(first + int64_t{20} * frame, preamble(index));
    }
  }
  size_t most_open = 0;
  while (cell.now < first + int64_t{20} * kFrames) {
    cell.run_to(cell.now);
    most_open = std::max(most_open, cell.ra.n_open());
    // A UE that is connected finds room all the time.
    const SlotPoint next = slot_point(cell.now + 2);  // scheduled last
    if (next.slot % 10 == 5) {
      const SlotPoint ul_slot = next + 3;
      const RbMask free = cell.sched.ul.pusch_free(ul_slot, cell.sched.harq.ue(connected), next);
      EXPECT_GE(longest_run(free).n_rb, GetParam() == 20 ? 27 : 80);
    }
  }
  EXPECT_LE(most_open, 16U);
  EXPECT_EQ(cell.ra.counters().preambles, 64U * kFrames);
  std::map<int64_t, int> per_slot;
  for (const auto& [slot, pdu] : cell.puschs) {
    ++per_slot[slot];
  }
  for (const auto& [slot, n] : per_slot) {
    EXPECT_LE(n, 4);
  }

  // One RAR PDU for up to 8 of them and nothing after it. 16 of 20 slots have DL symbols.
  const double share = static_cast<double>(n_common_dcis()) / (16.0 * kFrames);
  RecordProperty("common_dci_share_percent", std::to_string(100 * share));
  EXPECT_LE(share, 0.3);

  // It is over: everything is free again, and a UE gets in at once.
  cell.false_preambles.clear();
  cell.run_to(cell.now + 200);
  EXPECT_EQ(cell.ra.n_open(), 0U);
  EXPECT_EQ(cell.ra.n_rntis(), 0U);
  EXPECT_EQ(cell.ra.counters().rars, cell.ra.counters().msg3_lost);
  RaUe& ue = cell.add({.ccch = ccch(1)});
  ue.start(cell.now);
  EXPECT_TRUE(cell.run_until([&] { return ue.connected(); }, 60));
  EXPECT_EQ(ue.attempts(), 1);
}

// The PRACH receiver may report a preamble that nobody has sent in 0.1 % of the occasions
// (TS 38.104 8.4.1). Each one costs its RAR and one Msg3 of 2 RBs, and no other DCI.
TEST_P(RandomAccessTest, FalseAlarms) {
  std::mt19937 random(3);
  constexpr int kFrames = 20000;  // 200 s
  const int64_t first = next_prach();
  size_t n_false = 0;
  for (int frame = 0; frame < kFrames; ++frame) {
    if (random() % 1000 == 0) {
      cell.false_preambles.emplace_back(first + int64_t{20} * frame,
                                        preamble(static_cast<uint8_t>(random() % 64)));
      ++n_false;
    }
  }
  cell.run_to(first + int64_t{20} * kFrames + 40);
  EXPECT_GT(n_false, 5U);
  EXPECT_EQ(n_common_dcis(), n_false);
  EXPECT_EQ(cell.puschs.size(), n_false);
  EXPECT_EQ(cell.ra.counters().msg3_lost, n_false);
  EXPECT_EQ(cell.ra.n_open(), 0U);
  EXPECT_EQ(cell.ra.n_rntis(), 0U);
  const double share = static_cast<double>(n_common_dcis()) / (16.0 * kFrames);
  RecordProperty("common_dci_share_percent", std::to_string(100 * share));
  EXPECT_LE(share, 0.0002);
}

// Every number of false preambles in an occasion, not only the extremes: with repetitions a few of
// them would already fill the common search space.
TEST_P(RandomAccessTest, CommonDcisUnderEveryLoad) {
  std::string shares;
  for (const int n : {1, 2, 4, 8, 16, 32, 64}) {
    constexpr int kFrames = 50;
    cell.pdcchs.clear();
    const int64_t first = next_prach();
    for (int frame = 0; frame < kFrames; ++frame) {
      for (int index = 0; index < n; ++index) {
        cell.false_preambles.emplace_back(first + int64_t{20} * frame,
                                          preamble(static_cast<uint8_t>(index)));
      }
    }
    cell.run_to(first + int64_t{20} * kFrames + 40);
    cell.false_preambles.clear();
    const double share = static_cast<double>(n_common_dcis()) / (16.0 * kFrames);
    shares += std::to_string(n) + ":" + std::to_string(100 * share) + " ";
    EXPECT_LE(share, n <= 8 ? 1.05 / 16 : 0.3) << n;
  }
  RecordProperty("common_dci_share_percent", shares);
}

// 40 UEs at once: more than an occasion can serve. The backoff spreads them, and all get in.
TEST_P(RandomAccessTest, ManyUesAtOnce) {
  std::vector<RaUe*> all;
  for (uint8_t i = 0; i < 40; ++i) {
    all.push_back(&cell.add({.ccch = ccch(i), .max_attempts = 100}));
    all.back()->start(cell.now);
  }
  bool backoff = false;
  const bool done = cell.run_until(
      [&] {
        // ran-cp has room for 32 at a time and lets those go that are through.
        size_t n = 0;
        for (RaUe* ue : all) {
          backoff |= ue->backoff_ms == 80;
          n += ue->connected() ? 1U : 0U;
        }
        for (uint16_t i = 0; i < 32; ++i) {
          const Rnti rnti = cell.sched.harq.ue(UeIndex{i}).rnti();
          if (rnti != 0 && cell.now % 40 == 0 && !cell.ra.awaits_msg4_ack(UeIndex{i})) {
            cell.remove(UeIndex{i});
          }
        }
        return n == all.size();
      },
      4000);
  EXPECT_TRUE(done);
  EXPECT_TRUE(backoff);
}

// --- UL grants beside random access (2.4)
// ---------------------------------------------------------

// A UE with its own search space that has UL data all the time. Its grants are in the last DL slots
// that can give them, 6 and 7 of the TDD period for UL slots 8 and 9 (table of K2 in 2.2), and the
// place of the DCI is held before random access is scheduled. granted() is the share of UL slots
// that get their grant.
struct UplinkBesideRa : testing::TestWithParam<std::tuple<int, int>> {
  UplinkBesideRa() : cell(std::get<0>(GetParam())), index(cell.connect(0xF123)) {
    cell.open();
    PdcchConfig pdcch{};
    pdcch.coreset_id = 1;
    pdcch.search_space_id = 2;
    pdcch.coreset_symbols = 1;
    pdcch.candidates = {0, 2, 2, 1, 0};
    pdcch.dmrs_scrambling_id = test::kPci;
    // The first group of 6 RBs is the highest of 45 bits; 51 RBs have 8 whole ones and 106 have 17.
    const int n_groups = std::get<0>(GetParam()) == 20 ? 8 : 17;
    pdcch.coreset_rb_bitmap = ((uint64_t{1} << n_groups) - 1) << (45 - n_groups);
    cell.sched.pdcch.set_ue(index, 0xF123, pdcch);
    cell.hold_places = [this](SlotPoint slot) {
      const auto place =
          is_last(slot) ? cell.sched.pdcch.find_ue(slot, index, level) : std::nullopt;
      return place && holds ? place->prbs : RbMask();
    };
    cell.grant_held = [this](SlotPoint slot) {
      if (is_last(slot)) {
        ++n_slots;
        const auto place = cell.sched.pdcch.find_ue(slot, index, level);
        n_granted += place ? 1U : 0U;
        if (place) {
          cell.sched.dl.add_pdcch(slot, place->prbs, 1);
        }
      }
    };
  }
  static bool is_last(SlotPoint slot) { return slot.slot % 10 == 6 || slot.slot % 10 == 7; }
  double granted() const { return static_cast<double>(n_granted) / static_cast<double>(n_slots); }

  // Preambles that nobody has sent, and from time to time a UE that wants to get in. Its number of
  // attempts, on the average
  double run(int n_false, int n_ues) {
    n_slots = n_granted = 0;
    int attempts = 0;
    for (int i = 0; i < n_ues; ++i) {
      RaUe& ue = cell.add({.ccch = ccch(static_cast<uint8_t>(i)), .max_attempts = 100});
      ue.start(cell.now);
      for (int frame = 0; frame < 10; ++frame) {
        for (int k = 0; k < n_false; ++k) {
          cell.false_preambles.emplace_back(cell.now / 20 * 20 + 19 + int64_t{20} * frame,
                                            preamble(static_cast<uint8_t>((7 * k + i) % 64)));
        }
      }
      cell.run_to(cell.now + 199);
      cell.false_preambles.clear();
      cell.run_until([&] { return ue.connected() && cell.now > ue.times().ack + 3; }, 2000);
      EXPECT_TRUE(ue.connected());
      attempts += ue.attempts();
      cell.remove(cell.index_of(ue.c_rnti()));
      cell.ues.clear();
    }
    return static_cast<double>(attempts) / n_ues;
  }

  Cell cell;
  UeIndex index;
  uint8_t level = static_cast<uint8_t>(std::get<1>(GetParam()));
  bool holds = true;
  size_t n_slots = 0, n_granted = 0;
};
INSTANTIATE_TEST_SUITE_P(BandwidthAndLevel, UplinkBesideRa,
                         testing::Combine(testing::Values(20, 40), testing::Values(2, 4)));

// All UL slots get their grant, whatever the number of preambles, and random access goes on in the
// other slots. The same without held places shows what is at stake.
TEST_P(UplinkBesideRa, EveryUlSlotIsGranted) {
  for (const int n_false : {0, 1, 8, 24, 64}) {
    std::array<double, 2> share{};
    std::array<double, 2> attempts{};
    for (const bool hold : {false, true}) {
      holds = hold;
      attempts[hold ? 1 : 0] = run(n_false, 8);
      share[hold ? 1 : 0] = granted();
    }
    EXPECT_EQ(share[1], 1.0) << n_false;
    EXPECT_LE(share[0], share[1]);
    EXPECT_LE(attempts[1], attempts[0] + 1) << n_false;
    RecordProperty("granted_percent_" + std::to_string(n_false),
                   std::to_string(100 * share[0]) + " -> " + std::to_string(100 * share[1]) +
                       ", attempts " + std::to_string(attempts[0]) + " -> " +
                       std::to_string(attempts[1]));
  }
}

// Msg3 is repeated, and Msg4 too, without a UL slot being lost.
TEST_P(UplinkBesideRa, RepetitionsLeaveTheGrants) {
  std::mt19937 random(5);
  cell.pusch_ticks = [](int64_t) { return 5; };  // so that the DCI is due in slot 6 or 7
  cell.pusch_fails = [&](const phy::PuschPdu&, int64_t) { return random() % 2 == 0; };
  cell.pucch_lost = [&](const phy::PucchPdu&, int64_t) { return random() % 2 == 0; };
  run(0, 30);
  EXPECT_EQ(granted(), 1.0);
  EXPECT_GT(cell.puschs.size(), 45U);
  // At 20 MHz every AL4 candidate of the UE has CCEs in common with that of the common search
  // space, so random access waits. Beside AL2 it goes down to AL4.
  const bool in_last_slot = std::any_of(
      cell.pdcchs.begin(), cell.pdcchs.end(),
      [](const Cell::Pdcch& pdcch) { return pdcch.slot % 10 == 6 || pdcch.slot % 10 == 7; });
  if (std::get<0>(GetParam()) == 20) {
    EXPECT_EQ(in_last_slot, level == 2);
  }
}

// Lost UEs that do not answer, one more in every slot of a frame
TEST_P(UplinkBesideRa, OrdersLeaveTheGrants) {
  for (Rnti rnti = 0xF200; rnti < 0xF200 + 20; ++rnti) {
    EXPECT_TRUE(cell.ra.fail_link(cell.connect(rnti), Cause::Dtx));
    cell.run_to(cell.now + 20);
  }
  cell.run_to(cell.now + 800);
  EXPECT_EQ(granted(), 1.0);
  EXPECT_GE(cell.ra.counters().orders, 20U * 10);
}

// Broadcast needs no mask: SIB1 and paging have slots 0 and 1, and an SI message the first slot of
// its window that has room, also when the window begins just before the last grants.
TEST_P(UplinkBesideRa, BroadcastLeavesTheGrants) {
  for (uint8_t i = 1; i <= 4; ++i) {  // si-WindowLength s5: from slot 0, 5, 10 and 15
    cell.broadcast.set_system_info({.index = i,
                                    .period_frames = 8,
                                    .window_slots = 5,
                                    .at_next_period = false,
                                    .sdu = cell.cp.copy(Bytes(200, i)).release()});
  }
  for (int i = 0; i < 200; ++i) {
    const auto sfn = static_cast<uint16_t>((cell.now / 20 + 2) % 1024);
    if (sfn % 2 == 0) {
      cell.broadcast.page({.sfn = sfn, .pcch = cell.cp.copy(Bytes(100, 7)).release()});
    }
    cell.run_to(cell.now + 19);
  }
  EXPECT_EQ(granted(), 1.0);
  const auto count = [&](Rnti rnti) {
    return std::count_if(cell.pdcchs.begin(), cell.pdcchs.end(),
                         [&](const Cell::Pdcch& pdcch) { return pdcch.rnti == rnti; });
  };
  EXPECT_GE(count(0xFFFE), 97);
  EXPECT_GE(count(0xFFFF), 98 + 4 * 24);
  EXPECT_EQ(cell.broadcast.counters().si_unsent, 0U);
  EXPECT_EQ(cell.broadcast.counters().pages_unsent, 0U);
}

// TS 38.321 V17.15.0 5.1.4: every RAR PDU sets PREAMBLE_BACKOFF, one without a backoff indicator to
// 0. So a UE that has read one and gets no RAR itself must have it from the last one, too: every
// PDU that leaves a preamble of the occasion without answer has one, wherever the PDUs find room.
TEST_P(RandomAccessTest, UesWithoutRarBackOff) {
  std::mt19937 random(9);
  size_t n_without = 0;
  size_t n_later = 0;  // PDUs behind the first of an occasion that leave somebody
  for (const int busy_percent : {0, 30, 60}) {
    for (int n = 5; n <= 64; n += 3) {
      cell.occupy = [&](SlotPoint slot) {
        const auto place = cell.sched.pdcch.find_common(slot, SearchSpace::Common, 8);
        if (place && static_cast<int>(random() % 100) < busy_percent) {
          cell.sched.dl.add_pdcch(slot, place->prbs, 1);
        }
      };
      cell.rar_pdus.clear();
      for (int i = 0; i < n; ++i) {
        cell.add({.ccch = ccch(static_cast<uint8_t>(i)),
                  .preamble = static_cast<uint8_t>(i),
                  .max_attempts = 1});
        cell.ues.back()->start(cell.now);
      }
      cell.run_to(next_prach() + 22);
      for (const auto& ue : cell.ues) {
        if (ue->n_rars() == 0 && ue->backoff_ms) {
          ++n_without;
          EXPECT_EQ(*ue->backoff_ms, 80) << n << " preambles, " << busy_percent << " % busy";
        }
      }
      auto left = static_cast<size_t>(n);
      for (const Cell::RarSent& pdu : cell.rar_pdus) {
        left -= pdu.n_rars;
        EXPECT_EQ(pdu.backoff_ms, left != 0 ? std::optional<int>(80) : std::nullopt)
            << n << " preambles, " << left << " left in slot " << pdu.slot;
        n_later += left != 0 && pdu.slot != cell.rar_pdus.front().slot ? 1U : 0U;
      }
      cell.ues.clear();
      cell.run_to(cell.now + 200);  // what RRC has answered in the meantime
      remove_all();
    }
  }
  EXPECT_GT(n_without, 100U);
  EXPECT_GT(n_later, 50U);
}

// --- UEs that were lost (2.10, 2.12) ------------------------------------------------------------

// A UE with C-RNTI 0xF123 that listens to orders
struct LostUe : RandomAccessTest {
  LostUe() : index(cell.connect(0xF123)) {}
  RaUe& ue() { return cell.add({.c_rnti = kRnti, .follows_orders = true}); }
  static constexpr Rnti kRnti = 0xF123;
  UeIndex index;
};
INSTANTIATE_TEST_SUITE_P(Bandwidth, LostUe, testing::Values(20, 40));

TEST_P(LostUe, OrderAndMsg3BringItBackAfterDtx) {
  ue();
  cell.run_to(cell.now + 3);
  EXPECT_TRUE(cell.ra.fail_link(index, Cause::Dtx));
  EXPECT_FALSE(cell.ra.links().is_up(index));
  const int64_t from = cell.now;
  EXPECT_TRUE(cell.run_until([&] { return cell.n_events("Pusch") == 1; }, 200));
  EXPECT_EQ(events_of(kRnti),
            (Events{"RadioLinkRecovered", "UlResourcesLost", "Answered", "Pusch"}));
  EXPECT_TRUE(cell.ra.links().is_up(index));
  EXPECT_EQ(cell.orders(kRnti).size(), 1U);
  EXPECT_LE(cell.now - from, 120);  // 60 ms (2.12)
  cell.run_to(cell.now + 200);
  EXPECT_EQ(cell.orders(kRnti).size(), 1U);
}

// Nobody answers: every 40 ms an order, no other PDCCH, and a failure of the timing is reported
// 40 ms after the first one.
TEST_P(LostUe, OrdersEvery40Ms) {
  cell.ra.lose_timing(index);
  cell.run_to(cell.now + 500);
  const Slots orders = cell.orders(kRnti);
  ASSERT_GE(orders.size(), 6U);
  for (size_t i = 1; i < orders.size(); ++i) {
    EXPECT_GE(orders[i] - orders[i - 1], 80);
    EXPECT_LE(orders[i] - orders[i - 1], 83);  // the next DL slot with room
  }
  EXPECT_EQ(n_pdcchs(kRnti, 0, cell.now), orders.size());
  EXPECT_EQ(events_of(kRnti), Events{"RadioLinkFailure"});
  // In the tick that schedules the slot 80 after the order
  EXPECT_EQ(cell.events.front().slot, orders[0] + 80 - 3);
  cell.listening = ~(uint32_t{1} << static_cast<uint16_t>(index));  // DRX
  const int64_t from = cell.now + 3;
  cell.run_to(cell.now + 200);
  EXPECT_EQ(n_pdcchs(kRnti, from, cell.now), 0U);
}

TEST_P(LostUe, TimingComesBackWithoutAReport) {
  RaUe& lost = ue();
  cell.ra.lose_timing(index);
  EXPECT_TRUE(cell.run_until([&] { return cell.n_events("Pusch") == 1; }, 200));
  EXPECT_TRUE(lost.connected());
  EXPECT_EQ(events_of(kRnti), (Events{"UlResourcesLost", "Answered", "Pusch"}));
}

// RlcMaxRetx and StopCell: the first Msg3 gets no answer, and for 1.2 s nothing goes to the C-RNTI.
// The UE uses up its 10 attempts, as it must before it asks for a re-establishment.
TEST_P(LostUe, BrokenUeGetsNoPdcchFor1200MsAfterItsMsg3) {
  for (const bool by_stop : {false, true}) {
    cell.events.clear();
    cell.ues.clear();
    RaUe& lost = ue();
    if (by_stop) {
      cell.stop_cell();
      EXPECT_FALSE(cell.ra.links().is_up(index));
      cell.run_to(cell.now + 50);
      cell.start_cell();
    } else {
      EXPECT_TRUE(cell.ra.fail_link(index, Cause::RlcMaxRetx));
    }
    const int64_t begin = cell.now;
    ASSERT_TRUE(cell.run_until([&] { return cell.n_events("Unanswered") == 1; }, 200));
    EXPECT_GE(cell.orders(kRnti).size(), 1U);
    const int64_t msg3 = lost.times().msg3;
    cell.run_to(msg3 + 2399);
    EXPECT_EQ(lost.state(), RaUe::State::GivenUp);
    EXPECT_EQ(lost.attempts(), 11);
    cell.run_to(msg3 + 2400 + 100);
    EXPECT_NE(lost.state(), RaUe::State::GivenUp) << "no order after the silence";
    EXPECT_EQ(n_pdcchs(kRnti, msg3, msg3 + 2400), 0U);
    EXPECT_GE(n_pdcchs(kRnti, msg3 + 2400, cell.now), 1U);
    EXPECT_EQ(n_pdcchs(kRnti, begin, cell.now), [&] {
      const Slots orders = cell.orders(kRnti);
      return static_cast<size_t>(
          std::count_if(orders.begin(), orders.end(), [&](int64_t slot) { return slot >= begin; }));
    }());
    EXPECT_GE(cell.n_events("Unanswered"), 9U);
    EXPECT_EQ(cell.n_events("Answered") + cell.n_events("RadioLinkRecovered") +
                  cell.n_events("UlResourcesLost") + cell.n_events("RadioLinkFailure"),
              0U);
    EXPECT_FALSE(cell.ra.links().answers_sr(index));

    // The re-establishment ends it.
    cell.ues.clear();
    cell.run_to(cell.now + 100);
    cell.on_ccch = [&](Rnti tc_rnti, const Bytes&) {
      cell.commands.emplace_back(cell.now + 2,
                                 [&, tc_rnti] { cell.ra.reestablish_ue(index, tc_rnti); });
      cell.commands.emplace_back(cell.now + 3, [&] { cell.srb1[index] = Bytes(12, 0x77); });
      return Cell::Reply::Nothing;
    };
    RaUe& back = cell.add({.ccch = ccch(9)});
    back.start(cell.now);
    ASSERT_TRUE(cell.run_until([&] { return back.connected(); }, 100));
    EXPECT_EQ(back.rrc(), Bytes(12, 0x77));  // SRB1 behind the identity
    EXPECT_TRUE(cell.ra.links().is_up(index));
    EXPECT_EQ(cell.sched.harq.ue(index).rnti(), back.c_rnti());
    cell.run_to(cell.now + 200);
    EXPECT_FALSE(cell.ra.awaits_msg4_ack(index));
    EXPECT_EQ(n_pdcchs(kRnti, back.times().resolved, cell.now), 0U);
    EXPECT_EQ(cell.ra.n_rntis(), 1U);
    // For the second round
    cell.ues.clear();
    cell.ra.await_refresh(index, kRnti);
    RaUe& refreshed = cell.add({.c_rnti = kRnti});
    refreshed.start(cell.now);
    ASSERT_TRUE(cell.run_until([&] { return refreshed.connected(); }, 100));
    cell.run_to(cell.now + 20);
    EXPECT_EQ(cell.ra.n_rntis(), 0U);
    cell.on_ccch = [](Rnti, const Bytes&) { return Cell::Reply::Setup; };
  }
}

// While the gNB waits for a Msg3 of whomever, no order goes out (2.10). A UE that has sent its
// Msg3 after an order would take the next one for the end of its random access.
TEST_P(LostUe, NoOrderDuringARandomAccess) {
  std::vector<UeIndex> lost = {index};
  std::vector<Rnti> rntis = {kRnti};
  for (Rnti rnti = 0xF200; rnti < 0xF208; ++rnti) {
    lost.push_back(cell.connect(rnti));
    rntis.push_back(rnti);
  }
  for (const Rnti rnti : rntis) {
    cell.add({.c_rnti = rnti, .follows_orders = true});
  }
  std::mt19937 random(11);
  cell.pusch_fails = [&](const phy::PuschPdu&, int64_t) { return random() % 3 == 0; };
  for (int round = 0; round < 60; ++round) {
    for (const UeIndex each : lost) {
      if (cell.ra.links().is_up(each) && random() % 3 == 0) {
        if (random() % 2 == 0) {
          cell.ra.fail_link(each, Cause::Dtx);
        } else {
          cell.ra.lose_timing(each);
        }
      }
    }
    if (random() % 2 == 0) {  // a new UE as well
      RaUe& other = cell.add({.ccch = ccch(static_cast<uint8_t>(round))});
      other.start(cell.now);
    }
    cell.false_preambles.emplace_back(next_prach(), preamble(static_cast<uint8_t>(random() % 64)));
    cell.run_to(cell.now + 100);
    for (uint16_t i = 9; i < 32; ++i) {
      const Rnti rnti = cell.sched.harq.ue(UeIndex{i}).rnti();
      if (rnti != 0 && !cell.ra.awaits_msg4_ack(UeIndex{i})) {
        cell.remove(UeIndex{i});
      }
    }
  }
  EXPECT_GT(cell.ra.counters().orders, 60U);
  EXPECT_EQ(cell.orders_during_ra(), 0U);
  // Every UE whose Msg3 has come is up again.
  cell.false_preambles.clear();
  cell.pusch_fails = nullptr;
  cell.run_to(cell.now + 600);
  for (const UeIndex each : lost) {
    EXPECT_TRUE(cell.ra.links().is_up(each));
  }
}

// From the RachEntry on, also while its RAR waits. Slot 6 of the frame has no RAR, because none of
// its K2 leads to a UL slot, but it has room for an order.
TEST_P(LostUe, NoOrderBeforeTheRar) {
  const int64_t prach = next_prach();
  RaUe& other = cell.add({.ccch = ccch(1)});
  other.start(cell.now);
  cell.occupy = [&](SlotPoint slot) {
    const auto place = cell.sched.pdcch.find_common(slot, SearchSpace::Common, 8);
    if (test::count_of(slot) < prach + 7 && place) {
      phy::DlSlotRequest unused{};
      cell.sched.pdcch.add(slot, *place, 1, {.n_bits = 39, .bits = {}}, unused.dl_tti.pdcch);
    }
  };
  cell.run_to(prach + 1);
  EXPECT_TRUE(cell.ra.fail_link(index, Cause::Dtx));
  ASSERT_TRUE(cell.run_until([&] { return !cell.orders(kRnti).empty(); }, 60));
  EXPECT_EQ(other.times().rar, prach + 8);
  // Slot 7 and K2 8 lead to slot 18; its result is in tick 20, which schedules slot 23.
  EXPECT_EQ(other.times().msg3, prach + 19);
  EXPECT_GE(cell.orders(kRnti).front(), prach + 1 + 23);
  EXPECT_EQ(cell.orders_during_ra(), 0U);
}

// 2.12: RlcMaxRetx releases every HARQ process and the end of the timeAlignmentTimer those of UL,
// in L1 as well. The NDIs stay, so the next TB comes with a toggled one. After a lost timing no ACK
// can come any more: the DL TBs wait for their repetition, with the same NDI and RV 0.
TEST_P(LostUe, HarqOfALostUe) {
  constexpr HarqTb kTb{.size_bytes = 50,
                       .ldpc_base_graph = 2,
                       .n_cb = 1,
                       .mcs_table = McsTable::Qam64,
                       .mcs = 4,
                       .n_rb = 8,
                       .n_data_symbols = 11};
  Rnti rnti = 0xF300;
  for (const Cause cause : {Cause::Dtx, Cause::RlcMaxRetx, Cause::TimingAlignment}) {
    const UeIndex each = cell.connect(++rnti);
    HarqEntity& entity = cell.sched.harq.ue(each);
    const SlotPoint slot = slot_point(cell.now + 3);
    const HarqTx dl = entity.start_dl(3, slot, kTb);
    const HarqTx ul = entity.start_ul(5, slot, slot + 5, kTb);
    EXPECT_EQ(entity.dl_free(), 0xFF & ~(1 << 3));  // 8 until RRC gives more (2.3)
    EXPECT_EQ(entity.ul_free(), 0xFFFF & ~(1 << 5));
    if (cause == Cause::TimingAlignment) {
      cell.ra.lose_timing(each);
    } else {
      EXPECT_TRUE(cell.ra.fail_link(each, cause));
    }
    const bool dl_released = cause == Cause::RlcMaxRetx;
    const bool ul_released = cause != Cause::Dtx;
    ASSERT_EQ(entity.dl_free(), dl_released ? 0xFF : 0xFF & ~(1 << 3));
    ASSERT_EQ(entity.ul_free(), ul_released ? 0xFFFF : 0xFFFF & ~(1 << 5));
    cell.releases.clear();
    cell.run_to(cell.now + 20);
    std::vector<int> masks;
    for (const auto& [at, release] : cell.releases) {
      EXPECT_EQ(release.rnti, rnti);
      masks.push_back(release.harq_mask);
    }
    EXPECT_EQ(masks, ul_released ? std::vector<int>{0xFFFF} : std::vector<int>{});
    if (dl_released) {
      EXPECT_NE(entity.start_dl(3, slot + 40, kTb).ndi, dl.ndi);
    } else if (cause == Cause::TimingAlignment) {
      ASSERT_EQ(entity.dl_repeat(), 1 << 3);
      const HarqTx again = entity.repeat_dl(3, slot + 40);
      EXPECT_EQ(again.ndi, dl.ndi);
      EXPECT_EQ(again.rv, 0);
    }
    if (ul_released) {
      EXPECT_NE(entity.start_ul(5, slot + 40, slot + 45, kTb).ndi, ul.ndi);
    }
  }
}

// The timeAlignmentTimer expires in the middle of DL data. The last DCIs before have not reached
// the UE, or its ACKs have not reached the gNB. If the gNB went on with new TBs, the NDI of a
// process would be toggled twice since the last DCI that the UE has got, and the UE would take the
// TB for a repetition, acknowledge it and drop it (TS 38.321 V17.15.0 5.3.2.2).
TEST_P(LostUe, DlDataAcrossALostTiming) {
  Rnti rnti = 0xF600;
  int n_open = 0;
  bool lost = false;
  cell.pucch_lost = [&](const phy::PucchPdu&, int64_t) { return lost; };
  for (const bool dcis_are_lost : {true, false}) {
    for (int phase = 0; phase < 20; ++phase) {
      const UeIndex each = cell.connect(++rnti);
      RaUe& ue = cell.add({.c_rnti = rnti, .follows_orders = true});
      const uint32_t first = cell.dl_sent;
      cell.downlink = {each};
      cell.dl_is_new = true;
      cell.run_to(cell.now + 40);
      lost = true;
      ue.misses_dl = [&] { return lost && dcis_are_lost; };
      cell.run_to(cell.now + 15 + phase);
      cell.ra.lose_timing(each);
      ue.lose_timing();
      const HarqEntity& entity = cell.sched.harq.ue(each);
      n_open += entity.dl_free() != 0xFF ? 1 : 0;
      cell.run_to(cell.now + 3);  // what was on its way
      lost = false;
      ASSERT_TRUE(cell.run_until([&] { return cell.ra.links().is_up(each); }, 150));
      const uint32_t before = cell.dl_sent;
      cell.run_to(cell.now + 80);
      EXPECT_GT(cell.dl_sent, before + 8);  // as many TBs as processes, so that all have new ones
      cell.dl_is_new = false;
      cell.run_to(cell.now + 60);
      EXPECT_EQ(entity.dl_free(), 0xFF);

      std::vector<uint32_t> sent;
      for (uint32_t number = first; number < cell.dl_sent; ++number) {
        sent.push_back(number);
      }
      std::sort(ue.delivered.begin(), ue.delivered.end());
      EXPECT_EQ(ue.delivered, sent)
          << (dcis_are_lost ? "DCIs" : "ACKs") << " lost, phase " << phase;
      cell.ues.clear();
      cell.remove(each);
      cell.run_to(cell.now + 10);
    }
  }
  EXPECT_GT(n_open, 30);
}

// --- UL HARQ behind a Msg3 (2.6, 2.12) ----------------------------------------------------------

// TS 38.321 V17.15.0 5.4.2.1: Msg3 is in the buffer of UL HARQ process 0 from the RAR on, whatever
// was there. The UE has UL data all the time and starts its random access itself.
struct Process0 : LostUe {
  struct Case {
    bool drops_wrong_size = false;
    bool link_is_up = false;      // the gNB has not lost the UE
    bool timing_is_lost = false;  // the timeAlignmentTimer has expired
    bool hears_nothing = false;   // PDCCHs are lost, not PUSCHs
  };
  struct Outcome {
    uint16_t busy = 0;   // processes when Msg3 came
    int64_t answer = 0;  // tick
    size_t n_wrong = 0;  // TBs that L1 did not expect, granted after the answer
    bool others_go_on = false;
    size_t n_received = 0, n_received_0 = 0;  // in 60 slots after it: all, and on process 0
  };

  // One loss and the way back; phase: in the TDD period, and thereby in the HARQ processes
  Outcome lose(const Case& c, int phase) {
    RaUe& ue = cell.add({.c_rnti = kRnti, .drops_wrong_size = c.drops_wrong_size});
    // MAC reset in both, for the NDIs of a UE that is new here
    cell.sched.harq.ue(index).reset(kRnti);
    cell.uplink = {index};
    cell.run_to(cell.now + 40);
    bool lost = true;
    if (c.hears_nothing) {
      ue.misses_dl = [&] { return lost; };
    }
    cell.pusch_fails = [&](const phy::PuschPdu& pdu, int64_t) { return lost && pdu.rnti == kRnti; };
    cell.run_to(cell.now + 25 + phase);
    if (c.timing_is_lost) {
      cell.ra.lose_timing(index);
      ue.lose_timing();
    } else if (!c.link_is_up) {
      cell.ra.fail_link(index, Cause::Dtx);
    }
    cell.run_to(cell.now + 5);  // grants that are on the way
    ue.misses_dl = nullptr;
    ue.start(cell.now);

    Outcome outcome{};
    const size_t answers = cell.n_events("Answered");
    const HarqEntity& entity = cell.sched.harq.ue(index);
    const uint32_t life = entity.life();
    EXPECT_TRUE(cell.run_until(
        [&] {
          const bool answered = cell.n_events("Answered") > answers;
          outcome.busy = answered ? outcome.busy : static_cast<uint16_t>(~entity.ul_free());
          return answered;
        },
        100));
    outcome.answer = cell.now - 1;
    outcome.others_go_on = entity.life() == life;
    lost = false;
    cell.wrong_tbs.clear();
    cell.received.clear();
    cell.run_to(outcome.answer + 60);
    EXPECT_TRUE(ue.connected());
    EXPECT_EQ(ue.attempts(), 1);
    outcome.n_wrong = static_cast<size_t>(
        std::count_if(cell.wrong_tbs.begin(), cell.wrong_tbs.end(),
                      [&](const auto& tb) { return tb.first >= outcome.answer + 3; }));
    outcome.n_received = cell.received.size();
    outcome.n_received_0 = static_cast<size_t>(
        std::count_if(cell.received.begin(), cell.received.end(),
                      [](const auto& received) { return received.second == 0; }));
    resolved_after = ue.times().resolved - outcome.answer;
    cell.pusch_fails = nullptr;
    cell.uplink.clear();
    cell.run_to(cell.now + 20);
    cell.ues.clear();
    return outcome;
  }
  int64_t resolved_after = 0;  // slots from the tick of the answer
};
INSTANTIATE_TEST_SUITE_P(Bandwidth, Process0, testing::Values(20, 40));

// The UE has got every grant, and L1 has heard every PUSCH. From the answer on it sends nothing but
// the TBs that L1 expects: process 0 has a new one, the others go on with their repetitions.
TEST_P(Process0, IsReleasedByMsg3) {
  for (const bool link_is_up : {true, false}) {
    int n_busy = 0;
    int n_others = 0;
    for (int phase = 0; phase < 20; ++phase) {
      cell.releases.clear();
      const Outcome outcome = lose({.link_is_up = link_is_up}, phase);
      n_busy += outcome.busy & 1;
      n_others += outcome.busy > 1 ? 1 : 0;
      EXPECT_EQ(outcome.n_wrong, 0U) << phase;
      EXPECT_TRUE(outcome.others_go_on);
      // 2 UL slots in 10, from the first one after the answer on
      EXPECT_GE(outcome.n_received, 9U);
      EXPECT_GE(outcome.n_received_0, 1U);
      EXPECT_TRUE(std::any_of(cell.releases.begin(), cell.releases.end(), [&](const auto& each) {
        return each.first > outcome.answer && each.first <= outcome.answer + 10 &&
               each.second.rnti == kRnti && (each.second.harq_mask & 1) != 0;
      }));
    }
    EXPECT_GE(n_busy, 5);
    EXPECT_GE(n_others, 5);
  }
}

// The PDCCHs were lost, so the gNB cannot know which NDI the UE had last for process 0, and the UE
// may take the next grant for a repetition of Msg3. That costs one PUSCH at most and does not touch
// the end of the contention resolution, which is on another process.
TEST_P(Process0, WithAnNdiThatTheUeHasNotGot) {
  for (const bool timing_is_lost : {false, true}) {
    for (const bool drops_wrong_size : {false, true}) {
      size_t n_wrong = 0;
      for (int phase = 0; phase < 20; ++phase) {
        const Outcome outcome = lose({.drops_wrong_size = drops_wrong_size,
                                      .timing_is_lost = timing_is_lost,
                                      .hears_nothing = true},
                                     phase);
        n_wrong += outcome.n_wrong;
        EXPECT_LE(outcome.n_wrong, 1U) << phase;
        EXPECT_GE(outcome.n_received, 8U) << phase;
        EXPECT_GE(outcome.n_received_0, 1U) << phase << ": process 0 is stuck";
        EXPECT_LE(resolved_after, 3 + 10) << phase;
      }
      EXPECT_EQ(n_wrong != 0, !drops_wrong_size) << "the case does not come up";
    }
  }
}

// --- Key refresh (9.5) --------------------------------------------------------------------------

TEST_P(LostUe, RefreshChangesTheRntiOnce) {
  // A UE with an RNTI of ran-slot
  RaUe& ue = cell.add({.ccch = ccch(1)});
  ue.start(cell.now);
  ASSERT_TRUE(cell.run_until([&] { return cell.n_events("ContentionResolved") == 1; }, 80));
  const Rnti before = ue.c_rnti();
  const UeIndex other = cell.index_of(before);
  EXPECT_EQ(cell.ra.n_rntis(), 1U);
  cell.ra.await_refresh(other, 0xF777);
  EXPECT_FALSE(cell.ra.fail_link(other, Cause::Dtx));
  EXPECT_FALSE(cell.ra.fail_link(other, Cause::RlcMaxRetx));
  EXPECT_TRUE(cell.ra.links().is_up(other));

  // It comes, misses the grant and comes again after 64 ms.
  RaUe& refreshed = cell.add({.c_rnti = Rnti{0xF777}});
  refreshed.start(cell.now);
  ASSERT_TRUE(cell.run_until([&] { return cell.n_events("Refreshed") == 1; }, 60));
  EXPECT_EQ(cell.sched.harq.ue(other).rnti(), 0xF777);
  EXPECT_EQ(cell.ra.n_rntis(), 0U);
  refreshed.misses_dl = [&] { return refreshed.attempts() == 1; };
  ASSERT_TRUE(cell.run_until([&] { return refreshed.connected(); }, 300));
  EXPECT_EQ(refreshed.attempts(), 2);
  EXPECT_EQ(cell.n_events("Refreshed"), 1U);
  EXPECT_EQ(cell.n_events("Answered"), 2U);
  EXPECT_EQ(cell.n_events("UlResourcesLost"), 0U);  // also when it is repeated
  EXPECT_EQ(cell.n_events("RadioLinkFailure"), 0U);
}

// 2.12, RlcMaxRetx and StopCell: only a re-establishment helps, so the Msg3 of a refresh that is
// awaited gets no answer either. The refresh may have been asked for before the link broke or, as
// ran-cp hears of it later, after that.
TEST_P(LostUe, RefreshOfABrokenLinkIsNotAnswered) {
  Rnti old_rnti = 0xF400;
  for (const auto& [by_stop, asked_before] :
       std::vector<std::pair<bool, bool>>{{true, true}, {true, false}, {false, false}}) {
    const UeIndex each = cell.connect(++old_rnti);
    const auto new_rnti = static_cast<Rnti>(old_rnti + 0x100);
    cell.events.clear();
    if (asked_before) {
      cell.ra.await_refresh(each, new_rnti);
    }
    if (by_stop) {
      cell.stop_cell();
      cell.run_to(cell.now + 50);
      cell.start_cell();
    } else {
      EXPECT_TRUE(cell.ra.fail_link(each, Cause::RlcMaxRetx));
    }
    if (!asked_before) {
      cell.ra.await_refresh(each, new_rnti);
    }
    RaUe& ue = cell.add({.c_rnti = new_rnti});
    ue.start(cell.now);
    ASSERT_TRUE(cell.run_until([&] { return cell.n_events("Unanswered") == 1; }, 60));
    const int64_t msg3 = ue.times().msg3;
    cell.run_to(msg3 + 2399);
    EXPECT_EQ(ue.state(), RaUe::State::GivenUp);  // so that it asks for the re-establishment
    EXPECT_EQ(ue.attempts(), 11);
    EXPECT_EQ(cell.n_events("Unanswered"), cell.events.size());
    EXPECT_EQ(cell.ra.links().state(each), UeLinks::State::Broken);
    EXPECT_EQ(cell.sched.harq.ue(each).rnti(), old_rnti);
    // The silence begins with the first Msg3 and ends 1.2 s later, with an order to the C-RNTI.
    cell.run_to(msg3 + 2400 + 100);
    EXPECT_EQ(n_pdcchs(old_rnti, msg3, msg3 + 2400), 0U);
    const Slots orders = cell.orders(old_rnti);
    const auto next =
        std::find_if(orders.begin(), orders.end(), [&](int64_t slot) { return slot >= msg3; });
    ASSERT_NE(next, orders.end());
    EXPECT_LE(*next, msg3 + 2400 + 10);
    EXPECT_EQ(n_pdcchs(new_rnti, 0, cell.now), 0U);
    cell.ues.clear();
    cell.remove(each);
  }
}

// 2.6: a link that was lost by Dtx or TimingAlignment is back with the Msg3 of the refresh, and
// ran-cp hears of that first. What was not reported as lost is not reported as back.
TEST_P(LostUe, RefreshBringsALostLinkBack) {
  Rnti rnti = 0xF400;
  for (const Cause cause : {Cause::Dtx, Cause::TimingAlignment}) {
    for (const bool reported : {true, false}) {
      const UeIndex each = cell.connect(++rnti);
      const auto new_rnti = static_cast<Rnti>(rnti + 0x100);
      cell.events.clear();
      if (cause == Cause::TimingAlignment) {
        cell.ra.lose_timing(each);
        cell.run_to(cell.now + (reported ? 100 : 10));
      } else if (reported) {
        EXPECT_TRUE(cell.ra.fail_link(each, cause));
      }
      cell.ra.await_refresh(each, new_rnti);
      if (cause == Cause::Dtx && !reported) {
        EXPECT_FALSE(cell.ra.fail_link(each, cause));  // 9.5
      }
      RaUe& ue = cell.add({.c_rnti = new_rnti});
      ue.start(cell.now);
      ASSERT_TRUE(cell.run_until([&] { return cell.n_events("Pusch") == 1; }, 80));
      Events what;
      for (const Cell::Event& event : cell.events) {
        what.push_back(event.what);
      }
      Events expected = {"Refreshed", "Answered", "Pusch"};
      if (reported) {
        expected.insert(expected.begin(), "RadioLinkRecovered");
      }
      if (reported && cause == Cause::TimingAlignment) {
        expected.insert(expected.begin(), "RadioLinkFailure");
      }
      EXPECT_EQ(what, expected);
      EXPECT_TRUE(cell.ra.links().is_up(each));
      cell.ues.clear();
      cell.remove(each);
    }
  }
}

// The refresh goes with the UE, also if its index is in use again.
TEST_P(LostUe, RefreshOfARemovedUe) {
  for (const bool index_in_use : {false, true}) {
    cell.events.clear();
    const UeIndex each = cell.connect(0xF401);
    cell.ra.await_refresh(each, 0xF501);
    cell.remove(each);
    if (index_in_use) {
      EXPECT_EQ(cell.connect(0xF402), each);
      EXPECT_EQ(cell.ra.links().awaited(each), 0);
    }
    RaUe& ue = cell.add({.c_rnti = Rnti{0xF501}, .max_attempts = 1});
    ue.start(cell.now);
    EXPECT_TRUE(cell.run_until([&] { return cell.n_events("Useless") == 1; }, 60));
    EXPECT_EQ(cell.events.size(), 1U);
    cell.ues.clear();
  }
}

// The old C-RNTI keeps working until the UE changes over.
TEST_P(LostUe, OldRntiDuringARefresh) {
  cell.ra.await_refresh(index, 0xF777);
  RaUe& old = ue();
  old.start(cell.now);
  EXPECT_TRUE(cell.run_until([&] { return old.connected(); }, 80));
  EXPECT_EQ(events_of(kRnti).front(), "UlResourcesLost");
  EXPECT_EQ(cell.sched.harq.ue(index).rnti(), kRnti);
  EXPECT_EQ(cell.ra.links().awaited(index), 0xF777);
}

// --- StopCell -----------------------------------------------------------------------------------

TEST_P(RandomAccessTest, StopEndsEverything) {
  size_t n_answers = 0;
  for (int after = 1; after < 45; after += 3) {  // in every phase of a random access
    RaUe& ue = cell.add({.ccch = ccch(1)});
    ue.start(cell.now);
    cell.run_to(next_prach() + after);
    cell.stop_cell();
    EXPECT_EQ(cell.ra.n_open(), 0U);
    EXPECT_EQ(cell.ra.n_rntis(), cell.sched.harq.ue(UeIndex{0}).rnti() != 0 ? 1U : 0U);
    EXPECT_FALSE(cell.ra.links().is_up(UeIndex{0}));
    cell.ues.clear();
    const uint64_t late = cell.ra.counters().late_answers;
    cell.run_to(cell.now + 30);  // RRC may still answer; AddUe comes even so
    n_answers += cell.ra.counters().late_answers - late;
    cell.start_cell();
    remove_all();
    EXPECT_EQ(cell.ra.n_rntis(), 0U);
    cell.run_to(cell.now + 5);
    RaUe& next = cell.add({.ccch = ccch(2)});
    next.start(cell.now);
    ASSERT_TRUE(cell.run_until([&] { return next.connected(); }, 100)) << after;
    EXPECT_EQ(next.attempts(), 1);
    cell.run_to(cell.now + 30);
    remove_all();
    cell.ues.clear();
  }
  EXPECT_GE(n_answers, 1U);
}

// --- Everything at once -------------------------------------------------------------------------

// UEs come and go for 60 s with losses in both directions. The UE model checks every message.
TEST_P(RandomAccessTest, LongRun) {
  std::mt19937 random(static_cast<uint32_t>(GetParam()));
  cell.pusch_fails = [&](const phy::PuschPdu&, int64_t) { return random() % 5 == 0; };
  cell.pucch_lost = [&](const phy::PucchPdu&, int64_t) { return random() % 10 == 0; };
  cell.dl_lost = [&](int64_t slot) { return slot * 2654435761U % 97 == 0; };
  cell.pusch_ticks = [&](int64_t slot) { return 2 + static_cast<int>(slot / 10 % 4); };
  cell.capture = true;
  cell.on_ccch = [&](Rnti, const Bytes&) {
    const auto what = random() % 10;
    return what == 0 ? Cell::Reply::Nothing : what == 1 ? Cell::Reply::Reject : Cell::Reply::Setup;
  };
  size_t n_ues = 0;
  size_t n_connected = 0;
  while (cell.now < 2000 + 120000) {
    if (random() % 12 == 0 && cell.ues.size() < 20) {
      cell.reply_ticks = static_cast<int>(random() % 12);
      cell.setup_bytes = 100 + random() % 200;
      RaUe& ue =
          cell.add({.c_rnti = {}, .ccch = ccch(static_cast<uint8_t>(n_ues)), .max_attempts = 20});
      ue.misses_dl = [&] { return random() % 20 == 0; };
      ue.start(cell.now);
      ++n_ues;
    }
    cell.run_to(cell.now + 9);
    for (size_t i = 0; i < cell.ues.size();) {
      if (cell.ues[i]->connected() || cell.ues[i]->state() == RaUe::State::GivenUp) {
        n_connected += cell.ues[i]->connected() ? 1U : 0U;
        if (cell.ues[i]->times().ack < cell.now) {
          cell.ues.erase(cell.ues.begin() + static_cast<ptrdiff_t>(i));
          continue;
        }
        n_connected -= cell.ues[i]->connected() ? 1U : 0U;
      }
      ++i;
    }
    if (cell.now / 10 % 60 == 0) {  // ran-cp gives them up
      for (uint16_t i = 0; i < 32; ++i) {
        if (cell.sched.harq.ue(UeIndex{i}).rnti() != 0 && !cell.ra.awaits_msg4_ack(UeIndex{i})) {
          cell.remove(UeIndex{i});
        }
      }
    }
    cell.pdcchs.clear();
    cell.puschs.clear();
    cell.events.clear();
  }
  EXPECT_GT(n_ues, 700U);
  EXPECT_GT(n_connected, n_ues * 95 / 100);
  cell.ues.clear();
  cell.run_to(cell.now + 400);
  remove_all();
  EXPECT_EQ(cell.ra.n_open(), 0U);
  EXPECT_EQ(cell.ra.n_rntis(), 0U);
  EXPECT_LE(cell.sched.harq.open_records(), 0U);
}

}  // namespace
}  // namespace gstack::ran
