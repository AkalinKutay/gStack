#include "ran/mac/sched/broadcast/broadcast.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <vector>

#include "common/rt/guard.h"
#include "tests/common/rt_guard/require.h"
#include "tests/ran/broadcast/cell.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::ran {
namespace {

using test::Pdsch;
using Bytes = std::vector<uint8_t>;

Bytes message(size_t size, uint8_t seed) {
  Bytes bytes(size);
  for (size_t i = 0; i < size; ++i) {
    bytes[i] = static_cast<uint8_t>(seed + 7 * i + 1);
  }
  return bytes;
}

// Does the TB hold the message, with zero bits up to its end (TS 38.331 V17.18.0 8.5)?
bool holds(const Bytes& tb, const Bytes& message) {
  return tb.size() >= message.size() && std::equal(message.begin(), message.end(), tb.begin()) &&
         std::all_of(tb.begin() + static_cast<ptrdiff_t>(message.size()), tb.end(),
                     [](uint8_t byte) { return byte == 0; });
}

struct Paging {
  bool short_message;
  uint8_t bits;
  Bytes tb;  // empty: without PDSCH
};
struct Heard {  // in one slot
  bool ssb;
  Bytes sib1;
  std::vector<Bytes> si;
  std::vector<Paging> paging;
};

class BroadcastTest : public testing::TestWithParam<int> {
 protected:
  explicit BroadcastTest(uint32_t tb_blocks = 8)
      : cell_(test::example_cell(GetParam())),
        sched_(std::make_unique<test::Scheduler>(*cell_, tb_blocks)),
        broadcast_(std::make_unique<Broadcast>(sched_->layout, sched_->pdsch, sched_->pdcch)),
        dci_(css_fallback_dci(*cell_).value()) {}

  void set(uint8_t index, const Bytes& sdu, bool at_next_period = false, uint16_t period = 0,
           uint16_t window = 0) {
    L2Command::SystemInfo info{.index = index,
                               .period_frames = period,
                               .window_slots = window,
                               .at_next_period = at_next_period,
                               .sdu = cp_.copy(sdu).release()};
    const rt::RtScope scope;
    broadcast_->set_system_info(info);
  }
  void page(uint16_t sfn, const Bytes& pcch) {
    const L2Command::PagingMessage page{.sfn = sfn, .pcch = cp_.copy(pcch).release()};
    const rt::RtScope scope;
    broadcast_->page(page);
  }

  // Schedules the next slot. occupy: what else is there already.
  Heard step(const std::function<void(SlotPoint)>& occupy = nullptr) {
    const SlotPoint slot = slot_;
    slot_ = slot_ + 1;
    test::clear(request_, slot);
    {
      const rt::RtScope scope;
      sched_->advance(slot);
    }
    if (!test::is_dl_slot(slot)) {
      return {};
    }
    if (occupy) {
      occupy(slot);
    }
    {
      const rt::RtScope scope;
      broadcast_->schedule(slot, request_);
    }
    Heard heard = listen();
    test::drop_tbs(request_);
    return heard;
  }

  // Everything that is on the air has a reader.
  Heard listen() {
    Heard heard{};
    heard.ssb = !request_.dl_tti.ssb.empty();
    if (heard.ssb) {
      EXPECT_EQ(request_.dl_tti.ssb.size(), 1U);
      EXPECT_EQ(request_.dl_tti.ssb[0].block_index, 0);
      mib_ = request_.dl_tti.ssb[0].mib;
    }
    size_t n_pdsch = 0;
    for (const phy::DciPdu& pdu : test::dcis(request_, 0xFFFF)) {
      const Dci10Si dci = unpack_1_0_si(dci_, test::payload_of(pdu)).value();
      EXPECT_EQ(dci.rv, 0);
      const Bytes tb = test::receive(*cell_, request_, 0xFFFF, dci.pdsch,
                                     dci.other_si ? Pdsch::Other : Pdsch::Sib1);
      EXPECT_LE(8 * tb.size(), 2976U);
      if (dci.other_si) {
        heard.si.push_back(tb);
      } else {
        EXPECT_TRUE(heard.sib1.empty());
        heard.sib1 = tb;
        n_rb_ = dci.pdsch.rb.n_rb;
        mcs_ = dci.pdsch.mcs;
      }
      ++n_pdsch;
    }
    for (const phy::DciPdu& pdu : test::dcis(request_, 0xFFFE)) {
      const Dci10Paging dci = unpack_1_0_paging(dci_, test::payload_of(pdu)).value();
      Paging paging{.short_message = dci.has_short_message, .bits = dci.short_message, .tb = {}};
      if (dci.has_scheduling) {
        paging.tb = test::receive(*cell_, request_, 0xFFFE, dci.pdsch, Pdsch::Other);
        ++n_pdsch;
      }
      heard.paging.push_back(paging);
    }
    EXPECT_EQ(request_.dl_tti.pdsch.size(), n_pdsch);
    EXPECT_EQ(request_.tx_data.tbs.size(), n_pdsch);
    return heard;
  }

  // Symbol 1, where every PDSCH but that of SIB1 starts
  void block_all(SlotPoint slot) {
    sched_->dl.add_pdsch(slot,
                         {.vrb = {.start = 0, .n_rb = cell_->coreset0_n_rb},
                          .vrb_context = phy::kVrbCss,
                          .interleaved = false},
                         {.k = 0, .start_symbol = 1, .n_symbols = 1});
  }

  std::unique_ptr<CellConfig> cell_;
  test::Pool cp_{2304, 64};
  std::unique_ptr<test::Scheduler> sched_;
  std::unique_ptr<Broadcast> broadcast_;
  FallbackDci dci_;
  phy::DlSlotRequest request_{};
  SlotPoint slot_{.hsfn = 0, .sfn = 1020, .slot = 0};
  uint32_t mib_ = 0;
  uint32_t n_rb_ = 0, mcs_ = 0;
};
INSTANTIATE_TEST_SUITE_P(Bandwidth, BroadcastTest, testing::Values(20, 40));

// SIB1: TS 38.213 V17.14.0 13 with index 0 of Table 13-11 (O = 0, M = 1, first symbol 0): n0 = 0 in
// frames with even SFN, and the UE monitors n0 and n0 + 1. SSB every 20 ms in slot 0.
TEST_P(BroadcastTest, SsbAndSib1Every20Ms) {
  const Bytes sib1 = message(88, 1);
  set(0, sib1);
  for (int i = 0; i < 200 * 20; ++i) {
    const SlotPoint slot = slot_;
    const Heard heard = step();
    const bool even = slot.sfn % 2 == 0;
    EXPECT_EQ(heard.ssb, even && slot.slot == 0) << slot.sfn << "." << int{slot.slot};
    EXPECT_EQ(!heard.sib1.empty(), even && slot.slot == 1) << slot.sfn << "." << int{slot.slot};
    if (!heard.sib1.empty()) {
      EXPECT_TRUE(holds(heard.sib1, sib1));
    }
    EXPECT_TRUE(heard.si.empty() && heard.paging.empty());
  }
  EXPECT_EQ(mib_, 0x123456U);
  {
    const rt::RtScope scope;
    broadcast_->set_mib(0x654321);
  }
  for (int i = 0; i < 40; ++i) {
    step();
  }
  EXPECT_EQ(mib_, 0x654321U);
  EXPECT_EQ(broadcast_->counters().si_unsent, 0U);
}

// TS 38.213 V17.14.0 10.1 with Y = 0, 8 CCEs and level 4: 4 candidates of search space 0 are on
// CCEs 0, 0, 4 and 4, the one of search space 1 is on CCE 0. That one stays free beside SIB1, for
// example for the RAR.
TEST_P(BroadcastTest, Sib1LeavesTheCommonSearchSpace) {
  set(0, message(88, 1));
  const auto common = [&](SlotPoint slot) {
    return sched_->pdcch.find_common(slot, SearchSpace::Common, 4);
  };
  int n_free = 0;
  for (int i = 0; i < 80; ++i) {
    const SlotPoint slot = slot_;
    if (step().sib1.empty()) {
      continue;
    }
    const auto dcis = test::dcis(request_, 0xFFFF);
    ASSERT_EQ(dcis.size(), 1U);
    EXPECT_EQ(dcis[0].aggregation_level, 4);
    EXPECT_EQ(dcis[0].cce_index, 4);
    ASSERT_TRUE(common(slot));
    EXPECT_EQ(common(slot)->first_cce, 0);
    ++n_free;
  }
  EXPECT_EQ(n_free, 2);

  // CCEs 4 to 7 are taken: SIB1 goes to the others.
  const auto take_upper_half = [&](SlotPoint slot) {
    if (slot.sfn % 2 == 0 && slot.slot == 1) {
      const auto lower = common(slot);
      const auto upper = sched_->pdcch.find_common(slot, SearchSpace::Type0, 4, lower.value().prbs);
      ASSERT_TRUE(upper);
      EXPECT_EQ(upper->first_cce, 4);
      sched_->dl.add_pdcch(slot, upper->prbs, 1);
    }
  };
  bool sent = false;
  for (int i = 0; i < 40; ++i) {
    if (!step(take_upper_half).sib1.empty()) {
      EXPECT_EQ(test::dcis(request_, 0xFFFF).at(0).cce_index, 0);
      sent = true;
    }
  }
  EXPECT_TRUE(sent);
  EXPECT_EQ(broadcast_->counters().si_unsent, 0U);
}

// Sizes by hand from TS 38.214 V17.16.0 5.1.3.2: 108 data REs in an RB (12 symbols, 3 with DMRS),
// so N_info = 216 n R. 88 bytes: MCS 0, R = 120/1024, 27 RBs: 683.4 -> 680 -> 704 bits. 90 bytes:
// 29 RBs: 734.1 -> 728 -> 736 bits. 372 bytes: MCS 4, R = 308/1024, 45 RBs: 2923.6 -> 2912 -> 2976.
TEST_P(BroadcastTest, SizeOfSib1) {
  struct Case {
    size_t bytes, tb_bytes;
    uint32_t mcs, n_rb;
  };
  for (const Case& each : {Case{88, 88, 0, 27}, Case{90, 92, 0, 29}, Case{372, 372, 4, 45}}) {
    const Bytes sib1 = message(each.bytes, 3);
    set(0, sib1);
    Bytes tb;
    for (int i = 0; i < 40; ++i) {
      const Heard heard = step();
      tb = heard.sib1.empty() ? tb : heard.sib1;
    }
    EXPECT_TRUE(holds(tb, sib1));
    EXPECT_EQ(tb.size(), each.tb_bytes);
    EXPECT_EQ(mcs_, each.mcs) << each.bytes;
    EXPECT_EQ(n_rb_, each.n_rb) << each.bytes;
  }
}

// --- Paging -------------------------------------------------------------------------------------

// A UE in RRC_IDLE by the text of TS 38.304 V17.11.0 7.1, with nAndPagingFrameOffset halfT 0 and ns
// one in SIB1: N = T / 2, Ns = 1, PF_offset = 0.
struct IdleUe {
  uint64_t s_tmsi;  // 48 bits
  int cycle;        // T, frames

  bool is_paging_frame(int sfn) const {
    const int n = cycle / 2;
    const int ue_id = static_cast<int>(s_tmsi % 1024);
    return (sfn + 0) % cycle == (cycle / n) * (ue_id % n);
  }
  // pagingSearchSpace 0: the occasions are those of SIB1, for Ns = 1 from the first one of the PF.
  bool listens(SlotPoint slot) const { return is_paging_frame(slot.sfn) && slot.slot <= 1; }
};

TEST_P(BroadcastTest, EveryUeHearsItsPageInItsOccasion) {
  set(0, message(88, 1));
  std::mt19937_64 random(7);
  struct Expected {
    IdleUe ue;
    Bytes pcch;
    int64_t from;
    bool heard = false;
  };
  std::vector<Expected> all;
  std::map<int64_t, Bytes> queue;  // by frame since the start: what ran-cp has to page there
  constexpr int kFramesToRun = 3 * 1024;
  const int64_t first_frame = slot_.hsfn * 1024 + slot_.sfn;
  for (int i = 0; i < 400; ++i) {
    const IdleUe ue{.s_tmsi = random() >> 16, .cycle = 32 << random() % 3};
    const int64_t from = first_frame + 4 + static_cast<int64_t>(random() % (kFramesToRun - 300));
    int64_t frame = from;
    while (!ue.is_paging_frame(static_cast<int>(frame % 1024))) {
      ++frame;
    }
    EXPECT_LT(frame - from, ue.cycle);
    // One message for everybody who has the same occasion, with 9 bytes for each UE
    Bytes& pcch = queue[frame];
    if (pcch.size() == size_t{32} * 9) {
      continue;
    }
    const Bytes record = message(9, static_cast<uint8_t>(random()));
    pcch.insert(pcch.end(), record.begin(), record.end());
    all.push_back({.ue = ue, .pcch = record, .from = from});
  }
  while (slot_index(slot_) / 20 < first_frame + kFramesToRun) {
    const SlotPoint slot = slot_;
    const int64_t frame = slot_index(slot) / 20;
    // ran-cp writes the page two frames ahead (2.5).
    if (slot.slot == 13 && queue.contains(frame + 2)) {
      page(static_cast<uint16_t>((frame + 2) % 1024), queue[frame + 2]);
    }
    const Heard heard = step();
    for (const Paging& paging : heard.paging) {
      EXPECT_FALSE(paging.short_message);
      EXPECT_TRUE(holds(paging.tb, queue.at(frame)));
      for (Expected& each : all) {
        each.heard |= each.ue.listens(slot) && frame >= each.from &&
                      std::search(paging.tb.begin(), paging.tb.end(), each.pcch.begin(),
                                  each.pcch.end()) != paging.tb.end();
      }
    }
  }
  EXPECT_GT(all.size(), 390U);
  EXPECT_TRUE(std::all_of(all.begin(), all.end(), [](const Expected& each) { return each.heard; }));
  EXPECT_EQ(broadcast_->counters().pages_late, 0U);
  EXPECT_EQ(broadcast_->counters().pages_unsent, 0U);
  EXPECT_EQ(broadcast_->counters().si_unsent, 0U);
}

// The longest message with 32 records next to the SSB. In slot 0 it has 16 RBs below the SSB; what
// is there already moves it to slot 1, beside SIB1.
TEST_P(BroadcastTest, LongPageBesideTheSsbOrSib1) {
  set(0, message(88, 1));
  const Bytes pcch = message(290, 5);
  slot_ = {.hsfn = 3, .sfn = 1022, .slot = 0};
  page(1022, pcch);
  EXPECT_TRUE(holds(step().paging.at(0).tb, pcch));
  EXPECT_TRUE(step().paging.empty());
  for (int i = 2; i < 40; ++i) {
    step();
  }

  ASSERT_EQ(slot_.sfn, 0);
  page(0, pcch);
  EXPECT_TRUE(step([&](SlotPoint slot) { block_all(slot); }).paging.empty());
  const Heard heard = step();
  EXPECT_FALSE(heard.sib1.empty());
  EXPECT_TRUE(holds(heard.paging.at(0).tb, pcch));
  EXPECT_EQ(broadcast_->counters().pages_unsent, 0U);
}

TEST_P(BroadcastTest, PagesThatMissTheirFrame) {
  slot_ = {.hsfn = 0, .sfn = 10, .slot = 5};
  const Bytes pcch = message(20, 1);
  page(10, pcch);  // its slots are over
  page(8, pcch);
  page(13, pcch);  // no paging frame: the occasions are in even frames only
  size_t heard = 0;
  while (slot_.sfn != 20) {
    heard += step().paging.size();
  }
  EXPECT_EQ(heard, 0U);
  EXPECT_EQ(broadcast_->counters().pages_late, 3U);

  page(20, pcch);  // no room in either slot
  EXPECT_TRUE(step([&](SlotPoint slot) { block_all(slot); }).paging.empty());
  EXPECT_TRUE(step([&](SlotPoint slot) { block_all(slot); }).paging.empty());
  EXPECT_EQ(broadcast_->counters().pages_unsent, 1U);

  // Two messages for one frame take one slot each.
  page(22, pcch);
  page(22, message(21, 9));
  while (slot_.sfn != 22) {
    step();
  }
  EXPECT_TRUE(holds(step().paging.at(0).tb, pcch));
  EXPECT_TRUE(holds(step().paging.at(0).tb, message(21, 9)));

  for (uint16_t i = 0; i < 9; ++i) {  // the list has 8
    page(static_cast<uint16_t>(30 + 2 * i), pcch);
  }
  EXPECT_EQ(broadcast_->counters().pages_unsent, 2U);
  heard = 0;
  while (slot_.sfn != 60) {
    heard += step().paging.size();
  }
  EXPECT_EQ(heard, 8U);
}

// --- Changes ------------------------------------------------------------------------------------

// TS 38.331 V17.18.0 5.2.2.2.2: the content changes where SFN mod 256 = 0, and the Short Message is
// sent in the period before. Every UE with the default cycle of 128 frames has had an occasion.
TEST_P(BroadcastTest, NewSystemInformationIsAnnounced) {
  const Bytes before = message(88, 1);
  const Bytes after = message(100, 2);
  struct Case {
    uint16_t sfn;
    uint8_t slot;
    int first_frame, change_frame;  // of the Short Messages and of the content
  };
  for (const Case& each : {Case{260, 5, 262, 512}, Case{384, 0, 384, 512}, Case{384, 1, 512, 768},
                           Case{500, 0, 512, 768}, Case{768, 0, 768, 1024}}) {
    slot_ = {.hsfn = 0, .sfn = static_cast<uint16_t>(each.sfn - 1), .slot = 0};
    set(0, before);
    while (slot_ != SlotPoint{.hsfn = 0, .sfn = each.sfn, .slot = each.slot}) {
      step();
    }
    set(0, after, true);
    std::set<int> announced;
    int first_new = -1;
    while (slot_index(slot_) / 20 < 1100) {
      const auto frame = static_cast<int>(slot_index(slot_) / 20);
      const Heard heard = step();
      for (const Paging& paging : heard.paging) {
        EXPECT_TRUE(paging.short_message);
        EXPECT_EQ(paging.bits, 0b1000'0000);  // Table 6.5-1, bit 1
        EXPECT_TRUE(paging.tb.empty());
        EXPECT_TRUE(announced.insert(frame).second) << "twice in one occasion";
      }
      if (!heard.sib1.empty()) {
        const bool is_new = holds(heard.sib1, after);
        EXPECT_TRUE(is_new || holds(heard.sib1, before));
        EXPECT_EQ(is_new, frame >= each.change_frame) << frame;
        first_new = is_new && first_new < 0 ? frame : first_new;
      }
    }
    EXPECT_EQ(first_new, each.change_frame);
    std::set<int> expected;
    for (int frame = each.first_frame; frame < each.change_frame; frame += 2) {
      expected.insert(frame);
    }
    EXPECT_EQ(announced, expected) << each.sfn;
  }
}

TEST_P(BroadcastTest, ShortMessageAndPageShareOneDci) {
  slot_ = {.hsfn = 0, .sfn = 256, .slot = 0};
  set(0, message(88, 1));
  step();
  set(0, message(88, 2), true);
  set(1, message(50, 4), true, 16, 20);  // a second change joins the first one
  const Bytes pcch = message(30, 8);
  page(258, pcch);
  while (slot_.sfn != 258) {
    EXPECT_TRUE(step().si.empty());
  }
  const Heard heard = step();
  ASSERT_EQ(heard.paging.size(), 1U);
  EXPECT_TRUE(heard.paging[0].short_message);
  EXPECT_TRUE(holds(heard.paging[0].tb, pcch));
  EXPECT_TRUE(step().paging.empty());
  // If the page finds no room, the Short Message goes alone and the page follows it.
  page(260, pcch);
  while (slot_.sfn != 260) {
    step();
  }
  const Heard alone = step([&](SlotPoint slot) { block_all(slot); });
  ASSERT_EQ(alone.paging.size(), 1U);
  EXPECT_TRUE(alone.paging[0].short_message && alone.paging[0].tb.empty());
  const Heard late = step();
  ASSERT_EQ(late.paging.size(), 1U);
  EXPECT_TRUE(!late.paging[0].short_message && holds(late.paging[0].tb, pcch));

  while (slot_.sfn != 512) {
    EXPECT_TRUE(step().si.empty());
  }
  step();
  EXPECT_TRUE(holds(step().sib1, message(88, 2)));
  size_t n_si = 0;
  while (slot_.sfn != 528) {
    n_si += step().si.size();
  }
  EXPECT_EQ(n_si, 1U);
}

// Nobody has to be told while the cell is off, and what waited is over when it is on again.
TEST_P(BroadcastTest, WhileTheCellIsStopped) {
  slot_ = {.hsfn = 0, .sfn = 256, .slot = 0};
  set(0, message(88, 1), true);  // before the first Start
  step();
  EXPECT_TRUE(holds(step().sib1, message(88, 1)));
  set(0, message(88, 2), true);
  page(262, message(10, 1));
  page(264, message(10, 1));
  {
    const rt::RtScope scope;
    broadcast_->on_stopped();
  }
  slot_ = {.hsfn = 0, .sfn = 258, .slot = 0};
  EXPECT_TRUE(step().paging.empty());
  EXPECT_TRUE(holds(step().sib1, message(88, 2)));
  while (slot_.sfn != 270) {
    EXPECT_TRUE(step().paging.empty());
  }
}

// --- SI messages --------------------------------------------------------------------------------

// TS 38.331 V17.18.0 5.2.2.3.2: with x = (n - 1) w the window starts at slot x mod 20 of a frame
// with SFN mod T = floor(x / 20) and has w slots.
TEST_P(BroadcastTest, EverySiWindowHasItsMessage) {
  struct Si {
    int n, period, window;
    Bytes sdu;
  };
  const std::vector<Si> all = {
      {1, 16, 5, message(60, 1)}, {2, 8, 5, message(372, 2)}, {4, 32, 5, message(200, 3)}};
  set(0, message(88, 9));
  for (const Si& si : all) {
    set(static_cast<uint8_t>(si.n), si.sdu, false, static_cast<uint16_t>(si.period),
        static_cast<uint16_t>(si.window));
  }
  slot_ = {.hsfn = 0, .sfn = 0, .slot = 0};
  std::map<std::pair<int, int64_t>, int> received;  // (n, window start) -> how often
  constexpr int64_t kSlots = int64_t{20} * 320;
  for (int64_t at = 0; at < kSlots; ++at) {
    for (const Bytes& tb : step().si) {
      for (const Si& si : all) {
        const int x = (si.n - 1) * si.window;
        for (int back = 0; back < si.window; ++back) {
          const int64_t start = at - back;
          if (start % 20 == x % 20 && start / 20 % 1024 % si.period == x / 20 &&
              holds(tb, si.sdu)) {
            ++received[{si.n, start}];
          }
        }
      }
    }
  }
  size_t expected = 0;
  for (const Si& si : all) {
    const int x = (si.n - 1) * si.window;
    for (int64_t start = x; start + si.window <= kSlots; start += int64_t{20} * si.period) {
      EXPECT_EQ((received[{si.n, start}]), 1) << si.n << " " << start;
      ++expected;
    }
  }
  EXPECT_EQ(received.size(), expected);
  EXPECT_EQ(broadcast_->counters().si_unsent, 0U);

  // Taken off the air
  for (const Si& si : all) {
    const rt::RtScope scope;
    broadcast_->set_system_info({.index = static_cast<uint8_t>(si.n),
                                 .period_frames = 0,
                                 .window_slots = 0,
                                 .at_next_period = false,
                                 .sdu = {}});
  }
  for (int i = 0; i < 700; ++i) {
    EXPECT_TRUE(step().si.empty());
  }
}

// A window of 20 slots goes on over the slots with CSI-RS; `receive` finds a PDSCH there.
TEST_P(BroadcastTest, SiWaitsForRoomInItsWindow) {
  const Bytes sdu = message(100, 1);
  set(1, sdu, false, 8, 20);
  slot_ = {.hsfn = 0, .sfn = 8, .slot = 0};
  for (int i = 0; i < 20; ++i) {
    const SlotPoint slot = slot_;
    const Heard heard = step([&](SlotPoint at) {
      if (at.slot < 11) {
        block_all(at);
      }
    });
    EXPECT_EQ(heard.si.size(), slot.slot == 13 ? 1U : 0U) << int{slot.slot};
  }
  // No room in the whole window: the next one shows it.
  for (int i = 0; i < 20 * 16; ++i) {
    const bool is_window = slot_.sfn == 16;
    step([&](SlotPoint at) {
      if (is_window) {
        block_all(at);
      }
    });
  }
  EXPECT_EQ(broadcast_->counters().si_unsent, 1U);
}

// --- tb_dl is empty -----------------------------------------------------------------------------

class BroadcastWithoutBlocks : public BroadcastTest {
 protected:
  BroadcastWithoutBlocks() : BroadcastTest(1) {}
};
INSTANTIATE_TEST_SUITE_P(Bandwidth, BroadcastWithoutBlocks, testing::Values(20));

TEST_P(BroadcastWithoutBlocks, NothingIsAnnouncedWithoutItsTb) {
  set(0, message(88, 1));
  slot_ = {.hsfn = 0, .sfn = 2, .slot = 0};
  page(2, message(20, 1));
  BufferPtr held = sched_->tb_dl.pool().try_acquire();
  EXPECT_TRUE(step().paging.empty());
  const Heard heard = step();
  EXPECT_TRUE(heard.sib1.empty() && heard.paging.empty());
  EXPECT_EQ(request_.dl_tti.pdcch.size(), 0U);
  EXPECT_EQ(broadcast_->counters().no_block, 3U);
  EXPECT_EQ(broadcast_->counters().si_unsent, 1U);
  EXPECT_EQ(broadcast_->counters().pages_unsent, 1U);
}

}  // namespace
}  // namespace gstack::ran
