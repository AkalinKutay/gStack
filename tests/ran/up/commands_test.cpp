// What ran-up does with the commands of ran-cp, and which messages it takes (ran-protocols.md 5,
// 9.5, 10.3).

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "common/rt/guard.h"
#include "tests/common/rt_guard/require.h"
#include "tests/ran/up/support.h"

namespace gstack::ran {
namespace {

GSTACK_REQUIRE_RT_GUARD();

using namespace test;
using Command = UpCommand::Type;
using Event = UpEvent::Type;
using Entity = FakePdcp::Entity;

class Commands : public testing::Test {
 protected:
  void send_dl(UeKey ue, PduSessionId session, Qfi qfi, const Bytes& sdu) {
    loop.n3.deliver(ue, session, qfi, pool.buffer(sdu, 128));
  }
  RlcRxSdu ul(UeKey ue, DrbId drb, uint16_t epoch) {
    return {.bearer = Loop::bearer(ue, drb, epoch),
            .sdu = pool.buffer(Bytes{1, 2, 3}).release(),
            .barrier = false};
  }
  static RlcStatus status(UeKey ue, DrbId drb, uint16_t epoch) {
    return {.type = RlcStatus::Type::TxFill, .bearer = Loop::bearer(ue, drb, epoch), .value = 100};
  }
  void set_up(UeKey ue = kUe, bool integrity = false) {
    loop.write(add_session(ue, kSession));
    loop.write(add_drb(ue, kSession, kDrb, 1, integrity));
    loop.run();
  }
  // The DRB with another set of flows
  static UpCommand with_flows(UpCommand add, uint64_t qfi_mask, bool default_drb) {
    add.drb_config.sdap.qfi_mask = qfi_mask;
    add.drb_config.sdap.default_drb = default_drb;
    return add;
  }

  Pool pool{2304, 64};
  Loop loop;
};

// --- PDU sessions and DRBs
// -------------------------------------------------------------------------

TEST_F(Commands, DataFlowsBothWaysOnceSessionAndDrbAreThere) {
  set_up();
  send_dl(kUe, kSession, kQfi, {1, 2, 3});
  loop.time.advance_us(500);
  loop.run();
  Entity& drb = loop.pdcp.entity(kUe, kDrb);
  EXPECT_EQ(drb.bearer.epoch, 1);
  EXPECT_EQ(drb.dl, (std::vector<Bytes>{{1, 2, 3}}));
  EXPECT_EQ(drb.arrivals, (std::vector<uint32_t>{1'000'500}));
  EXPECT_EQ(drb.backlog, 0U);  // pumped

  drb.when_received = [](Entity& entity) { entity.deliver({7, 8}, 0); };
  loop.write(ul(kUe, kDrb, 1));
  loop.run();
  ASSERT_EQ(loop.n3.sent.size(), 1U);
  EXPECT_EQ(loop.n3.sent[0].ue, kUe);
  EXPECT_EQ(loop.n3.sent[0].session, kSession);
  EXPECT_EQ(loop.n3.sent[0].qfi, kQfi);
  EXPECT_EQ(loop.n3.sent[0].sdu, (Bytes{7, 8}));
}

TEST_F(Commands, PassesTheConfigurationToPdcp) {
  UpCommand add = add_drb(kUe, kSession, kDrb, 4, true);
  loop.write(add_session(kUe, kSession));
  loop.write(add);
  loop.run();
  Entity& drb = loop.pdcp.entity(kUe, kDrb);
  EXPECT_EQ(drb.config.t_reordering_ms, 80);
  EXPECT_TRUE(drb.config.sdap_ul_header);
  ASSERT_EQ(drb.tx_keys.size(), 1U);
  EXPECT_EQ(drb.tx_keys[0].k_enc, add.drb_config.sec.k_enc);
  EXPECT_EQ(drb.tx_keys[0].k_int, add.drb_config.sec.k_int);

  add.type = Command::ModifyDrb;
  add.drb_config.pdcp.t_reordering_ms = 40;
  add.drb_config.sdap.qfi_mask = 1U << 3;
  loop.write(add);
  loop.run();
  EXPECT_EQ(drb.config.t_reordering_ms, 40);
  EXPECT_EQ(drb.rx_config.t_reordering_ms, 40);
  send_dl(kUe, kSession, kQfi, {1});
  send_dl(kUe, kSession, 3, {2});
  loop.run();
  EXPECT_EQ(drb.dl, (std::vector<Bytes>{{2}}));
}

TEST_F(Commands, DropsDlDataWithoutADrb) {
  metrics::Counter& dropped = metrics::counter("up_dropped", "no_drb");
  const uint64_t before = dropped.value();
  loop.write(add_session(kUe, kSession));
  loop.run();
  send_dl(kUe, kSession, kQfi, {1});  // no DRB yet
  loop.run();
  EXPECT_EQ(dropped.value() - before, 1U);
  loop.write(add_drb(kUe, kSession, kDrb, 1));
  loop.run();
  send_dl(kUe, kSession, 5, {1});  // not a flow of this DRB, and there is no default one
  loop.run();
  EXPECT_EQ(dropped.value() - before, 2U);
  EXPECT_TRUE(loop.pdcp.entity(kUe, kDrb).dl.empty());
  EXPECT_EQ(pool.drain().size(), 64U);
}

TEST_F(Commands, ModifySessionChangesTheTunnel) {
  set_up();
  UpCommand modify = add_session(kUe, kSession, 0x2000);
  modify.type = Command::ModifySession;
  Entity& drb = loop.pdcp.entity(kUe, kDrb);
  drb.deliver({1}, 0);
  loop.run();
  drb.deliver({2}, 1);  // on its way when the command comes
  loop.write(modify);
  loop.run();
  ASSERT_EQ(loop.n3.sent.size(), 2U);
  EXPECT_EQ(loop.n3.sent[0].teid, 0x1000U);
  EXPECT_EQ(loop.n3.sent[1].teid, 0x2000U);
  EXPECT_EQ(loop.n3.no_tunnel, 0U);
}

TEST_F(Commands, ATunnelThatN3RefusesIsReportedUntilTheSessionIsGone) {
  UpCommand add = add_session(kUe, kSession);
  add.tunnel.ul.peer = ip(kUpf6);
  loop.write(add);
  loop.run();
  const auto refused = [&] {
    const std::vector<UpEvent> events = loop.events(Event::GtpErrorIndication);
    for (const UpEvent& event : events) {
      EXPECT_EQ(event.ue, kUe);
      EXPECT_EQ(event.session, kSession);
    }
    return events.size();
  };
  EXPECT_GE(refused(), 1U);
  loop.advance_us(1'000'000);
  EXPECT_EQ(refused(), 1U);
  loop.advance_us(1'000'000);
  EXPECT_EQ(refused(), 1U);

  UpCommand modify = add_session(kUe, kSession);
  modify.type = Command::ModifySession;
  loop.write(modify);
  loop.run();
  EXPECT_TRUE(loop.n3.has_tunnel(kUe, kSession));
  loop.advance_us(1'000'000);
  EXPECT_EQ(refused(), 0U);

  modify.tunnel.ul.peer = ip(kUpf6);
  loop.write(modify);
  loop.write(command(Command::RemoveSession, kUe, kSession));
  loop.run();
  EXPECT_EQ(refused(), 1U);
  loop.advance_us(1'000'000);
  EXPECT_EQ(refused(), 0U);
}

// TS 38.323 V17.5.0 5.1.3: what waits for a missing SDU is delivered when the DRB is released.
TEST_F(Commands, WhatPdcpReleasesAtTheEndStillGoesToTheUpf) {
  set_up();
  loop.pdcp.entity(kUe, kDrb).when_closed = [](Entity& entity) {
    for (uint32_t i = 0; i < 100; ++i) {
      entity.deliver(be32(i), i);
    }
  };
  UpCommand remove = command(Command::RemoveDrb, kUe, kSession, kDrb);
  remove.epoch = 2;
  loop.write(remove);
  loop.write(command(Command::RemoveSession, kUe, kSession));
  loop.run();
  EXPECT_FALSE(loop.pdcp.has(kUe, kDrb));
  EXPECT_FALSE(loop.n3.has_tunnel(kUe, kSession));
  EXPECT_EQ(loop.n3.no_tunnel, 0U);
  ASSERT_EQ(loop.n3.sent.size(), 100U);
  for (uint32_t i = 0; i < 100; ++i) {
    EXPECT_EQ(loop.n3.sent[i].sdu, be32(i));
  }
}

TEST_F(Commands, ANewUeMayTakeTheIndexInTheSameTurn) {
  set_up();
  loop.pdcp.entity(kUe, kDrb).when_closed = [](Entity& entity) {
    for (uint32_t i = 0; i < 100; ++i) {
      entity.deliver(be32(i), i);
    }
  };
  const UeKey next{kUe.index, static_cast<uint16_t>(kUe.generation + 1)};
  loop.write(command(Command::RemoveUe, kUe));
  loop.write(add_session(next, kSession, 0x3000));
  loop.write(add_drb(next, kSession, kDrb, 1));
  loop.write(ul(kUe, kDrb, 1));  // late
  loop.write(status(kUe, kDrb, 1));
  send_dl(kUe, kSession, kQfi, {9});
  send_dl(next, kSession, kQfi, {1});
  loop.run();
  ASSERT_EQ(loop.n3.sent.size(), 100U);
  for (const FakeN3::Sent& sent : loop.n3.sent) {
    EXPECT_EQ(sent.ue, kUe);
    EXPECT_EQ(sent.teid, 0x1000U);
  }
  EXPECT_FALSE(loop.pdcp.has(kUe, kDrb));
  EXPECT_FALSE(loop.n3.has_tunnel(kUe, kSession));
  ASSERT_TRUE(loop.n3.has_tunnel(next, kSession));
  Entity& drb = loop.pdcp.entity(next, kDrb);
  EXPECT_TRUE(drb.received.empty());
  EXPECT_TRUE(drb.statuses.empty());
  EXPECT_EQ(drb.dl, (std::vector<Bytes>{{1}}));
  EXPECT_EQ(pool.drain().size(), 64U);
}

TEST_F(Commands, RemoveUeEndsAllItHas) {
  set_up(kOtherUe);
  uint16_t epoch = 0;
  for (PduSessionId session = 1; session <= 4; ++session) {
    loop.write(add_session(kUe, session));
    for (DrbId i = 0; i < 4; ++i) {
      const auto drb = static_cast<DrbId>((session - 1) * 4 + i + 1);
      loop.write(with_flows(add_drb(kUe, session, drb, ++epoch), uint64_t{1} << i, i == 0));
    }
  }
  loop.run();
  EXPECT_EQ(loop.pdcp.entities.size(), 17U);
  loop.write(command(Command::RemoveUe, kUe));
  loop.write(command(Command::RemoveUe, {UeIndex{20}, 1}));  // it never had a PDU session
  loop.run();
  EXPECT_EQ(loop.pdcp.entities.size(), 1U);
  EXPECT_TRUE(loop.pdcp.has(kOtherUe, kDrb));
  for (PduSessionId session = 1; session <= 4; ++session) {
    EXPECT_FALSE(loop.n3.has_tunnel(kUe, session));
  }
  EXPECT_TRUE(loop.n3.has_tunnel(kOtherUe, kSession));
}

// All that the gNB can have, released and set up again while packets of the last DRBs still wait
TEST_F(Commands, EveryUeMayHave16DrbsAndGiveThemBack) {
  // The last packets of all DRBs come together, and none may be missing here.
  Loop roomy({.uplink = {.small_blocks = 1024}});
  const auto add_all = [&](uint16_t generation) {
    for (uint16_t index = 0; index < kMaxUe; ++index) {
      const UeKey ue{UeIndex{index}, generation};
      for (uint8_t i = 1; i <= kMaxDrb; ++i) {
        roomy.write(add_session(ue, i));
        roomy.write(add_drb(ue, i, i, i));
      }
      roomy.turn();
    }
  };
  add_all(1);
  EXPECT_EQ(roomy.pdcp.entities.size(), 512U);
  for (const auto& entity : roomy.pdcp.entities) {
    entity->when_closed = [](Entity& closed) { closed.deliver({1}, 0); };
  }
  for (uint16_t index = 0; index < kMaxUe; ++index) {
    roomy.write(command(Command::RemoveUe, {UeIndex{index}, 1}));
  }
  roomy.n3.max_tunnels = 512;
  add_all(2);
  roomy.run();
  EXPECT_EQ(roomy.pdcp.entities.size(), 512U);
  EXPECT_EQ(roomy.n3.sent.size(), 512U);
  EXPECT_EQ(roomy.n3.no_tunnel, 0U);
  EXPECT_TRUE(roomy.events(Event::GtpErrorIndication).empty());
}

// N3 has no tunnel left, but one of them only waits for the last packets of its session.
TEST_F(Commands, ASessionGetsTheTunnelOfOneThatIsGoing) {
  loop.n3.max_tunnels = 2;
  set_up();
  set_up(kOtherUe);
  loop.pdcp.entity(kUe, kDrb).when_closed = [](Entity& entity) {
    for (uint32_t i = 0; i < 100; ++i) {
      entity.deliver(be32(i), i);
    }
  };
  loop.pdcp.entity(kOtherUe, kDrb).deliver({0xEE}, 0);
  constexpr UeKey kThird{UeIndex{9}, 1};
  loop.write(command(Command::RemoveUe, kUe));
  loop.write(add_session(kThird, kSession));
  loop.run();
  EXPECT_TRUE(loop.n3.has_tunnel(kThird, kSession));
  EXPECT_FALSE(loop.n3.has_tunnel(kUe, kSession));
  EXPECT_TRUE(loop.events(Event::GtpErrorIndication).empty());
  EXPECT_EQ(loop.n3.no_tunnel, 0U);
  EXPECT_EQ(loop.n3.sent.size(), 101U);
  // And if there is none at all, ran-cp hears of it.
  loop.write(add_session({UeIndex{10}, 1}, kSession));
  loop.run();
  EXPECT_EQ(loop.events(Event::GtpErrorIndication).size(), 1U);
}

// --- Keys ----------------------------------------------------------------------------------------

template <class Object, class Key>
bool contains(const Object& object, const Key& key) {
  const std::span<const std::byte> memory = std::as_bytes(std::span(&object, 1));
  const std::span<const std::byte> octets = std::as_bytes(std::span(key));
  return std::search(memory.begin(), memory.end(), octets.begin(), octets.end()) != memory.end();
}

// TS 33.501 V17.16.0 6.8.1.2.1, 6.8.1.2.4: the keys of a UE are deleted when it is gone. Only PDCP
// has them after the command: neither its slot in the ring nor ran-up itself does.
TEST_F(Commands, LeavesNoKeyBehind) {
  const UpCommand add = add_drb(kUe, kSession, kDrb, 1, true);
  const UpCommand again = reestablish(add, 2);
  loop.write(add_session(kUe, kSession));
  loop.write(add);
  loop.write(again);
  const auto is_somewhere = [&](const SecurityConfig& keys) {
    return contains(loop.rings->up_cmd, keys.k_enc) || contains(loop.rings->up_cmd, keys.k_int) ||
           contains(*loop.up, keys.k_enc) || contains(*loop.up, keys.k_int);
  };
  EXPECT_TRUE(is_somewhere(add.drb_config.sec));
  EXPECT_TRUE(is_somewhere(again.reestablish.sec));
  loop.run();
  ASSERT_EQ(loop.pdcp.entity(kUe, kDrb).tx_keys.size(), 2U);
  EXPECT_FALSE(is_somewhere(add.drb_config.sec));
  EXPECT_FALSE(is_somewhere(again.reestablish.sec));
}

// --- The time of the commands --------------------------------------------------------------------

// The work takes time here, and the commands have a share of a turn like everything else.
class SlowCommands : public testing::Test {
 protected:
  static constexpr uint64_t kBatchUs = 80;  // for 32 packets on an E core
  static constexpr uint32_t kRest = 4000;   // packets that a DRB leaves behind

  SlowCommands() {
    loop.n3.when_sent = [this] { loop.time.advance_us(kBatchUs); };
    for (const UeKey ue : {kUe, kOtherUe}) {
      loop.write(add_session(ue, kSession));
      loop.write(add_drb(ue, kSession, kDrb, 1));
    }
    loop.run();
    for (uint32_t i = 0; i < kRest; ++i) {
      loop.pdcp.entity(kUe, kDrb).deliver(be32(i), i);
      loop.pdcp.entity(kOtherUe, kDrb).deliver(be32(i), i);
    }
  }
  // Returns how long it took.
  uint64_t turn() {
    const uint64_t start = loop.time.now_us();
    more = loop.turn();
    return loop.time.now_us() - start;
  }
  RlcRxSdu ul(UeKey ue, DrbId drb, uint16_t epoch) {
    return {.bearer = Loop::bearer(ue, drb, epoch),
            .sdu = pool.buffer(Bytes{1}).release(),
            .barrier = false};
  }
  size_t sent_of(UeKey ue) const {
    return static_cast<size_t>(
        std::count_if(loop.n3.sent.begin(), loop.n3.sent.end(),
                      [ue](const FakeN3::Sent& sent) { return sent.ue == ue; }));
  }

  static constexpr UeKey kNext{kUe.index, static_cast<uint16_t>(kUe.generation + 1)};
  Pool pool{2304, 64};
  Loop loop{{.uplink = {.small_blocks = 100'000}}};
  bool more = true;
};

// N3 has one tunnel for the old session and the new one, so the packets of the old one go first.
TEST_F(SlowCommands, ASessionThatWaitsForTheLastOneHoldsNobodyUp) {
  const UpCommand other = add_drb(kOtherUe, kSession, kDrb, 1);
  loop.write(command(Command::RemoveUe, kUe));
  loop.write(add_session(kNext, kSession, 0x3000));
  loop.write(add_drb(kNext, kSession, kDrb, 1));
  loop.write(reestablish(other, 2));
  loop.write(ul(kOtherUe, kDrb, 1));
  loop.barrier(kOtherUe, kDrb, 2, true, true);  // the command for it is not read yet
  loop.write(ul(kOtherUe, kDrb, 2));
  loop.write(ul(kNext, kDrb, 1));
  size_t turns = 0;
  uint64_t longest = 0;
  const auto message_us = loop.time.now_us();
  Entity& entity = loop.pdcp.entity(kOtherUe, kDrb);
  while (!loop.pdcp.has(kNext, kDrb)) {
    ASSERT_LT(++turns, 1000U);
    loop.n3.deliver(kOtherUe, kSession, kQfi, pool.buffer(Bytes{1}, 128));
    longest = std::max(longest, turn());
    EXPECT_TRUE(more || loop.pdcp.has(kNext, kDrb));
    EXPECT_EQ(entity.dl.size(), turns) << "DL goes on";
    EXPECT_FALSE(entity.received.empty()) << "what needs no command goes on";
  }
  EXPECT_GT(turns, 5U);
  // Commands, statuses, UL and N3: with a share of 100 us each ends with its second batch.
  EXPECT_LE(longest, 8 * kBatchUs);
  EXPECT_EQ(sent_of(kUe), kRest);
  // The others have only got what the rate gives them.
  EXPECT_LE(sent_of(kOtherUe), 1024U + 32 + (loop.time.now_us() - message_us) * 112 / 1000);
  while (more) {
    turn();
  }
  EXPECT_EQ(loop.pdcp.entity(kNext, kDrb).received.size(), 1U);
  EXPECT_EQ(entity.received.size(), 3U);
  EXPECT_EQ(entity.statuses.size(), 1U);
  EXPECT_EQ(loop.events(Event::Applied).size(), 1U);
  for (int ms = 0; ms < 100; ++ms) {
    loop.advance_us(1000);
  }
  EXPECT_EQ(loop.n3.no_tunnel, 0U);
  EXPECT_EQ(sent_of(kOtherUe), kRest);
  for (const FakeN3::Sent& sent : loop.n3.sent) {
    EXPECT_EQ(sent.teid, 0x1000U);
  }
  EXPECT_EQ(pool.drain().size(), 64U);
}

// What is left in the rings of the last UE needs no command: a later one has its index.
TEST_F(SlowCommands, OldMessagesOfTheLastUeHoldNobodyUp) {
  loop.write(command(Command::RemoveUe, kUe));
  loop.write(add_session(kNext, kSession, 0x3000));
  for (const UeKey ue : {kUe, kUe, kUe, kOtherUe}) {
    loop.write(ul(ue, kDrb, 1));
    loop.write(RlcStatus{
        .type = RlcStatus::Type::TxFill, .bearer = Loop::bearer(ue, kDrb, 1), .value = 1});
  }
  turn();
  EXPECT_FALSE(loop.n3.has_tunnel(kNext, kSession)) << "the command still waits";
  Entity& entity = loop.pdcp.entity(kOtherUe, kDrb);
  EXPECT_EQ(entity.received.size(), 1U);
  EXPECT_EQ(entity.statuses.size(), 1U);
  EXPECT_EQ(pool.drain().size(), 64U);
}

// The last command in the ring is one that waits: here a DRB that needs the place of another one.
TEST(ManyDrbs, AMessageWaitsForACommandThatIsNoLongerInTheRing) {
  Pool pool(2304, 64);
  Loop loop({.uplink = {.small_blocks = 100'000}});
  for (uint16_t index = 0; index < kMaxUe; ++index) {
    for (uint8_t i = 1; i <= kMaxDrb; ++i) {
      loop.write(add_session({UeIndex{index}, 1}, i));
      loop.write(add_drb({UeIndex{index}, 1}, i, i, i));
    }
    loop.run();
  }
  loop.n3.when_sent = [&loop] { loop.time.advance_us(80); };
  constexpr UeKey kFull{UeIndex{5}, 1};
  for (uint32_t i = 0; i < 1000; ++i) {
    loop.pdcp.entity(kFull, 3).deliver(be32(i), i);
  }
  loop.write(command(Command::RemoveDrb, kFull, 3, 3));
  loop.write(add_drb(kFull, 3, 20, 20));
  loop.write(RlcRxSdu{.bearer = Loop::bearer(kFull, 20, 20),
                      .sdu = pool.buffer(Bytes{1}).release(),
                      .barrier = false});
  EXPECT_TRUE(loop.turn());
  EXPECT_FALSE(loop.pdcp.has(kFull, 20));
  loop.run();
  EXPECT_EQ(loop.pdcp.entity(kFull, 20).received.size(), 1U);
}

// Every message here needs a command that ran-cp has written a moment ago. To read it does not give
// the UL more time than its share.
TEST_F(SlowCommands, CommandsForMessagesDoNotMakeTheTurnLonger) {
  constexpr uint16_t kUes = 20;
  const auto key = [](size_t i) { return UeKey{UeIndex{static_cast<uint16_t>(5 + i)}, 1}; };
  for (size_t i = 0; i < kUes; ++i) {
    loop.write(add_session(key(i), kSession));
    loop.write(add_drb(key(i), kSession, kDrb, 1));
  }
  loop.run();
  size_t received = 0;
  for (size_t i = 0; i < kUes; ++i) {
    loop.pdcp.entity(key(i), kDrb).when_received = [&, i](Entity&) {
      ++received;
      loop.time.advance_us(60);
      if (i + 1 < kUes) {
        loop.write(reestablish(add_drb(key(i + 1), kSession, kDrb, 1), 2));
        loop.barrier(key(i + 1), kDrb, 2, true, false);
      }
    };
  }
  loop.write(ul(key(0), kDrb, 1));
  while (received < kUes) {
    const size_t before = received;
    turn();
    ASSERT_GT(received, before);
    EXPECT_LE(received - before, 2U);  // a share of 100 us ends with the second
  }
}

// A message that ran-up has kept, because its DRB was busy, may need a command that waits.
TEST_F(SlowCommands, AHeldBarrierWaitsForItsCommand) {
  Entity& entity = loop.pdcp.entity(kOtherUe, kDrb);
  uint32_t left = 1000;
  entity.when_received = entity.when_ticked = [&left](Entity& drb) {
    for (int i = 0; i < 256 && left > 0; ++i, --left) {
      drb.deliver({1}, 0);
    }
  };
  loop.write(ul(kOtherUe, kDrb, 1));
  loop.barrier(kOtherUe, kDrb, 2, true, false);
  loop.write(ul(kOtherUe, kDrb, 2));
  bool written = false;
  entity.when_received = [&](Entity& drb) {
    if (!std::exchange(written, true)) {
      loop.write(command(Command::RemoveUe, kUe));
      loop.write(add_session(kNext, kSession, 0x3000));
      loop.write(reestablish(add_drb(kOtherUe, kSession, kDrb, 1), 2));
    }
    drb.when_ticked(drb);
  };
  do {
    EXPECT_LE(turn(), 1000U);
  } while (more);
  std::vector<std::pair<uint16_t, bool>> seen;
  for (const RlcRxSdu& sdu : entity.received) {
    seen.emplace_back(sdu.bearer.epoch, sdu.barrier);
  }
  EXPECT_EQ(seen, (std::vector<std::pair<uint16_t, bool>>{{1, false}, {2, true}, {2, false}}));
  EXPECT_EQ(sent_of(kUe), kRest);
  EXPECT_EQ(pool.drain().size(), 64U);
}

// It is the only work that is left, so nothing else would bring ran-up back to it.
TEST_F(SlowCommands, RanUpDoesNotSleepOverACommandThatWaits) {
  Loop slow({.uplink = {.small_blocks = 100'000, .packets_per_ms = 1, .saved_packets = 1}});
  slow.n3.when_sent = [&slow] { slow.time.advance_us(kBatchUs); };
  slow.write(add_session(kUe, kSession));
  slow.write(add_drb(kUe, kSession, kDrb, 1));
  slow.run();
  slow.pdcp.entity(kUe, kDrb).when_closed = [](Entity& entity) {
    for (uint32_t i = 0; i < 1000; ++i) {
      entity.deliver(be32(i), i);
    }
  };
  slow.write(command(Command::RemoveUe, kUe));
  slow.write(add_session(kNext, kSession));
  EXPECT_GT(slow.run(), 5U);
  EXPECT_TRUE(slow.n3.has_tunnel(kNext, kSession));
  EXPECT_EQ(slow.n3.sent.size(), 1000U);
}

// To close a DRB PDCP may have to deliver 256 SDUs.
TEST_F(SlowCommands, AUeWithManyDrbsGoesInParts) {
  constexpr UeKey kBig{UeIndex{20}, 1};
  loop.write(add_session(kBig, kSession));
  for (DrbId drb = 1; drb <= kMaxDrb; ++drb) {
    UpCommand add = add_drb(kBig, kSession, drb, drb);
    add.drb_config.sdap.qfi_mask = uint64_t{1} << drb;
    loop.write(add);
  }
  loop.run();
  for (DrbId drb = 1; drb <= kMaxDrb; ++drb) {
    loop.pdcp.entity(kBig, drb).when_closed = [this, drb](Entity& entity) {
      entity.deliver({1}, 0, drb);
      loop.time.advance_us(250);
    };
  }
  constexpr UeKey kAfterIt{kBig.index, 2};
  loop.write(command(Command::RemoveUe, kBig));
  loop.write(add_session(kAfterIt, kSession));
  loop.write(add_drb(kAfterIt, kSession, kDrb, 1));
  loop.write(ul(kAfterIt, kDrb, 1));  // while ran-up still has the other one
  size_t turns = 0;
  do {
    EXPECT_LE(turn(), 250 + 8 * kBatchUs);
    ++turns;
  } while (loop.pdcp.entities.size() > 2);
  // One in a turn, and one more because the message asks for the commands behind it.
  EXPECT_EQ(turns, size_t{kMaxDrb} / 2);
  while (more) {
    turn();
  }
  EXPECT_EQ(sent_of(kBig), size_t{kMaxDrb});
  EXPECT_FALSE(loop.n3.has_tunnel(kBig, kSession));
  EXPECT_TRUE(loop.n3.has_tunnel(kAfterIt, kSession));
  EXPECT_EQ(loop.pdcp.entity(kAfterIt, kDrb).received.size(), 1U);
  EXPECT_EQ(loop.n3.no_tunnel, 0U);
}

// --- DRB replacement (6.8.6, 10.3)
// -----------------------------------------------------------------

class Replacement : public Commands, public testing::WithParamInterface<bool> {
 protected:
  static constexpr DrbId kNew = 2;

  UpCommand drb(DrbId id, uint16_t epoch, uint64_t mask = 1U << kQfi) const {
    return with_flows(add_drb(kUe, kSession, id, epoch), mask, GetParam());
  }
  void expect_dl(DrbId id, Qfi qfi = kQfi) {
    Entity& to = loop.pdcp.entity(kUe, id);
    const size_t before = to.dl.size();
    send_dl(kUe, kSession, qfi, {42});
    loop.run();
    EXPECT_EQ(to.dl.size(), before + 1);
  }
  void remove(DrbId id, uint16_t epoch) {
    UpCommand remove = command(Command::RemoveDrb, kUe, kSession, id);
    remove.epoch = epoch;
    loop.write(remove);
    loop.run();
  }
};

TEST_P(Replacement, DlStaysWithTheOldDrbUntilItIsRemoved) {
  loop.write(add_session(kUe, kSession));
  loop.write(drb(kDrb, 1));
  loop.run();
  expect_dl(kDrb);
  loop.write(drb(kNew, 2));
  loop.run();
  expect_dl(kDrb);
  // UL comes from both.
  loop.pdcp.entity(kUe, kDrb).deliver({1}, 0);
  loop.pdcp.entity(kUe, kNew).deliver({2}, 0);
  loop.run();
  EXPECT_EQ(loop.n3.sent.size(), 2U);

  // Neither a change of the new nor of the old one moves the flow.
  UpCommand modify = drb(kNew, 0);
  modify.type = Command::ModifyDrb;
  loop.write(modify);
  loop.run();
  expect_dl(kDrb);
  modify.drb = kDrb;
  loop.write(modify);
  loop.run();
  expect_dl(kDrb);

  remove(kDrb, 3);
  expect_dl(kNew);
  // The next one replaces this one.
  loop.write(drb(3, 4));
  loop.run();
  expect_dl(kNew);
  remove(kNew, 5);
  expect_dl(3);
}

TEST_P(Replacement, TheNewDrbMayGoFirst) {
  loop.write(add_session(kUe, kSession));
  loop.write(drb(kDrb, 1));
  loop.write(drb(kNew, 2));
  loop.run();
  remove(kNew, 3);
  expect_dl(kDrb);
}

TEST_P(Replacement, AnotherDrbTakesOnlyItsOwnFlows) {
  loop.write(add_session(kUe, kSession));
  loop.write(drb(kDrb, 1));
  loop.write(with_flows(add_drb(kUe, kSession, kNew, 2), 1U << 1, false));
  loop.run();
  expect_dl(kDrb);
  expect_dl(kNew, 1);
}

INSTANTIATE_TEST_SUITE_P(DefaultDrb, Replacement, testing::Bool());

// --- Re-establishment (9.5)
// ------------------------------------------------------------------------

using Epochs = std::vector<uint16_t>;

std::vector<uint16_t> applied(Loop& loop) {
  std::vector<uint16_t> epochs;
  for (const UpEvent& event : loop.events(Event::Applied)) {
    EXPECT_EQ(event.ue, kUe);
    EXPECT_EQ(event.session, kSession);
    EXPECT_EQ(event.drb, kDrb);
    epochs.push_back(event.epoch);
  }
  return epochs;
}

TEST_F(Commands, EachDirectionChangesOverAtItsOwnBarrier) {
  const UpCommand add = add_drb(kUe, kSession, kDrb, 1);
  set_up();
  Entity& drb = loop.pdcp.entity(kUe, kDrb);
  const UpCommand again = reestablish(add, 2);
  loop.write(again);
  loop.run();
  EXPECT_EQ(drb.tx_epochs, (Epochs{2}));
  EXPECT_EQ(drb.rx_epochs, (Epochs{2}));
  EXPECT_EQ(drb.tx_keys.back().k_enc, again.reestablish.sec.k_enc);
  EXPECT_EQ(drb.rx_keys.back().k_enc, again.reestablish.sec.k_enc);

  loop.write(ul(kUe, kDrb, 1));
  loop.write(status(kUe, kDrb, 1));
  loop.run();
  EXPECT_EQ(drb.received.size(), 1U);
  EXPECT_EQ(drb.statuses.size(), 1U);

  loop.barrier(kUe, kDrb, 2, false, true);
  loop.write(status(kUe, kDrb, 2));
  loop.write(status(kUe, kDrb, 1));  // old
  loop.write(ul(kUe, kDrb, 1));      // UL is still in the old epoch
  loop.run();
  EXPECT_EQ(drb.statuses.size(), 3U);
  EXPECT_EQ(drb.received.size(), 2U);
  EXPECT_EQ(applied(loop), Epochs{});

  loop.barrier(kUe, kDrb, 2, true, false);
  loop.write(ul(kUe, kDrb, 1));  // old
  loop.write(ul(kUe, kDrb, 2));
  loop.run();
  EXPECT_EQ(drb.received.size(), 4U);
  EXPECT_EQ(applied(loop), (Epochs{2}));
  EXPECT_EQ(pool.drain().size(), 64U);
}

// The sender may have to wait for the receiver (9.5): it is asked at once, not with the next timer.
TEST_F(Commands, EveryBarrierLetsTheSenderTryAgain) {
  set_up();
  loop.write(reestablish(add_drb(kUe, kSession, kDrb, 1), 2));
  loop.run();
  Entity& drb = loop.pdcp.entity(kUe, kDrb);
  for (const bool ul : {false, true}) {
    drb.budgets.clear();
    drb.ticks.clear();
    loop.barrier(kUe, kDrb, 2, ul, !ul);
    loop.run();
    EXPECT_FALSE(drb.budgets.empty());
    EXPECT_TRUE(drb.ticks.empty());
  }
}

TEST_F(Commands, AReestablishmentMakesTheRefreshBeforeItVoid) {
  const UpCommand add = add_drb(kUe, kSession, kDrb, 1);
  set_up();
  loop.write(reestablish(add, 2));  // its barrier never comes
  loop.write(reestablish(add, 3));
  loop.barrier(kUe, kDrb, 3, true, false);
  loop.run();
  EXPECT_EQ(applied(loop), Epochs{});
  loop.barrier(kUe, kDrb, 3, false, true);
  loop.run();
  EXPECT_EQ(applied(loop), (Epochs{3}));
}

TEST_F(Commands, TwoRefreshesEndOneAfterTheOther) {
  const UpCommand add = add_drb(kUe, kSession, kDrb, 1);
  set_up();
  loop.write(reestablish(add, 2));
  loop.write(reestablish(add, 3));
  loop.barrier(kUe, kDrb, 2, true, true);
  loop.barrier(kUe, kDrb, 3, true, false);
  loop.run();
  EXPECT_EQ(applied(loop), (Epochs{2}));
  loop.barrier(kUe, kDrb, 3, false, true);
  loop.run();
  EXPECT_EQ(applied(loop), (Epochs{3}));
}

// A UM receiver may need several calls before it is past the barrier.
TEST_F(Commands, AppliedWaitsForPdcp) {
  const UpCommand add = add_drb(kUe, kSession, kDrb, 1);
  set_up();
  Entity& drb = loop.pdcp.entity(kUe, kDrb);
  drb.when_received = [](Entity& entity) { entity.rx_active = 1; };
  loop.write(reestablish(add, 2));
  loop.barrier(kUe, kDrb, 2, true, true);
  loop.write(ul(kUe, kDrb, 2));  // PDCP decides about it
  loop.run();
  EXPECT_EQ(drb.received.size(), 2U);
  EXPECT_EQ(applied(loop), Epochs{});
  drb.when_received = nullptr;
  drb.when_ticked = [](Entity& entity) { entity.rx_active = 2; };
  loop.advance_us(1000);
  EXPECT_EQ(applied(loop), (Epochs{2}));
}

// Rule 2 of 9.5: ran-cp and ran-slot are faster than this turn, which has looked at up_cmd before.
TEST_F(Commands, ReadsTheCommandsAgainBeforeItTurnsAMessageDown) {
  const UpCommand add = add_drb(kUe, kSession, kDrb, 1);
  set_up();
  Entity& drb = loop.pdcp.entity(kUe, kDrb);
  drb.when_received = [&](Entity& entity) {
    entity.when_received = nullptr;
    loop.write(reestablish(add, 2));
    loop.barrier(kUe, kDrb, 2, true, true);
    loop.write(ul(kUe, kDrb, 2));
  };
  loop.write(ul(kUe, kDrb, 1));
  loop.turn();
  EXPECT_EQ(drb.received.size(), 3U);
  loop.run();
  EXPECT_EQ(drb.statuses.size(), 1U);
  EXPECT_EQ(applied(loop), (Epochs{2}));
}

TEST_F(Commands, ADrbMayGoWhileItsMessagesAreRead) {
  set_up();
  Entity& drb = loop.pdcp.entity(kUe, kDrb);
  drb.when_received = [&](Entity&) {
    loop.write(command(Command::RemoveUe, kUe));
    loop.write(ul(kUe, 9, 1));  // of a DRB that never was: ran-up looks at the commands
    loop.write(ul(kUe, kDrb, 1));
    loop.write(status(kUe, kDrb, 1));
  };
  loop.write(ul(kUe, kDrb, 1));
  loop.run();
  EXPECT_TRUE(loop.pdcp.entities.empty());
  EXPECT_EQ(pool.drain().size(), 64U);
}

TEST_F(Commands, DropsMessagesOfNoDrb) {
  set_up();
  metrics::Counter& stale_ul = metrics::counter("up_dropped", "stale_ul");
  metrics::Counter& stale_status = metrics::counter("up_dropped", "stale_status");
  const uint64_t ul_before = stale_ul.value(), status_before = stale_status.value();
  std::vector<BearerId> strangers{
      Loop::bearer(kOtherUe, kDrb, 1), Loop::bearer({kUe.index, 6}, kDrb, 1),
      Loop::bearer(kNoUe, kDrb, 1),    Loop::bearer(kUe, 2, 1),
      Loop::bearer(kUe, 29, 1),        Loop::bearer(kUe, kDrb, 0)};
  strangers.push_back({.ue = kUe, .lcid = 1, .epoch = 1});  // SRB1
  strangers.push_back({.ue = kUe, .lcid = 3, .epoch = 1});  // of no bearer
  strangers.push_back({.ue = kUe, .lcid = 33, .epoch = 1});
  strangers.push_back({.ue = kUe, .lcid = 255, .epoch = 1});
  for (const BearerId& bearer : strangers) {
    RlcRxSdu sdu = ul(kUe, kDrb, 1);
    sdu.bearer = bearer;
    loop.write(sdu);
    loop.write(RlcStatus{.type = RlcStatus::Type::Delivered, .bearer = bearer, .value = 1});
  }
  loop.run();
  EXPECT_EQ(stale_ul.value() - ul_before, strangers.size());
  EXPECT_EQ(stale_status.value() - status_before, strangers.size());
  EXPECT_TRUE(loop.pdcp.entity(kUe, kDrb).received.empty());
  EXPECT_TRUE(loop.pdcp.entity(kUe, kDrb).statuses.empty());
  EXPECT_EQ(pool.drain().size(), 64U);
}

using CommandsDeathTest = Commands;

TEST_F(CommandsDeathTest, RejectsWhatRanCpNeverWrites) {
  set_up();
  const auto dies = [&](const UpCommand& command, const char* why) {
    EXPECT_DEATH(
        {
          loop.write(command);
          loop.run();
        },
        why);
  };
  dies(add_session(kUe, kSession), "there already");
  dies(add_session({kUe.index, 8}, 6), "was not removed");
  dies(add_drb(kUe, 6, 2, 2), "unknown PDU session");
  dies(add_drb(kUe, kSession, kDrb, 2), "DRB identity");
  dies(add_drb(kUe, kSession, 0, 2), "DRB identity");
  dies(add_drb(kUe, kSession, 30, 2), "DRB identity");
  dies(command(Command::RemoveSession, kUe, kSession), "RemoveSession before RemoveDrb");
  dies(command(Command::RemoveSession, kUe, 6), "unknown PDU session");
  dies(command(Command::ModifySession, kUe, 6), "unknown PDU session");
  dies(command(Command::RemoveDrb, kUe, kSession, 2), "unknown DRB");
  dies(command(Command::RemoveDrb, kUe, 6, kDrb), "another PDU session");
  dies(command(Command::RemoveDrb, kUe, kSession, 200), "unknown DRB");
  dies(command(Command::SetUeLimits, kOtherUe), "without a PDU session");
  dies(reestablish(add_drb(kUe, kSession, kDrb, 1), 1), "new epoch");
}

// 9.5: the command goes to ran-up before ran-slot can write the first message of the epoch.
TEST_F(CommandsDeathTest, AMessageOfAnEpochWithoutCommandIsAnError) {
  set_up();
  const char* const why = "ran-cp has not told ran-up first";
  EXPECT_DEATH(
      {
        loop.barrier(kUe, kDrb, 2, true, false);
        loop.run();
      },
      why);
  EXPECT_DEATH(
      {
        loop.barrier(kUe, kDrb, 2, false, true);
        loop.run();
      },
      why);
  loop.write(reestablish(add_drb(kUe, kSession, kDrb, 1), 2));
  EXPECT_DEATH(
      {
        loop.write(ul(kUe, kDrb, 2));  // before the barrier
        loop.run();
      },
      why);
}

}  // namespace
}  // namespace gstack::ran
