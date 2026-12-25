#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <deque>
#include <map>
#include <memory>
#include <numeric>
#include <random>
#include <set>
#include <vector>

#include "common/metrics/metrics.h"
#include "common/rt/guard.h"
#include "ran/up/drb_set.h"
#include "ran/up/epochs.h"
#include "ran/up/queues.h"
#include "ran/up/rate_limit.h"
#include "ran/up/ul_per.h"
#include "ran/up/up_events.h"
#include "ran/up/uplink.h"
#include "tests/ran/up/support.h"

namespace gstack::ran::up {
namespace {

using namespace test;

// --- DrbSet, Queues ------------------------------------------------------------------------------

TEST(DrbSet, FindsTheNextMemberLikeAnOrderedSet) {
  std::mt19937 random(1);
  DrbSet set;
  std::set<size_t> reference;
  for (int i = 0; i < 20'000; ++i) {
    const size_t place = random() % kPlaces;
    if (random() % 3 != 0) {
      set.remove(place);
      reference.erase(place);
    } else {
      set.add(place);
      reference.insert(place);
    }
    ASSERT_EQ(set.empty(), reference.empty());
    const size_t other = random() % kPlaces;
    ASSERT_EQ(set.contains(other), reference.contains(other));
    if (!reference.empty()) {
      const size_t from = random() % (kPlaces + 1);
      const auto it = reference.lower_bound(from);
      ASSERT_EQ(set.next(from), it != reference.end() ? *it : *reference.begin());
      ASSERT_EQ(set.parts_in_use(), *reference.rbegin() / 64 + 1);
    }
  }
}

TEST(DrbSet, AddsOnePartOfAnother) {
  DrbSet all, some;
  for (size_t place = 0; place < kPlaces; place += 3) {
    all.add(place);
  }
  some.add(1);
  some.add_part(all, 2);
  for (size_t place = 0; place < kPlaces; ++place) {
    EXPECT_EQ(some.contains(place), place == 1 || (place >= 128 && place < 192 && place % 3 == 0));
  }
  EXPECT_EQ(DrbSet{}.parts_in_use(), 0U);
}

TEST(Queues, KeepTheOrderOfEveryDrb) {
  std::mt19937 random(2);
  Queues<int> queues(100);
  std::map<size_t, std::deque<int>> reference;
  size_t size = 0;
  for (int i = 0; i < 50'000; ++i) {
    const size_t place = random() % 5 * 127;
    std::deque<int>& expected = reference[place];
    ASSERT_EQ(queues.waiting().contains(place), !expected.empty());
    ASSERT_EQ(queues.full(), size == 100);
    if (size < 100 && random() % 2 == 0) {
      queues.push(place, i);
      expected.push_back(i);
      ++size;
    } else if (!expected.empty()) {
      ASSERT_EQ(queues.front(place), expected.front());
      ASSERT_EQ(queues.back(place), expected.back());
      ASSERT_EQ(queues.pop(place), expected.front());
      expected.pop_front();
      --size;
    }
  }
}

// --- Epochs: the acceptance rule of ran-protocols.md 9.5
// -------------------------------------------

constexpr auto kDl = Direction::Dl;
constexpr auto kUl = Direction::Ul;

TEST(Epochs, TakeDataByTheActiveEpochAndBarriersByTheCommand) {
  Epochs epochs;
  epochs.open(5);
  for (const Direction direction : {kDl, kUl}) {
    EXPECT_TRUE(epochs.accepts(direction, false, 5));
    EXPECT_FALSE(epochs.accepts(direction, false, 4));
    EXPECT_FALSE(epochs.accepts(direction, true, 5));
    EXPECT_FALSE(epochs.accepts(direction, true, 6));  // not known yet
    EXPECT_TRUE(epochs.is_ahead(direction, 6));
  }
  epochs.await(6);
  EXPECT_TRUE(epochs.awaits_barrier());
  EXPECT_TRUE(epochs.accepts(kDl, true, 6));
  EXPECT_FALSE(epochs.accepts(kDl, false, 6));  // the barrier comes first
  EXPECT_TRUE(epochs.accepts(kDl, false, 5));

  epochs.pass(kDl, 6);
  EXPECT_TRUE(epochs.accepts(kDl, false, 6));
  EXPECT_FALSE(epochs.accepts(kDl, false, 5));
  EXPECT_FALSE(epochs.accepts(kDl, true, 6));  // only once
  EXPECT_TRUE(epochs.accepts(kUl, false, 5));  // the other direction is still in the old one
  EXPECT_TRUE(epochs.accepts(kUl, true, 6));
  EXPECT_EQ(epochs.finish(6, 5), std::nullopt);
  epochs.pass(kUl, 6);
  EXPECT_EQ(epochs.finish(6, 6), 6);
  EXPECT_FALSE(epochs.awaits_barrier());
  EXPECT_EQ(epochs.finish(6, 6), std::nullopt);  // told once
}

// The barrier of a refresh that a re-establishment has made void never comes.
TEST(Epochs, ALaterBarrierEndsTheOlderCommandToo) {
  Epochs epochs;
  epochs.open(0xFFFE);
  epochs.await(0xFFFF);
  epochs.await(0);  // modulo 2^16
  epochs.pass(kUl, 0);
  EXPECT_FALSE(epochs.accepts(kUl, true, 0xFFFF));
  EXPECT_FALSE(epochs.is_ahead(kUl, 0xFFFF));
  EXPECT_TRUE(epochs.accepts(kDl, true, 0xFFFF));
  EXPECT_EQ(epochs.finish(0xFFFE, 0), std::nullopt);
  epochs.pass(kDl, 0);
  EXPECT_EQ(epochs.finish(0, 0), 0);
  EXPECT_FALSE(epochs.awaits_barrier());
}

TEST(Epochs, OneCommandMayEndWhileTheNextWaits) {
  Epochs epochs;
  epochs.open(1);
  epochs.await(2);
  epochs.await(3);
  epochs.pass(kDl, 3);
  epochs.pass(kUl, 2);
  EXPECT_EQ(epochs.finish(3, 2), 2);
  EXPECT_TRUE(epochs.accepts(kUl, true, 3));
  epochs.await(4);
  epochs.pass(kUl, 3);
  EXPECT_EQ(epochs.finish(3, 3), 3);
  EXPECT_TRUE(epochs.awaits_barrier());
}

TEST(EpochsDeathTest, RejectWhatRanCpMustNotDo) {
  Epochs epochs;
  epochs.open(5);
  EXPECT_DEATH(epochs.await(5), "new epoch");
  epochs.await(6);
  EXPECT_DEATH(epochs.await(6), "new epoch");
  epochs.await(7);
  EXPECT_DEATH(epochs.await(8), "third ReestablishDrb");
}

// --- RateLimit (6.7) -----------------------------------------------------------------------------

TEST(RateLimit, GivesTheRateAndAnyPduWhileItIsNotEmpty) {
  RateLimit limit;
  EXPECT_EQ(limit.available(1'000'000), UINT32_MAX);
  limit.take(1'000'000);  // does not count
  uint64_t now = 5'000'000;
  limit.set_rate(64, now);  // 8000 bytes a second
  EXPECT_EQ(limit.available(now), 9007U);
  limit.take(9000);
  EXPECT_EQ(limit.available(now), 9007U);  // 7 are left
  limit.take(9007);                        // a debt of 9000 bytes: 1.125 s
  EXPECT_EQ(limit.available(now), 0U);
  EXPECT_EQ(limit.available(now += 1'125'000), 0U);
  EXPECT_EQ(limit.available(now += 1), 9007U);
  limit.take(1);
  EXPECT_EQ(limit.available(now += 124), 0U);  // 125 us for 8 bits
  EXPECT_EQ(limit.available(now += 1), 9007U);
  // Not more, however long it was silent
  EXPECT_EQ(limit.available(now += 100'000'000), 9007U);
  limit.take(9007);
  EXPECT_EQ(limit.available(now), 0U);
}

TEST(RateLimit, AFastOneGivesWhatItHolds) {
  RateLimit limit;
  limit.set_rate(100'000, 0);
  EXPECT_EQ(limit.available(0), 250'000U);  // 20 ms
  limit.take(230'000);
  EXPECT_EQ(limit.available(0), 20'000U);
  limit.take(15'000);
  EXPECT_EQ(limit.available(0), 9007U);
  EXPECT_EQ(limit.available(1'000), 17'500U);
}

TEST(RateLimit, AChangeOfTheRateAddsNothing) {
  RateLimit limit;
  limit.set_rate(64, 0);
  limit.take(9007);
  limit.set_rate(100'000, 0);
  EXPECT_EQ(limit.available(0), 0U);
  EXPECT_EQ(limit.available(1000), 12'500U);
  EXPECT_EQ(limit.available(1'000'000), 250'000U);
  limit.set_rate(64, 1'000'000);
  EXPECT_EQ(limit.available(1'000'000), 9007U);
  limit.set_rate(0, 1'000'000);
  EXPECT_EQ(limit.available(1'000'000), UINT32_MAX);
}

// --- UlPerMonitor (2.4.1)
// --------------------------------------------------------------------------

class UlPer : public testing::Test {
 protected:
  using Change = UlPerMonitor::Change;
  static constexpr uint64_t kWindowUs = 2'000'000;

  // A window with 1000 COUNTs of which the last `lost` ones before the end are missing.
  Change window(uint32_t lost, uint32_t sent = 1000) {
    for (uint32_t i = 0; i < sent; ++i) {
      if (i == 0 || i > lost) {
        monitor.on_sdu(1, count);
      }
      ++count;
    }
    return end();
  }
  Change end() {
    EXPECT_EQ(monitor.tick(now + kWindowUs - 1), Change::None);
    return monitor.tick(now += kWindowUs);
  }

  UlPerMonitor monitor;
  uint64_t now = 77;
  uint32_t count = 0;
};

TEST_F(UlPer, OneBadWindowBreaksItAndTwoGoodOnesInARowRestoreIt) {
  monitor.open({.scalar = 1, .exponent = 2, .averaging_ms = 2000}, true, 1, now);
  EXPECT_EQ(window(0), Change::None);
  EXPECT_EQ(window(10), Change::None);  // 10 of 1000 is the rate itself
  EXPECT_EQ(window(11), Change::NotFulfilled);
  EXPECT_EQ(window(500), Change::None);  // known already
  EXPECT_EQ(window(3), Change::None);
  EXPECT_EQ(window(11), Change::None);
  EXPECT_EQ(window(3), Change::None);
  EXPECT_EQ(window(3), Change::Fulfilled);
  EXPECT_EQ(window(3), Change::None);
}

TEST_F(UlPer, AWindowWithoutDataSaysNothing) {
  monitor.open({.scalar = 1, .exponent = 2, .averaging_ms = 2000}, true, 1, now);
  EXPECT_EQ(end(), Change::None);
  EXPECT_EQ(window(20), Change::NotFulfilled);
  EXPECT_EQ(end(), Change::None);
  EXPECT_EQ(end(), Change::None);
  EXPECT_EQ(end(), Change::None);
  EXPECT_EQ(window(0), Change::None);
  EXPECT_EQ(end(), Change::None);
  EXPECT_EQ(window(0), Change::Fulfilled);
}

TEST_F(UlPer, UmStartsAgainAtCountZeroInANewEpochAndAmGoesOn) {
  const UlPerTarget none{.scalar = 0, .exponent = 9, .averaging_ms = 2000};  // no loss at all
  for (const bool rlc_am : {false, true}) {
    now = 0;
    monitor.open(none, rlc_am, 1, now);
    monitor.on_sdu(1, 0);
    monitor.on_sdu(1, 1);
    monitor.on_sdu(2, rlc_am ? 2 : 0);
    EXPECT_EQ(end(), Change::None);
    monitor.on_sdu(3, rlc_am ? 4 : 1);  // one is missing
    EXPECT_EQ(end(), Change::NotFulfilled);
  }
}

TEST_F(UlPer, AnotherTargetStartsANewWindowAndKeepsWhatWasReported) {
  const UlPerTarget voice{.scalar = 1, .exponent = 2, .averaging_ms = 2000};
  monitor.open(voice, true, 1, now);
  EXPECT_EQ(window(20), Change::NotFulfilled);
  for (uint32_t i = 0; i < 100; ++i) {
    monitor.on_sdu(1, count += 2);  // half of them lost
  }
  monitor.reconfigure(voice, now + 5);  // the same: the window goes on
  EXPECT_EQ(end(), Change::None);
  monitor.on_sdu(1, count += 2);
  ++count;
  monitor.reconfigure({.scalar = 5, .exponent = 1, .averaging_ms = 2000}, now);  // 50 %
  EXPECT_EQ(window(400), Change::None);
  EXPECT_EQ(window(400), Change::Fulfilled);
  monitor.reconfigure({.scalar = 1, .exponent = 2, .averaging_ms = 0}, now);  // no control
  monitor.on_sdu(1, count += 50);
  EXPECT_EQ(monitor.tick(now + 100 * kWindowUs), Change::None);
}

// pERExponent has an extension marker, so more than 9 can come (TS 38.413 V17.15.0 9.4.5).
TEST_F(UlPer, TakesAnyExponent) {
  monitor.open({.scalar = 9, .exponent = 200, .averaging_ms = 2000}, true, 1, now);
  EXPECT_EQ(window(0), Change::None);
  EXPECT_EQ(window(1), Change::NotFulfilled);
}

// --- UpEvents ------------------------------------------------------------------------------------

struct EventRing {
  std::unique_ptr<UpEventRing> ring = std::make_unique<UpEventRing>();
  std::unique_ptr<FdNotifier> ran_cp = std::move(FdNotifier::create()).value();
  UpEvents events{*ring, *ran_cp};

  bool notified(uint32_t seen) const { return ran_cp->prepare() != seen; }
};

TEST(UpEvents, NumbersTheEventsAndWakesRanCpOnceForAllOfThem) {
  EventRing to_cp;
  const rt::RtScope scope;
  uint32_t seen = to_cp.ran_cp->prepare();
  to_cp.events.notify();
  EXPECT_FALSE(to_cp.notified(seen));
  to_cp.events.on_error_indication(kUe, 5);
  to_cp.events.on_path_failure({.bytes = {127, 0, 0, 1}, .len = 4});
  EXPECT_FALSE(to_cp.notified(seen));
  to_cp.events.notify();
  EXPECT_TRUE(to_cp.notified(seen));
  seen = to_cp.ran_cp->prepare();
  to_cp.events.notify();
  EXPECT_FALSE(to_cp.notified(seen));

  UpEvent event{};
  ASSERT_TRUE(to_cp.ring->try_pop(event));
  EXPECT_EQ(event.type, UpEvent::Type::GtpErrorIndication);
  EXPECT_EQ(event.seq, 0U);
  EXPECT_EQ(event.ue, kUe);
  EXPECT_EQ(event.session, 5);
  ASSERT_TRUE(to_cp.ring->try_pop(event));
  EXPECT_EQ(event.type, UpEvent::Type::N3PathFailure);
  EXPECT_EQ(event.seq, 1U);
  EXPECT_EQ(event.ue, kNoUe);
  EXPECT_EQ(event.peer.len, 4);
  EXPECT_EQ(event.peer.bytes[0], 127);
}

TEST(UpEventsDeathTest, WhatRepeatsItselfLeavesHalfOfTheRingToTheRest) {
  EventRing to_cp;
  metrics::Counter& left_out = metrics::counter("up_events_left_out");
  const uint64_t before = left_out.value();
  UpEvent event{};
  event.ue = kUe;
  event.type = UpEvent::Type::IntegrityFailure;
  for (int i = 0; i < 2000; ++i) {
    to_cp.events.offer(event);
  }
  EXPECT_EQ(to_cp.ring->size(), 513U);
  EXPECT_EQ(left_out.value() - before, 1487U);
  event.type = UpEvent::Type::CountThreshold;
  for (int i = 0; i < 511; ++i) {
    to_cp.events.write(event);
  }
  EXPECT_DEATH(to_cp.events.write(event), "up_evt is full");
}

// --- Uplink
// ----------------------------------------------------------------------------------------

class UplinkTest : public testing::Test {
 protected:
  // DRBs 0 to 3 are of four UEs, 4 and 5 are of the same UE as 0.
  static constexpr size_t kDrbs = 6;

  explicit UplinkTest(const UplinkLimits& limits = {.packets = 100}) : uplink(n3, limits) {
    for (size_t place = 0; place < kDrbs; ++place) {
      const UeKey ue{UeIndex{static_cast<uint16_t>(place < 4 ? place : 0)}, 1};
      const auto session = static_cast<PduSessionId>(place < 4 ? 5 : place + 2);
      GSTACK_ASSERT(n3.add_tunnel(ue, session, tunnel_to_upf(1), 1));
      uplink.open(place, ue, session);
    }
  }
  void push(size_t place, BufferPtr sdu) {
    const rt::RtScope scope;
    uplink.push(place, static_cast<Qfi>(place + 1), std::move(sdu));
  }
  void push(size_t place, uint32_t number) { push(place, pool.buffer(be32(number), 100)); }
  void send() {
    const rt::RtScope scope;
    uplink.send_batch();
  }

  EventRing to_cp;
  FakeN3 n3{to_cp.events};
  Pool pool{2304, 2000}, large{9344, 100}, transport{16'384, 400};
  Uplink uplink;
};

TEST_F(UplinkTest, DrbsTakeTurnsAndKeepTheirOrder) {
  for (uint32_t i = 0; i < 50; ++i) {
    push(0, i);
  }
  push(2, 0);
  for (uint32_t i = 0; i < 9; ++i) {
    push(3, i);
  }
  send();
  EXPECT_EQ(n3.batches, (std::vector<size_t>{32}));
  // Eight of 0, the one of 2, eight of 3, then the same again
  std::vector<uint32_t> origins;
  std::map<uint32_t, uint32_t> next;
  for (const FakeN3::Sent& sent : n3.sent) {
    const auto place = static_cast<uint32_t>(sent.ue.index);
    EXPECT_EQ(sent.qfi, place + 1);
    EXPECT_EQ(sent.sdu, be32(next[place]++));
    if (origins.empty() || origins.back() != place) {
      origins.push_back(place);
    }
  }
  EXPECT_EQ(origins, (std::vector<uint32_t>{0, 2, 3, 0, 3, 0}));
  EXPECT_EQ(next[3], 9U);
  while (!uplink.waiting().empty()) {
    send();
  }
  EXPECT_EQ(n3.sent.size(), 60U);
  EXPECT_EQ(pool.drain().size(), 2000U);
}

TEST_F(UplinkTest, SendsOthersFirstWhenTheStoreIsFull) {
  for (uint32_t i = 0; i < 101; ++i) {
    push(1, i);
  }
  EXPECT_EQ(n3.batches, (std::vector<size_t>{32}));
  while (!uplink.waiting().empty()) {
    send();
  }
  ASSERT_EQ(n3.sent.size(), 101U);
  for (uint32_t i = 0; i < 101; ++i) {
    EXPECT_EQ(n3.sent[i].sdu, be32(i));
  }
}

TEST_F(UplinkTest, SendsThePacketsOfOneDrbAlone) {
  for (uint32_t i = 0; i < 40; ++i) {
    push(0, i);
    push(1, i);
  }
  const rt::RtScope scope;
  uplink.send_batch_of(1);
  uplink.send_batch_of(1);
  const rt::RtExemption exempt;
  EXPECT_EQ(n3.batches, (std::vector<size_t>{32, 8}));
  for (const FakeN3::Sent& sent : n3.sent) {
    EXPECT_EQ(sent.ue.index, UeIndex{1});
  }
  EXPECT_FALSE(uplink.waiting().contains(1));
  EXPECT_TRUE(uplink.waiting().contains(0));
}

// --- The limits of ran-protocols.md 9.3

class UplinkLimitsTest : public UplinkTest {
 protected:
  UplinkLimitsTest() : UplinkTest(UplinkLimits{}) {}

  // `count` packets in one block
  void push_block(size_t place, uint32_t count = 3) {
    const BufferPtr block = (*transport).try_acquire();
    GSTACK_ASSERT(block);
    for (uint32_t i = 0; i < count; ++i) {
      push(place, BufferPtr::adopt(BufferView(block, 16 * i, 16).share()));
    }
  }
  size_t blocks_held() { return 400 - transport.drain().size(); }
  uint64_t dropped() const { return counter.value() - before; }

  metrics::Counter& counter = metrics::counter("up_dropped", "n3_queue");
  const uint64_t before = counter.value();
};

TEST_F(UplinkLimitsTest, OneUeGetsHalfOfTheBlocks) {
  for (int i = 0; i < 60; ++i) {
    push_block(0);
  }
  EXPECT_EQ(blocks_held(), 40U);
  EXPECT_EQ(dropped(), 60U);  // the packets of 20 blocks
  // So another one gets something, although this one was first.
  for (int i = 0; i < 60; ++i) {
    push_block(1);
  }
  EXPECT_EQ(blocks_held(), 60U);
}

TEST_F(UplinkLimitsTest, UesThatFillTheQueueTogetherGetTheSame) {
  for (int i = 0; i < 60; ++i) {
    for (size_t place = 0; place < 4; ++place) {
      push_block(place);
    }
  }
  EXPECT_EQ(blocks_held(), 64U);  // 80 / (4 + 1) = 16 each
  std::map<UeIndex, size_t> packets;
  while (!uplink.waiting().empty()) {
    send();
  }
  for (const FakeN3::Sent& sent : n3.sent) {
    ++packets[sent.ue.index];
  }
  for (const auto& [ue, count] : packets) {
    EXPECT_EQ(count, 48U);
  }
  EXPECT_EQ(blocks_held(), 0U);
}

// The call of a UE that sends too much on another DRB
TEST_F(UplinkLimitsTest, AUeGetsOneBlockBeyondTheLimitsForADrbWithAnEmptyQueue) {
  for (int i = 0; i < 60; ++i) {
    push_block(0);
  }
  const uint64_t so_far = dropped();
  push_block(4);
  EXPECT_EQ(dropped(), so_far);
  push_block(4);  // now something waits
  EXPECT_EQ(dropped(), so_far + 3);
  push_block(5);  // nothing waits, but the UE has its block
  EXPECT_EQ(dropped(), so_far + 6);
  EXPECT_EQ(blocks_held(), 41U);
  uplink.send_batch_of(4);
  push_block(5);
  EXPECT_EQ(dropped(), so_far + 6);
  push_block(4);
  EXPECT_EQ(dropped(), so_far + 9);
  EXPECT_EQ(blocks_held(), 41U);
}

TEST_F(UplinkLimitsTest, EveryKindOfBlockHasItsOwnNumber) {
  for (uint32_t i = 0; i < 1000; ++i) {
    push(0, i);
  }
  for (uint32_t i = 0; i < 90; ++i) {
    push(0, large.buffer(be32(i)));
  }
  for (int i = 0; i < 60; ++i) {
    push_block(0);
  }
  EXPECT_EQ(pool.drain().size(), 2000U - 256);
  EXPECT_EQ(large.drain().size(), 100U - 16);
  EXPECT_EQ(blocks_held(), 40U);
}

TEST_F(UplinkLimitsTest, SendsAtTheRateAndSavesUpAPause) {
  const auto send_all = [&] {
    const size_t before_all = n3.sent.size();
    while (uplink.may_send()) {
      for (uint32_t i = 0; i < 32; ++i) {
        push(0, i);
      }
      send();
    }
    return n3.sent.size() - before_all;
  };
  uint64_t now = 77'000'000;
  uplink.refill(now);
  EXPECT_EQ(send_all(), 1024U);
  EXPECT_EQ(uplink.may_send_at_us(), now + 1);
  // 112 in 1 ms, whole batches: what is too much is missing the next time.
  size_t packets = 0;
  for (int ms = 0; ms < 1000; ++ms) {
    uplink.refill(now += 1000);
    packets += send_all();
    EXPECT_GT(uplink.may_send_at_us(), now);
    EXPECT_LE(uplink.may_send_at_us(), now + 286);  // 32 / 112 ms
  }
  EXPECT_NEAR(static_cast<double>(packets), 112'000, 32);
  uplink.refill(uplink.may_send_at_us() - 1);
  EXPECT_FALSE(uplink.may_send());
  uplink.refill(uplink.may_send_at_us());
  EXPECT_TRUE(uplink.may_send());
}

// A tunnel that has to go, or a full store: the others do not have to wait for it afterwards.
TEST_F(UplinkLimitsTest, WhatWentBeforeItsTimeDelaysTheOthersByOneBatch) {
  for (uint32_t i = 0; i < 256; ++i) {
    push(0, i);
  }
  const uint64_t now = 77'000'000;
  while (!uplink.waiting().empty()) {
    uplink.send_batch_of(0);
  }
  EXPECT_FALSE(uplink.may_send());
  uplink.refill(0);
  EXPECT_LE(uplink.may_send_at_us(), 286U);
  uplink.refill(now);
  EXPECT_TRUE(uplink.may_send());
}

// Against a count of what is in the queues, taken anew for every decision
class UplinkModel : public testing::TestWithParam<UplinkLimits> {
 protected:
  static constexpr size_t kUes = 4, kDrbs = 12, kKinds = 3;
  struct Waiting {
    size_t block;  // its number, from 1 on
    size_t kind;
    bool extra;  // beyond the limits
  };

  // ue: kUes stands for all.
  size_t blocks(size_t ue, size_t kind) const {
    size_t count = 0;
    for (size_t place = 0; place < kDrbs; ++place) {
      size_t last = 0;
      for (const Waiting& packet : queues[place]) {
        if ((ue == kUes || place % kUes == ue) && packet.kind == kind && packet.block != last) {
          ++count;
        }
        last = packet.block;
      }
    }
    return count;
  }
  bool has_extra(size_t ue) const {
    for (size_t place = ue; place < kDrbs; place += kUes) {
      for (const Waiting& packet : queues[place]) {
        if (packet.extra) {
          return true;
        }
      }
    }
    return false;
  }
  // false: it is refused.
  bool push(size_t place, size_t block, size_t kind) {
    const UplinkLimits& limits = GetParam();
    const std::array<size_t, kKinds> most{limits.transport_blocks, limits.small_blocks,
                                          limits.large_blocks};
    std::deque<Waiting>& queue = queues[place];
    Waiting packet{.block = block, .kind = kind, .extra = false};
    if (!queue.empty() && queue.back().block == block) {
      packet.extra = queue.back().extra;
    } else if (const size_t left = most[kind] - std::min(most[kind], blocks(kUes, kind));
               blocks(place % kUes, kind) >= left) {
      if (!queue.empty() || has_extra(place % kUes)) {
        return false;
      }
      packet.extra = true;
    }
    queue.push_back(packet);
    return true;
  }

  std::array<std::deque<Waiting>, kDrbs> queues;
};

TEST_P(UplinkModel, CountsLikeAModel) {
  EventRing to_cp;
  FakeN3 n3(to_cp.events);
  Pool transport(16'384, 200), small(2304, 1000), large(9344, 100);
  const std::array<Pool*, kKinds> pools{&transport, &small, &large};
  Uplink uplink(n3, GetParam());
  for (size_t place = 0; place < kDrbs; ++place) {
    const UeKey ue{UeIndex{static_cast<uint16_t>(place % kUes)}, 1};
    const auto session = static_cast<PduSessionId>(1 + place / kUes);
    ASSERT_TRUE(n3.add_tunnel(ue, session, tunnel_to_upf(1), 1));
    uplink.open(place, ue, session);
  }
  metrics::Counter& counter = metrics::counter("up_dropped", "n3_queue");
  const uint64_t before = counter.value();
  const auto take_sent = [&] {
    for (const FakeN3::Sent& packet : n3.sent) {
      queues.at(packet.qfi).pop_front();
    }
    n3.sent.clear();
  };

  std::mt19937 random(3);
  size_t next_block = 0, refused = 0, most_transport = 0;
  for (int step = 0; step < 20'000; ++step) {
    const size_t place = random() % kDrbs;
    // Fills up, then nearly runs empty
    if (random() % (step / 1000 % 2 == 0 ? 50 : 4) == 0 && !uplink.waiting().empty()) {
      if (uplink.waiting().contains(place) && random() % 2 == 0) {
        uplink.send_batch_of(place);
      } else {
        uplink.send_batch();
      }
      take_sent();
      continue;
    }
    const size_t kind = random() % 4 != 0 ? 0 : 1 + random() % 2;
    const BufferPtr block = (**pools[kind]).try_acquire();
    ASSERT_TRUE(block);
    ++next_block;
    for (size_t i = random() % 4 + 1; i > 0; --i) {
      uplink.push(place, static_cast<Qfi>(place),
                  BufferPtr::adopt(BufferView(block, 0, 16).share()));
      take_sent();  // if the store was full, some have gone before the packet was looked at
      refused += push(place, next_block, kind) ? 0U : 1U;
      ASSERT_EQ(counter.value() - before, refused) << "step " << step;
      ASSERT_EQ(uplink.waiting().contains(place), !queues[place].empty()) << "step " << step;
    }
    most_transport = std::max(most_transport, blocks(kUes, 0));
  }
  EXPECT_GT(refused, 100U);
  EXPECT_LE(most_transport, GetParam().transport_blocks + kUes);
  while (!uplink.waiting().empty()) {
    uplink.send_batch();
  }
  EXPECT_EQ(transport.drain().size(), 200U);
}

INSTANTIATE_TEST_SUITE_P(
    Limits, UplinkModel,
    testing::Values(
        UplinkLimits{}, UplinkLimits{.transport_blocks = 12, .small_blocks = 20, .large_blocks = 6},
        // A store that is full now and then
        UplinkLimits{
            .transport_blocks = 12, .small_blocks = 20, .large_blocks = 6, .packets = 40}));

// All UEs fill all their DRBs, as fast as 2.7 lets them: 472 SDUs in one transport block, or 252 in
// each of two. Afterwards every UE has to get its half again, so nothing has been counted wrong.
class UplinkFlood : public testing::TestWithParam<size_t> {};

TEST_P(UplinkFlood, TheCountsAreRightAfterIt) {
  constexpr size_t kBlocks = 300, kHalf = 40;
  EventRing to_cp;
  FakeN3 n3(to_cp.events);
  Pool transport(16'384, kBlocks);
  Uplink uplink(n3, {.packets = GetParam()});
  for (size_t place = 0; place < kPlaces; ++place) {
    const UeKey ue{UeIndex{static_cast<uint16_t>(place % kMaxUe)}, 1};
    const auto session = static_cast<PduSessionId>(1 + place / kMaxUe);
    ASSERT_TRUE(n3.add_tunnel(ue, session, tunnel_to_upf(1), 1));
    uplink.open(place, ue, session);
  }
  const auto push_block = [&](size_t place, int packets) {
    const BufferPtr block = (*transport).try_acquire();
    GSTACK_ASSERT(block);
    for (int i = 0; i < packets; ++i) {
      uplink.push(place, 0, BufferPtr::adopt(BufferView(block, 0, 16).share()));
    }
  };
  const auto held = [&] { return kBlocks - transport.drain().size(); };
  const auto send = [&] {
    uplink.send_batch();
    n3.sent.clear();
  };

  std::mt19937 random(1);
  std::array<size_t, kPlaces> order{};
  std::iota(order.begin(), order.end(), size_t{0});
  size_t next = 0, most = 0;
  uint64_t now_us = 1'000'000;
  for (int slot = 0; slot < 2000; ++slot) {
    const bool two = slot % 4 == 3;
    for (int block = 0; block < (two ? 2 : 1); ++block, ++next) {
      if (next % kPlaces == 0) {
        std::shuffle(order.begin(), order.end(), random);
      }
      push_block(order[next % kPlaces], two ? 252 : 472);
    }
    most = std::max(most, held());
    uplink.refill(now_us += 2500);
    while (uplink.may_send() && !uplink.waiting().empty()) {
      send();
    }
  }
  EXPECT_LE(most, 80U + kMaxUe);  // ran-protocols.md 9.3
  if (GetParam() == UplinkLimits{}.packets) {
    EXPECT_GT(most, 80U);
  }
  while (!uplink.waiting().empty()) {
    send();
  }
  for (size_t ue = 0; ue < kMaxUe; ++ue) {
    for (size_t i = 0; i < kHalf + 5; ++i) {
      push_block(ue, 1);
    }
    EXPECT_EQ(held(), kHalf) << "UE " << ue;
    while (!uplink.waiting().empty()) {
      send();
    }
  }
}

INSTANTIATE_TEST_SUITE_P(Store, UplinkFlood, testing::Values(3000, 65'536));

}  // namespace
}  // namespace gstack::ran::up
