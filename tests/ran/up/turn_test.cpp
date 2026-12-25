// How ran-up divides its time among the DRBs, and what it reports by itself.

#include <gtest/gtest.h>

#include <algorithm>
#include <functional>
#include <map>
#include <numeric>
#include <vector>

#include "common/metrics/metrics.h"
#include "tests/ran/up/support.h"

namespace gstack::ran {
namespace {

using namespace test;
using Command = UpCommand::Type;
using Event = UpEvent::Type;
using Entity = FakePdcp::Entity;

class Turn : public testing::Test {
 protected:
  // Every one with a DRB kDrb
  void set_up(const std::vector<UeKey>& ues, bool integrity = false) {
    for (const UeKey ue : ues) {
      loop.write(add_session(ue, kSession));
      loop.write(add_drb(ue, kSession, kDrb, 1, integrity));
    }
    loop.run();
  }
  // The DRB is worth a call of pump().
  void nudge(UeKey ue, DrbId drb = kDrb) {
    loop.write(
        RlcStatus{.type = RlcStatus::Type::TxFill, .bearer = Loop::bearer(ue, drb, 1), .value = 0});
  }
  RlcRxSdu ul(UeKey ue, uint16_t epoch = 1) {
    return {.bearer = Loop::bearer(ue, kDrb, epoch),
            .sdu = pool.buffer(Bytes{1}).release(),
            .barrier = false};
  }
  static UpCommand with(UpCommand add, uint64_t qfi_mask) {
    add.drb_config.sdap.qfi_mask = qfi_mask;
    return add;
  }
  void set_limit(UeKey ue, uint32_t kbps) {
    UpCommand limit = command(Command::SetUeLimits, ue);
    limit.integrity_max_kbps_dl = kbps;
    loop.write(limit);
    loop.run();
  }

  Pool pool{2304, 512};
  Loop loop;
};

constexpr UeKey kThirdUe{UeIndex{31}, 2};

// --- DL ------------------------------------------------------------------------------------------

TEST_F(Turn, DrbsPumpInTurnsAndNoneSendsMoreThanItsPart) {
  set_up({kUe, kOtherUe, kThirdUe});
  loop.pdcp.entity(kUe, kDrb).backlog = 100'000;
  loop.pdcp.entity(kOtherUe, kDrb).backlog = 20'000;
  loop.pdcp.entity(kThirdUe, kDrb).backlog = 100;
  nudge(kUe);
  nudge(kOtherUe);
  nudge(kThirdUe);
  loop.pdcp.pumped.clear();
  loop.run();
  const std::vector<std::pair<UeKey, DrbId>> expected{
      {kUe, kDrb}, {kOtherUe, kDrb}, {kThirdUe, kDrb}, {kUe, kDrb}, {kOtherUe, kDrb},
      {kUe, kDrb}, {kUe, kDrb},      {kUe, kDrb},      {kUe, kDrb}, {kUe, kDrb}};
  EXPECT_EQ(loop.pdcp.pumped, expected);
  for (const uint32_t budget : loop.pdcp.entity(kUe, kDrb).budgets) {
    EXPECT_GE(budget, 9007U);  // or a PDU with 9000 bytes would never go
    EXPECT_LE(budget, 20'000U);
  }
}

TEST_F(Turn, WaitsForRoomInTheRingWithoutTurningRound) {
  set_up({kUe});
  while (loop.rings->dl_sdu.try_push(RlcSdu{})) {
  }
  Entity& drb = loop.pdcp.entity(kUe, kDrb);
  drb.backlog = 5000;
  drb.budgets.clear();
  nudge(kUe);
  EXPECT_LE(loop.run(), 2U);
  EXPECT_EQ(drb.backlog, 5000U);
  RlcSdu sdu{};
  ASSERT_TRUE(loop.rings->dl_sdu.try_pop(sdu));
  loop.run();  // no message about this DRB is needed
  EXPECT_EQ(drb.backlog, 0U);
}

TEST_F(Turn, IntegrityProtectedDrbsOfAUeShareItsLimit) {
  set_up({kUe, kOtherUe}, true);
  loop.write(with(add_drb(kUe, kSession, 2, 2, true), 1U << 1));
  loop.write(with(add_drb(kUe, kSession, 3, 3, false), 1U << 2));
  loop.run();
  set_limit(kUe, 64);
  Entity& first = loop.pdcp.entity(kUe, kDrb);
  Entity& second = loop.pdcp.entity(kUe, 2);
  Entity& open = loop.pdcp.entity(kUe, 3);
  Entity& other = loop.pdcp.entity(kOtherUe, kDrb);
  for (Entity* drb : {&first, &second, &open, &other}) {
    drb->backlog = 1'000'000;
  }
  const auto sent = [&] { return 2'000'000 - first.backlog - second.backlog; };
  loop.advance_us(1000);
  EXPECT_EQ(sent(), 9007U);  // the bucket was full
  EXPECT_EQ(open.backlog, 0U);
  EXPECT_EQ(other.backlog, 0U);
  for (int ms = 0; ms < 10'000; ++ms) {
    loop.advance_us(1000);
  }
  // The rate, and at most one PDU of debt
  EXPECT_GE(sent(), 9007U + 80'000 - 16);
  EXPECT_LE(sent(), 2 * 9007U + 80'000);
  // Both get something.
  EXPECT_GT(1'000'000 - first.backlog, 10'000U);
  EXPECT_GT(1'000'000 - second.backlog, 10'000U);

  set_limit(kUe, 0);
  loop.advance_us(1000);
  EXPECT_EQ(sent(), 2'000'000U);
}

TEST_F(Turn, ALargePduGoesAtOnceAndTheNextOneWaitsForItsDebt) {
  set_up({kUe}, true);
  set_limit(kUe, 64);
  Entity& drb = loop.pdcp.entity(kUe, kDrb);
  drb.sdu_bytes = 9007;
  drb.backlog = 3 * size_t{9007};
  loop.advance_us(1000);
  EXPECT_EQ(drb.backlog, 2 * 9007U);  // the full bucket
  loop.advance_us(1000);
  EXPECT_EQ(drb.backlog, 9007U);  // 8 bytes were in it
  loop.advance_us(1'124'000);     // (9007 - 8) * 8 / 64 kb/s = 1.1249 s
  EXPECT_EQ(drb.backlog, 9007U);
  loop.advance_us(3000);
  EXPECT_EQ(drb.backlog, 0U);
}

// --- UL ------------------------------------------------------------------------------------------

// As PDCP does it: 256 SDUs in a call, until the run ends.
struct LongRun {
  explicit LongRun(uint32_t sdus) : end(sdus) {}
  void operator()(Entity& drb) {
    for (int i = 0; i < 256 && next < end; ++i, ++next) {
      drb.deliver(be32(next), next);
    }
  }
  uint32_t next = 0;
  uint32_t end;
};

TEST_F(Turn, ALongRunOfOneDrbDoesNotHoldUpTheMessagesOfTheOthers) {
  set_up({kUe, kOtherUe});
  metrics::Counter& dropped = metrics::counter("up_dropped", "n3_queue");
  const uint64_t dropped_before = dropped.value();
  constexpr uint32_t kRun = 22'000;
  LongRun run(kRun);
  Entity& drb = loop.pdcp.entity(kUe, kDrb);
  Entity& other = loop.pdcp.entity(kOtherUe, kDrb);
  drb.when_received = drb.when_ticked = [&run](Entity& entity) { run(entity); };
  other.when_received = [](Entity& entity) { entity.deliver({0xEE}, 0); };
  // The missing SDU, then 200 more of the same transport block, then one of the other UE
  for (int i = 0; i < 201; ++i) {
    loop.write(ul(kUe));
  }
  loop.write(ul(kOtherUe));
  loop.turn();
  EXPECT_EQ(other.received.size(), 1U);
  EXPECT_LE(run.next, 2 * 256U);
  EXPECT_LE(drb.received.size(), 1U);
  // The packet of the other UE is one of the first on N3.
  const auto place = std::find_if(loop.n3.sent.begin(), loop.n3.sent.end(),
                                  [](const FakeN3::Sent& sent) { return sent.ue == kOtherUe; });
  ASSERT_NE(place, loop.n3.sent.end());
  EXPECT_LT(place - loop.n3.sent.begin(), 32);

  // Every SDU has a block of its own here, and of these a UE may have 256 on the way to N3. The
  // rate lets 1024 packets go at once. The rest of the run is dropped, not kept
  // (ran-protocols.md 9.3).
  for (int ms = 0; ms < 100; ++ms) {
    loop.advance_us(1000);
  }
  EXPECT_EQ(drb.received.size(), 201U);
  EXPECT_EQ(run.next, kRun);
  EXPECT_EQ(loop.n3.sent.size() + dropped.value() - dropped_before, kRun + 1);
  EXPECT_GE(loop.n3.sent.size(), 1024U);
  std::vector<uint32_t> numbers;
  for (const FakeN3::Sent& sent : loop.n3.sent) {
    if (sent.ue == kUe) {
      ASSERT_EQ(sent.sdu.size(), 4U);
      numbers.push_back(uint32_t{sent.sdu[0]} << 24 | uint32_t{sent.sdu[1]} << 16 |
                        uint32_t{sent.sdu[2]} << 8 | sent.sdu[3]);
    }
  }
  EXPECT_TRUE(std::is_sorted(numbers.begin(), numbers.end(), std::less_equal<>()));
  ASSERT_GE(numbers.size(), 256U);
  EXPECT_EQ(numbers[255], 255U);  // the first ones are all there
  EXPECT_EQ(loop.pdcp.blocks.drain().size(), 40'000U);
  EXPECT_EQ(pool.drain().size(), 512U);
}

TEST_F(Turn, HeldMessagesKeepTheirOrderAcrossABarrier) {
  set_up({kUe});
  LongRun run(1000);
  Entity& drb = loop.pdcp.entity(kUe, kDrb);
  drb.when_received = drb.when_ticked = [&run](Entity& entity) { run(entity); };
  loop.write(reestablish(add_drb(kUe, kSession, kDrb, 1), 2));
  loop.write(ul(kUe, 1));
  loop.write(ul(kUe, 1));
  loop.barrier(kUe, kDrb, 2, true, true);
  loop.write(ul(kUe, 1));  // old
  loop.write(ul(kUe, 2));
  loop.run();
  std::vector<std::pair<uint16_t, bool>> seen;
  for (const RlcRxSdu& sdu : drb.received) {
    seen.emplace_back(sdu.bearer.epoch, sdu.barrier);
  }
  EXPECT_EQ(seen, (std::vector<std::pair<uint16_t, bool>>{
                      {1, false}, {1, false}, {2, true}, {2, false}}));
  EXPECT_EQ(loop.events(Event::Applied).size(), 1U);
  EXPECT_EQ(pool.drain().size(), 512U);
}

TEST_F(Turn, HeldMessagesOfADrbThatGoesAreDropped) {
  set_up({kUe});
  LongRun run(1000);
  Entity& drb = loop.pdcp.entity(kUe, kDrb);
  drb.when_received = drb.when_ticked = [&run](Entity& entity) { run(entity); };
  for (int i = 0; i < 10; ++i) {
    loop.write(ul(kUe));
  }
  loop.turn();
  loop.write(command(Command::RemoveUe, kUe));
  loop.run();
  EXPECT_TRUE(loop.pdcp.entities.empty());
  EXPECT_EQ(pool.drain().size(), 512U);
  EXPECT_FALSE(loop.n3.has_tunnel(kUe, kSession));
}

// With a clock that goes on during the work a turn ends before the work does.
class SlowTurn : public Turn {
 protected:
  // More than half of the share of one kind of work (ran_up.cpp)
  static constexpr uint64_t kSlowUs = 60;
  void work() {
    const rt::RtExemption exempt;
    loop.time.advance_us(kSlowUs);
  }
};

TEST_F(SlowTurn, ATunnelStaysUntilItsPacketsHaveLeft) {
  set_up({kUe, kOtherUe});
  loop.n3.when_sent = [this] { work(); };
  loop.pdcp.entity(kUe, kDrb).when_closed = [](Entity& entity) {
    for (uint32_t i = 0; i < 256; ++i) {
      entity.deliver(be32(i), i);
    }
  };
  loop.write(command(Command::RemoveUe, kUe));
  loop.pdcp.entity(kOtherUe, kDrb).deliver({0xEE}, 0);
  EXPECT_TRUE(loop.turn());
  EXPECT_LE(loop.n3.sent.size(), 64U);  // two batches
  EXPECT_TRUE(std::any_of(loop.n3.sent.begin(), loop.n3.sent.end(),
                          [](const FakeN3::Sent& sent) { return sent.ue == kOtherUe; }));
  EXPECT_FALSE(loop.pdcp.has(kUe, kDrb));
  EXPECT_TRUE(loop.n3.has_tunnel(kUe, kSession));
  loop.run();
  EXPECT_FALSE(loop.n3.has_tunnel(kUe, kSession));
  EXPECT_EQ(loop.n3.no_tunnel, 0U);
  EXPECT_EQ(loop.n3.sent.size(), 257U);
}

TEST_F(SlowTurn, HeldMessagesAreNotOvertakenByNewOnes) {
  set_up({kUe});
  LongRun run(300);
  Entity& drb = loop.pdcp.entity(kUe, kDrb);
  drb.when_ticked = [&run](Entity& entity) { run(entity); };
  drb.when_received = [&, this](Entity& entity) {
    run(entity);
    work();
  };
  uint8_t next = 1;  // the length tells the messages apart
  const auto write = [&](int count) {
    for (int i = 0; i < count; ++i) {
      loop.write(RlcRxSdu{.bearer = Loop::bearer(kUe, kDrb, 1),
                          .sdu = pool.buffer(Bytes(next++)).release(),
                          .barrier = false});
    }
  };
  write(20);
  while (loop.turn()) {
    if (next < 60) {
      write(1);
    }
  }
  std::vector<uint32_t> lengths, expected(next - 1U);
  for (const RlcRxSdu& sdu : drb.received) {
    lengths.push_back(sdu.sdu.len);
  }
  std::iota(expected.begin(), expected.end(), 1U);
  EXPECT_EQ(lengths, expected);
}

TEST_F(SlowTurn, EveryKindOfWorkHasItsPartOfATurn) {
  std::vector<UeKey> ues;
  for (uint16_t i = 0; i < 20; ++i) {
    ues.push_back({UeIndex{i}, 1});
  }
  set_up(ues);
  for (const UeKey ue : ues) {
    Entity& drb = loop.pdcp.entity(ue, kDrb);
    drb.when_ticked = drb.when_received = [this](Entity&) { work(); };
  }
  loop.n3.when_sent = [this] { work(); };
  for (int round = 0; round < 10; ++round) {
    for (const UeKey ue : ues) {
      loop.write(ul(ue));
      loop.pdcp.entity(ue, kDrb).deliver({1}, static_cast<uint32_t>(round));
      loop.n3.deliver(ue, kSession, kQfi, pool.buffer(Bytes{1}, 128));
    }
  }
  const uint64_t start = loop.time.now_us();
  EXPECT_TRUE(loop.turn());
  // Two of the messages, the timers of two DRBs and two batches: each share ends with the second
  EXPECT_LE(loop.time.now_us() - start, 6 * kSlowUs);
  for (const UeKey ue : ues) {  // or the timers alone would take more than all the time there is
    loop.pdcp.entity(ue, kDrb).when_ticked = nullptr;
  }
  loop.run();
  size_t messages = 0, sdus = 0;
  for (const UeKey ue : ues) {
    messages += loop.pdcp.entity(ue, kDrb).received.size();
    sdus += loop.pdcp.entity(ue, kDrb).dl.size();
  }
  EXPECT_EQ(messages, 200U);
  EXPECT_EQ(sdus, 200U);
  EXPECT_EQ(loop.n3.sent.size(), 200U);
}

// 0 from pump() does not mean that PDCP is done: after a barrier it may have to free keys first,
// and work_left() says so.
TEST_F(SlowTurn, GoesOnWhilePdcpPutsSendingOff) {
  set_up({kUe, kOtherUe});
  Entity& drb = loop.pdcp.entity(kUe, kDrb);
  Entity& other = loop.pdcp.entity(kOtherUe, kDrb);
  drb.put_off = 140;
  drb.when_put_off = [this](Entity&) { work(); };
  drb.backlog = 1000;
  loop.write(reestablish(add_drb(kUe, kSession, kDrb, 1), 2));
  loop.barrier(kUe, kDrb, 2, true, true);
  for (int i = 0; i < 20; ++i) {
    loop.n3.deliver(kOtherUe, kSession, kQfi, pool.buffer(Bytes{1}, 128));
    const uint64_t start = loop.time.now_us();
    EXPECT_TRUE(loop.turn());
    EXPECT_LE(loop.time.now_us() - start, 2 * kSlowUs);  // the others get their turn
    EXPECT_EQ(other.dl.size(), static_cast<size_t>(i) + 1);
    EXPECT_EQ(other.backlog, 0U);
  }
  loop.run();  // without a pause
  EXPECT_EQ(drb.put_off, 0U);
  EXPECT_EQ(drb.backlog, 0U);
}

// The same with the buffers of what RLC has delivered, and with a clock that stands still
TEST_F(Turn, GoesOnWhilePdcpGivesBuffersBack) {
  set_up({kUe});
  Entity& drb = loop.pdcp.entity(kUe, kDrb);
  drb.put_off = 7;
  drb.when_put_off = [](Entity&) {};
  drb.backlog = 1000;
  loop.write(RlcStatus{
      .type = RlcStatus::Type::Delivered, .bearer = Loop::bearer(kUe, kDrb, 1), .value = 5});
  loop.run();
  EXPECT_EQ(drb.backlog, 0U);
  // Then 0 counts at once.
  drb.budgets.clear();
  nudge(kUe);
  loop.run();
  EXPECT_EQ(drb.budgets.size(), 1U);
}

TEST_F(Turn, SmallStoresOnlyMakeItSlower) {
  Loop small({.uplink = {.small_blocks = 10'000, .packets = 64}, .held_messages = 4});
  small.write(add_session(kUe, kSession));
  small.write(add_drb(kUe, kSession, kDrb, 1));
  small.run();
  LongRun run(2000);
  Entity& drb = small.pdcp.entity(kUe, kDrb);
  drb.when_received = drb.when_ticked = [&run](Entity& entity) { run(entity); };
  for (int i = 0; i < 100; ++i) {
    small.write(ul(kUe));
  }
  small.run();
  small.advance_us(1000);
  EXPECT_EQ(drb.received.size(), 100U);
  EXPECT_EQ(small.n3.sent.size(), 2000U);
}

// --- Timers --------------------------------------------------------------------------------------

TEST_F(Turn, EveryDrbHasItsTimersInTime) {
  std::vector<UeKey> ues;
  for (uint16_t i = 0; i < kMaxUe; ++i) {
    ues.push_back({UeIndex{i}, 1});
  }
  set_up({ues.begin(), ues.begin() + 2});
  const auto longest_gap_us = [&] {
    uint64_t longest = 0;
    for (const auto& entity : loop.pdcp.entities) {
      entity->ticks.clear();
    }
    const uint64_t start = loop.time.now_us();
    for (int i = 0; i < 400; ++i) {
      loop.advance_us(100);
    }
    for (const auto& entity : loop.pdcp.entities) {
      uint64_t last = start;
      entity->ticks.push_back(loop.time.now_us());
      for (const uint64_t tick : entity->ticks) {
        longest = std::max(longest, tick - last);
        last = tick;
      }
    }
    return longest;
  };
  EXPECT_LE(longest_gap_us(), 1100U);
  for (const UeKey ue : ues) {
    for (DrbId drb = 2; drb <= kMaxDrb; ++drb) {
      if (ue.index >= UeIndex{2}) {
        loop.write(add_session(ue, drb));
        loop.write(add_drb(ue, drb, drb, 1));
      }
    }
    loop.run();
  }
  EXPECT_EQ(loop.pdcp.entities.size(), 452U);
  EXPECT_LE(longest_gap_us(), 8100U);
}

TEST_F(Turn, SupervisesThePathsOnceASecond) {
  loop.run();
  loop.n3.ticks.clear();
  for (int i = 0; i < 50; ++i) {
    loop.advance_us(100'000);
  }
  EXPECT_EQ(loop.n3.ticks.size(), 5U);
}

// --- Events --------------------------------------------------------------------------------------

TEST_F(Turn, TellsEverySecondHowLongAUeWasSilent) {
  set_up({kUe, kOtherUe});
  const auto idle_ms = [&] {
    loop.events();
    loop.advance_us(1'000'000);
    std::map<uint16_t, uint32_t> idle;
    for (const UpEvent& event : loop.events(Event::Activity)) {
      const bool first = idle.emplace(event.ue.generation, event.activity.idle_ms).second;
      EXPECT_TRUE(first) << "twice in a second";
    }
    EXPECT_EQ(idle.size(), 2U);
    return idle[kUe.generation];
  };
  const uint32_t before = idle_ms();
  EXPECT_EQ(idle_ms(), before + 1000);

  loop.n3.deliver(kUe, kSession, kQfi, pool.buffer(Bytes{1}, 128));  // DL
  loop.run();
  EXPECT_EQ(idle_ms(), 1000U);
  loop.time.advance_us(1000);
  loop.pdcp.entity(kUe, kDrb).deliver({1}, 0);  // UL
  loop.advance_us(0);
  EXPECT_LE(idle_ms(), 1001U);
  // A DRB that goes takes nothing of it along.
  loop.write(command(Command::RemoveDrb, kUe, kSession, kDrb));
  loop.run();
  EXPECT_LE(idle_ms(), 2001U);
}

// For the DRX of a call (2.11)
TEST_F(Turn, TellsEverySecondWhichDrbsHadData) {
  set_up({kUe, kOtherUe});
  constexpr DrbId kSecond = 7;
  UpCommand add = add_drb(kUe, kSession, kSecond, 1);
  add.drb_config.sdap.qfi_mask = uint64_t{1} << 5;
  loop.write(add);
  loop.run();
  const auto active_drbs = [&] {
    loop.events();
    loop.advance_us(1'000'000);
    uint32_t drbs = 0;
    for (const UpEvent& event : loop.events(Event::Activity)) {
      if (event.ue == kUe) {
        drbs = event.activity.active_drbs;
      } else {
        EXPECT_EQ(event.activity.active_drbs & ~(1U << kDrb), 0U);
      }
    }
    return drbs;
  };
  active_drbs();  // with the setup in it
  EXPECT_EQ(active_drbs(), 0U);
  loop.n3.deliver(kUe, kSession, kQfi, pool.buffer(Bytes{1}, 128));  // DL
  loop.run();
  EXPECT_EQ(active_drbs(), 1U << kDrb);
  EXPECT_EQ(active_drbs(), 0U);
  loop.time.advance_us(1000);
  loop.pdcp.entity(kUe, kSecond).deliver({1}, 0, 5);  // UL
  loop.n3.deliver(kOtherUe, kSession, kQfi, pool.buffer(Bytes{1}, 128));
  loop.run();
  EXPECT_EQ(active_drbs(), 1U << kSecond);
  EXPECT_EQ(active_drbs(), 0U);
}

TEST_F(Turn, ReportsAnIntegrityFailureOfADrbOnceASecond) {
  set_up({kUe, kOtherUe});
  Entity& drb = loop.pdcp.entity(kUe, kDrb);
  uint32_t count = 0;
  for (int ms = 0; ms < 2500; ++ms) {
    for (int i = 0; i < 10; ++i) {
      drb.sink.on_drb_integrity_failure(drb.bearer, count++);
    }
    if (ms == 100) {
      loop.pdcp.entity(kOtherUe, kDrb).sink.on_drb_integrity_failure(drb.bearer, 77);
    }
    loop.advance_us(1000);
  }
  std::vector<std::pair<uint16_t, uint32_t>> reported;
  for (const UpEvent& event : loop.events(Event::IntegrityFailure)) {
    EXPECT_EQ(event.session, kSession);
    EXPECT_EQ(event.drb, kDrb);
    reported.emplace_back(event.ue.generation, event.count);
  }
  EXPECT_EQ(reported, (std::vector<std::pair<uint16_t, uint32_t>>{{kUe.generation, 0},
                                                                  {kOtherUe.generation, 77},
                                                                  {kUe.generation, 10'000},
                                                                  {kUe.generation, 20'000}}));
}

TEST_F(Turn, PassesTheCountThresholdOn) {
  set_up({kUe});
  Entity& drb = loop.pdcp.entity(kUe, kDrb);
  drb.sink.on_count_threshold(drb.bearer, 0xFFF00000);
  const std::vector<UpEvent> events = loop.events(Event::CountThreshold);
  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events[0].ue, kUe);
  EXPECT_EQ(events[0].session, kSession);
  EXPECT_EQ(events[0].drb, kDrb);
  EXPECT_EQ(events[0].count, 0xFFF00000);
}

TEST_F(Turn, ReportsTheUlErrorRateOfAGbrDrb) {
  loop.write(add_session(kUe, kSession));
  UpCommand voice = add_drb(kUe, kSession, kDrb, 1);
  voice.drb_config.pdcp.rlc_am = false;
  voice.drb_config.ul_per = {.scalar = 1, .exponent = 2, .averaging_ms = 2000};
  loop.write(voice);
  loop.run();
  Entity& drb = loop.pdcp.entity(kUe, kDrb);
  uint32_t count = 0;
  std::vector<std::pair<int, bool>> events;  // second, fulfilled
  auto second = [&, n = 0](int lost) mutable {
    ++n;
    for (int i = 0; i < 50; ++i) {
      if (i == 0 || i > lost) {
        drb.deliver({1}, count);
      }
      ++count;
      loop.advance_us(20'000);
    }
    for (const UpEvent& event : loop.events()) {
      if (event.type == Event::UlPerNotFulfilled || event.type == Event::UlPerFulfilled) {
        EXPECT_EQ(event.drb, kDrb);
        events.emplace_back(n, event.type == Event::UlPerFulfilled);
      }
    }
  };
  for (const int lost : {0, 0, 0, 5, 5, 0, 0, 0, 0, 0, 0, 0, 0}) {
    second(lost);
  }
  ASSERT_EQ(events.size(), 2U);
  EXPECT_FALSE(events[0].second);
  EXPECT_TRUE(events[1].second);
  EXPECT_GE(events[0].first, 4);
  EXPECT_LE(events[0].first, 6);
  EXPECT_GE(events[1].first, events[0].first + 4);
  EXPECT_LE(events[1].first, events[0].first + 6);
}

TEST_F(Turn, WakesRanCpOnlyIfThereIsNews) {
  set_up({kUe});
  uint32_t seen = loop.ran_cp->prepare();
  loop.run();
  EXPECT_EQ(loop.ran_cp->prepare(), seen);
  loop.advance_us(1'000'000);
  EXPECT_NE(loop.ran_cp->prepare(), seen);
}

}  // namespace
}  // namespace gstack::ran
