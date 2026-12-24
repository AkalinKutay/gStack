#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <optional>
#include <random>
#include <vector>

#include "common/rt/guard.h"
#include "ran/mac/ra/tc_rnti_fifo.h"
#include "ran/mac/ra/ue_links.h"

namespace gstack::ran {
namespace {

using Cause = L2Event::RlfCause;
using State = UeLinks::State;
constexpr UeIndex kUe{3};

// --- RNTIs (ran-protocols.md 2.6) ---------------------------------------------------------------

TEST(TcRntiFifo, GivesOutTheWholeRangeThenTheOldestFirst) {
  auto fifo = std::make_unique<TcRntiFifo>();
  const HarqReleaseQueue releases;
  const rt::RtScope scope;
  for (uint32_t expected = 0x4601; expected <= 0xEFFF; ++expected) {
    const auto rnti = fifo->take(releases);
    ASSERT_TRUE(rnti);
    ASSERT_EQ(*rnti, expected);
  }
  EXPECT_FALSE(fifo->take(releases));
  EXPECT_EQ(fifo->n_used(), 43519U);  // 0xEFFF - 0x4601 + 1
  fifo->put(0x9000);
  fifo->put(0x4601);
  EXPECT_EQ(fifo->take(releases), Rnti{0x9000});
  EXPECT_EQ(fifo->take(releases), Rnti{0x4601});
  EXPECT_FALSE(fifo->take(releases));
}

TEST(TcRntiFifo, WaitsForTheReleaseInL1) {
  auto fifo = std::make_unique<TcRntiFifo>();
  HarqReleaseQueue releases;
  releases.add(0x4601, 1);
  EXPECT_FALSE(fifo->take(releases));
  releases.clear();
  EXPECT_EQ(fifo->take(releases), Rnti{0x4601});
}

TEST(TcRntiFifo, RefreshRntisNeverEnter) {
  auto fifo = std::make_unique<TcRntiFifo>();
  const HarqReleaseQueue releases;
  for (const Rnti rnti : {Rnti{0xF000}, Rnti{0xFFEF}, Rnti{0x4600}, Rnti{0}}) {
    fifo->claim(rnti);
    fifo->put(rnti);
  }
  EXPECT_EQ(fifo->n_used(), 0U);
  for (int i = 0; i < 43519; ++i) {
    const Rnti rnti = fifo->take(releases).value();
    ASSERT_TRUE(rnti >= 0x4601 && rnti <= 0xEFFF);
  }
}

// Against a list: an RNTI has one holder at most, whatever the order of take, claim and put.
TEST(TcRntiFifo, OneHolderAtATime) {
  auto fifo = std::make_unique<TcRntiFifo>();
  const HarqReleaseQueue releases;
  std::mt19937 random(5);
  std::vector<Rnti> used, recent;
  for (int i = 0; i < 300000; ++i) {
    const uint32_t what = random() % 8;
    if (what < 4 && used.size() < 60) {
      const Rnti rnti = fifo->take(releases).value();
      ASSERT_EQ(std::count(used.begin(), used.end(), rnti), 0);
      used.push_back(rnti);
    } else if (what < 5 && !recent.empty()) {  // AddUe after the end of the contention resolution
      const Rnti rnti = recent.back();
      recent.pop_back();
      fifo->claim(rnti);
      used.push_back(rnti);
    } else if (!used.empty()) {
      const size_t at = random() % used.size();
      fifo->put(used[at]);
      recent.push_back(used[at]);
      if (recent.size() > 3) {
        recent.erase(recent.begin());
      }
      used.erase(used.begin() + static_cast<ptrdiff_t>(at));
    }
    ASSERT_EQ(fifo->n_used(), used.size());
  }
}

// --- Links (2.10, 2.12) -------------------------------------------------------------------------

constexpr SlotPoint at(int32_t slot) { return slot_point(1000 + slot); }
constexpr uint32_t kAll = 0xFFFFFFFF;

struct Links : testing::Test {
  Links() { links.add(kUe); }
  // Slots with an order, one for each slot at most
  std::vector<int> orders(int from, int to) {
    std::vector<int> slots;
    for (int slot = from; slot < to; ++slot) {
      failed |= links.advance(at(slot));
      if (const auto ue = links.next_order(at(slot), kAll)) {
        links.on_order(*ue, at(slot));
        slots.push_back(slot);
      }
    }
    return slots;
  }
  UeLinks links;
  uint32_t failed = 0;
};

using Slots = std::vector<int>;

TEST_F(Links, DtxIsReportedOnceAndOrdersCome40MsApart) {
  EXPECT_EQ(orders(0, 200), Slots{});
  EXPECT_TRUE(links.is_up(kUe));
  EXPECT_TRUE(links.fail(kUe, Cause::Dtx));
  EXPECT_FALSE(links.fail(kUe, Cause::Dtx));
  EXPECT_FALSE(links.is_up(kUe));
  EXPECT_TRUE(links.answers_sr(kUe));
  EXPECT_EQ(orders(200, 400), (Slots{200, 280, 360}));
  const auto answer = links.on_msg3(kUe, at(395));
  EXPECT_TRUE(answer.answered && answer.recovered && answer.resources_lost);
  EXPECT_TRUE(links.is_up(kUe));
  EXPECT_EQ(orders(400, 600), Slots{});
  EXPECT_EQ(failed, 0U);
  // The next loss is a new one.
  EXPECT_TRUE(links.fail(kUe, Cause::Dtx));
  EXPECT_EQ(orders(600, 601), Slots{600});
  EXPECT_TRUE(links.on_pusch(kUe));  // on the grant for its SR
  EXPECT_FALSE(links.on_pusch(kUe));
}

TEST_F(Links, TimingIsReportedIfNoMsg3Comes40MsAfterTheFirstOrder) {
  links.lose_timing(kUe);
  EXPECT_EQ(links.state(kUe), State::TimingLost);
  EXPECT_FALSE(links.is_up(kUe) || links.answers_sr(kUe));
  // Nothing counts before the first order is out.
  for (int slot = 0; slot < 300; ++slot) {
    EXPECT_EQ(links.advance(at(slot)), 0U);
  }
  EXPECT_EQ(orders(300, 380), Slots{300});
  EXPECT_EQ(failed, 0U);
  EXPECT_EQ(orders(380, 381), Slots{380});
  EXPECT_EQ(failed, 1U << 3);
  EXPECT_EQ(links.state(kUe), State::Failed);
  EXPECT_TRUE(links.on_msg3(kUe, at(390)).recovered);

  // In time: nobody had to hear of it.
  links.lose_timing(kUe);
  failed = 0;
  EXPECT_EQ(orders(400, 470), Slots{400});
  const auto answer = links.on_msg3(kUe, at(470));
  EXPECT_TRUE(answer.answered && !answer.recovered && answer.resources_lost);
  EXPECT_EQ(orders(470, 700), Slots{});
  EXPECT_EQ(failed, 0U);
}

TEST_F(Links, BrokenUeIsLeftAloneFor1200MsAfterItsFirstMsg3) {
  EXPECT_TRUE(links.fail(kUe, Cause::RlcMaxRetx));
  EXPECT_FALSE(links.fail(kUe, Cause::RlcMaxRetx) || links.fail(kUe, Cause::Dtx));
  EXPECT_FALSE(links.answers_sr(kUe));
  EXPECT_EQ(orders(0, 100), (Slots{0, 80}));
  for (const int slot : {110, 280, 1700}) {  // its attempts; only the first one counts
    const auto answer = links.on_msg3(kUe, at(slot));
    EXPECT_FALSE(answer.answered || answer.recovered || answer.resources_lost);
    EXPECT_EQ(orders(slot, slot + 100), Slots{});
  }
  EXPECT_FALSE(links.on_pusch(kUe));
  EXPECT_EQ(orders(1800, 2700), (Slots{2510, 2590, 2670}));  // 110 + 2 * 1200
  // and again
  EXPECT_FALSE(links.on_msg3(kUe, at(2700)).answered);
  EXPECT_EQ(orders(2700, 5200), (Slots{5100, 5180}));
  links.change_over(kUe, false);  // the re-establishment
  EXPECT_TRUE(links.is_up(kUe));
  EXPECT_EQ(orders(5200, 5400), Slots{});
}

TEST_F(Links, RlcMaxRetxAfterDtxNeedsTheReestablishmentToo) {
  EXPECT_TRUE(links.fail(kUe, Cause::Dtx));
  EXPECT_FALSE(links.fail(kUe, Cause::RlcMaxRetx));  // the failure is known already
  EXPECT_EQ(links.state(kUe), State::Broken);
  EXPECT_FALSE(links.on_msg3(kUe, at(0)).answered);
}

TEST_F(Links, StopBreaksEveryUeAndNobodyElse) {
  links.add(UeIndex{9});
  EXPECT_TRUE(links.fail(UeIndex{9}, Cause::Dtx));
  links.on_cell_stopped();
  EXPECT_EQ(links.state(kUe), State::Broken);
  EXPECT_EQ(links.state(UeIndex{9}), State::Broken);
  EXPECT_EQ(links.state(UeIndex{0}), State::Absent);
  EXPECT_EQ(orders(0, 80), (Slots{0, 1}));  // one in a slot
}

TEST_F(Links, NoFailureWhileAKeyRefreshIsAwaited) {
  links.await_refresh(kUe, 0xF000);
  EXPECT_FALSE(links.fail(kUe, Cause::Dtx) || links.fail(kUe, Cause::RlcMaxRetx));
  EXPECT_TRUE(links.is_up(kUe));
  links.lose_timing(kUe);  // orders, but no report
  EXPECT_EQ(orders(0, 200), (Slots{0, 80, 160}));
  EXPECT_EQ(failed, 0U);
  links.change_over(kUe, true);
  EXPECT_EQ(links.awaited(kUe), 0);
  // The UE has missed the grant and repeats its random access.
  auto answer = links.on_msg3(kUe, at(210));
  EXPECT_TRUE(answer.answered && !answer.recovered && !answer.resources_lost);
  EXPECT_FALSE(links.on_pusch(kUe));
  answer = links.on_msg3(kUe, at(220));
  EXPECT_TRUE(answer.answered && answer.resources_lost);
}

TEST_F(Links, OrdersGoToUesThatListenAndTheOneThatWaitedLongest) {
  links.add(UeIndex{0});
  links.add(UeIndex{31});
  EXPECT_TRUE(links.fail(kUe, Cause::Dtx));
  links.on_order(kUe, at(0));
  EXPECT_TRUE(links.fail(UeIndex{0}, Cause::Dtx));
  links.on_order(UeIndex{0}, at(5));
  EXPECT_TRUE(links.fail(UeIndex{31}, Cause::Dtx));
  EXPECT_EQ(links.next_order(at(90), kAll), UeIndex{31});  // none yet
  EXPECT_EQ(links.next_order(at(90), 0x7FFFFFFF), kUe);
  EXPECT_EQ(links.next_order(at(90), 1), UeIndex{0});
  EXPECT_EQ(links.next_order(at(90), 0), std::nullopt);
  links.remove(UeIndex{31});
  links.remove(kUe);
  EXPECT_EQ(links.next_order(at(84), kAll), std::nullopt);
  EXPECT_EQ(links.next_order(at(85), kAll), UeIndex{0});
}

}  // namespace
}  // namespace gstack::ran
