#include <gtest/gtest.h>

#include <map>
#include <set>
#include <utility>
#include <vector>

#include "tests/ran/rrc_ue/network.h"
#include "tests/ran/rrc_ue/uplink.h"

// Re-establishment and key refresh: ran-protocols.md 6.5, 6.8.6, 9.5. The UE of the test works out
// every key by itself, and Network::consistent() compares them with those in ran-up.
namespace gstack::ran::rrc::test {
namespace {

using Command = L2Command::Type;
using enum L2Event::RlfCause;

// Of the AMF, which hands out none twice
KeyOctets another_key(uint32_t seed) {
  KeyOctets key{};
  for (size_t i = 0; i < key.size(); ++i) key[i] = static_cast<uint8_t>((seed >> 8 * (i % 4)) + i);
  return key;
}
ContextModificationRequest new_key(const KeyOctets& key) {
  return {key, std::nullopt, std::nullopt, std::nullopt};
}
void rekey(Network& net, TestUe& ue, uint32_t seed) {
  ue.next_k_gnb = another_key(seed);
  net.deliver(ue, new_key(*ue.next_k_gnb));
}
void start_call(Network& net, TestUe& ue) {
  SessionModify call{};
  call.id = 1;
  call.add_or_modify = {Network::voice(1)};
  net.deliver(ue, SessionModifyRequest{{call}});
  net.run();
}
void end_call(Network& net, TestUe& ue) {
  SessionModify call{};
  call.id = 1;
  call.release = {{1, {NgapCause::Group::Nas, 0}}};
  net.deliver(ue, SessionModifyRequest{{call}});
  net.run();
}

// --- Re-establishment -------------------------------------------------------------------------

// 6.5, and the order of the commands in 9.5
TEST(Reestablishment, BringsTheUeBack) {
  Network net;
  TestUe& ue = net.active_ue();
  net.set_up_session(ue, 2, {Network::flow(5, 5)});
  net.fail_link(ue, RlcMaxRetx);
  net.pass(1000);
  const size_t l2 = net.slot.commands.size(), up = net.up.commands.size();
  const KeyOctets old_key = ue.k_gnb;
  ue.mode = Answer::Held;
  ue.reestablish();
  net.run();
  EXPECT_EQ(net.state(ue), UeState::ReestablishWait);
  EXPECT_EQ(net.l2_commands_since(l2), std::vector<Command>{Command::QuiesceBearers});
  const L2Command::Bearers& quiesce = net.slot.commands.back().bearers;
  EXPECT_EQ(quiesce.lcid_mask, 0b110110U);  // SRB1, SRB2, DRB 1, DRB 2
  EXPECT_EQ(quiesce.resume_mask, 0b10U);
  EXPECT_EQ(quiesce.rnti, ue.tc_rnti);
  EXPECT_FALSE(quiesce.on_arrival);
  ASSERT_EQ(net.up.commands.size(), up + 2);
  for (size_t i = up; i < up + 2; ++i) {
    EXPECT_EQ(net.up.commands[i].type, UpCommand::Type::ReestablishDrb);
    EXPECT_LT(net.up.commands[i].seq, net.slot.commands.back().seq) << "ran-up first";
  }
  EXPECT_EQ(ue.received.back().name, "rrcReestablishment");
  EXPECT_FALSE(ue.received.back().ciphered);
  EXPECT_EQ(ue.received.back().lcid, 1);

  net.deliver(ue, DownlinkNas{{9}, std::nullopt});  // SRB2 is suspended
  ue.answer();
  net.run();
  EXPECT_EQ(net.state(ue), UeState::ReconfigPending);
  EXPECT_NE(ue.k_gnb, old_key);
  EXPECT_FALSE(net.slot.ue(ue.key).bearers.at(4).dl_open);
  EXPECT_NE(ue.nas.back(), Bytes{9});
  ue.answer();
  net.run();
  EXPECT_EQ(net.l2_commands_since(l2),
            (std::vector<Command>{Command::QuiesceBearers, Command::ReconfigureUe,
                                  Command::ActivateConfig, Command::ResumeBearers}))
      << "ActivateConfig tells ran-slot that the UE has its CSI-RS and UL resources again";
  EXPECT_EQ(net.state(ue), UeState::Active);
  EXPECT_EQ(ue.nas.back(), Bytes{9});
  EXPECT_TRUE(net.consistent(ue));
  net.pass(11'000);
  EXPECT_TRUE(net.ngap.release_requests.empty()) << "no timer is left";
}

TEST(Reestablishment, CanFollowAnother) {
  Network net;
  TestUe& ue = net.active_ue();
  std::set<KeyOctets> keys{ue.k_gnb};
  for (int i = 0; i < 20; ++i) {
    ue.reestablish();
    net.run();
    ASSERT_TRUE(net.consistent(ue)) << i;
    EXPECT_TRUE(keys.insert(ue.k_gnb).second);
  }
  // Before the first one is over
  ue.mode = Answer::Held;
  ue.reestablish();
  net.run();
  ue.answer();  // RRCReestablishmentComplete
  net.run();
  EXPECT_EQ(ue.held->name, "rrcReconfiguration");
  ue.mode = Answer::AtOnce;
  ue.reestablish();
  net.run();
  EXPECT_TRUE(net.consistent(ue));
  EXPECT_EQ(net.state(ue), UeState::Active);
}

// The RRCReestablishment does not reach the UE. Its contention is not resolved, and it asks again
// with its old C-RNTI and key (9.5).
void ask_in_vain(Network& net, TestUe& ue, int times) {
  ue.deaf = true;
  Bytes answer;
  for (int i = 0; i < times; ++i) {
    ue.reestablish();
    net.run();
    ASSERT_EQ(net.state(ue), UeState::ReestablishWait);
    const fakes::FakeSlot::DlMessage& message = net.slot.dl_srb.back();
    ASSERT_EQ(message.bearer.lcid, 1);
    if (i != 0) {
      EXPECT_EQ(message.pdu, answer) << "one key and COUNT, so it is one message";
    }
    answer = message.pdu;
    net.pass(200);
  }
  ue.deaf = false;
}

TEST(Reestablishment, IsAskedForAgain) {
  Network net;
  TestUe& ue = net.active_ue();
  net.deliver(ue, DownlinkNas{{0x61}, std::nullopt});
  net.set_up_session(ue, 2, {Network::flow(5, 5)});
  for (int i = 0; i < 3; ++i) {
    SCOPED_TRACE(i);
    ask_in_vain(net, ue, 3);
    ue.reestablish();
    net.run();
    ASSERT_TRUE(net.consistent(ue));
    EXPECT_EQ(net.state(ue), UeState::Active);
  }
  net.pass(11'000);
  EXPECT_TRUE(net.ngap.release_requests.empty());
}

// The same after a key refresh: from the old key if T304 has run out, else from the new one.
TEST(Reestablishment, IsAskedForAgainAfterAKeyRefresh) {
  for (const bool changed_over : {false, true}) {
    SCOPED_TRACE(changed_over);
    Network net;
    TestUe& ue = net.active_ue();
    ue.misses_t304 = true;
    rekey(net, ue, 0x47);
    net.run();
    ue.misses_t304 = false;
    ue.deaf = true;
    if (changed_over) {
      net.lose_uplink = true;
      ue.reach_new_c_rnti();
      net.lose_uplink = false;
      net.run();
    } else {
      ue.expire_t304();
      net.run();
    }
    ask_in_vain(net, ue, 2);
    ue.reestablish();
    net.run();
    EXPECT_TRUE(net.consistent(ue));
    EXPECT_EQ(net.ngap.context_modifications.size(), 1U);
    EXPECT_EQ(ue.count("rrcReconfiguration"), changed_over ? 3U : 4U);
  }
}

// Once the UE has answered, nobody can start from the old key any more.
TEST(Reestablishment, TheOldKeyEndsWithTheAnswer) {
  Network net;
  TestUe& ue = net.active_ue();
  const KeyOctets old_key = ue.k_gnb;
  const Rnti old_c_rnti = ue.c_rnti;
  ue.mode = Answer::Held;
  ue.reestablish();
  net.run();
  ue.answer();
  net.run();
  EXPECT_EQ(ue.held->name, "rrcReconfiguration");
  const UeKey key = ue.key;
  TestUe& stranger = net.add_ue();
  stranger.k_gnb = old_key;
  stranger.c_rnti = old_c_rnti;
  stranger.nea = ue.nea;
  stranger.nia = ue.nia;
  stranger.reestablish();
  net.run();
  EXPECT_EQ(stranger.received.back().name, "rrcSetup");
  EXPECT_NE(stranger.key, key);
  ue.answer();
  net.run();
  EXPECT_TRUE(net.consistent(ue));
}

// 6.6: ten seconds for all of it, however often the UE asks.
TEST(Reestablishment, IsNotAskedForForEver) {
  Network net;
  TestUe& ue = net.active_ue();
  ue.deaf = true;
  for (int i = 0; i < 11; ++i) {
    EXPECT_TRUE(net.ngap.release_requests.empty()) << i;
    ue.reestablish();
    net.run();
    net.pass(950);
  }
  EXPECT_EQ(net.ngap.release_requests.size(), 1U);
}

// The UE has kept the DRB of a session that has ended, so its request does not prove that it has
// got the next one.
TEST(Reestablishment, ProvesNothingAfterTheLastSession) {
  Network net;
  TestUe& ue = net.active_ue();
  net.set_up_session(ue, 2, {Network::flow(5, 5)});
  for (const PduSessionId id : {PduSessionId{1}, PduSessionId{2}}) {
    net.deliver(ue, SessionReleaseCommand{{{id, {}}}, {8}});
    net.run();
  }
  EXPECT_TRUE(ue.drbs.size() == 1 && ue.drbs.contains(2));
  ue.deaf = true;
  net.set_up_session(ue, 3, {Network::flow(5, 5)});  // DRB 3
  ue.deaf = false;
  ue.reestablish();
  net.run();
  EXPECT_TRUE(net.consistent(ue));
  EXPECT_TRUE(net.ngap.session_setups.back().sessions.at(0).ok);
  EXPECT_EQ(ue.drbs.size(), 1U);
  EXPECT_EQ(ue.drbs.at(1).session, 3) << "DRB 1 is free under the new key";
}

// 6.2, 6.5: the last session ends between the RRCReestablishmentComplete and the RRCReconfiguration
// that would bring the bearers back. There is no such message without a DRB, so the connection
// ends; ran-slot must not hear of a configuration (FakeSlot), for the UE has none.
TEST(Reestablishment, TheLastSessionEndsBeforeTheBearersAreBack) {
  enum class End { Core, Tunnel, Path };
  for (const End end : {End::Core, End::Tunnel, End::Path}) {
    SCOPED_TRACE(static_cast<int>(end));
    Network net;
    TestUe& ue = net.active_ue();
    ue.mode = Answer::Held;
    ue.reestablish();
    net.run();
    ASSERT_TRUE(ue.held && ue.held->name == "rrcReestablishment");
    if (end == End::Core) {
      net.deliver(ue, SessionReleaseCommand{{{1, {}}}, {0x7E, 0xD3}});
    } else if (end == End::Tunnel) {
      net.send_up_event(ue, UpEvent::Type::GtpErrorIndication, 1, 0);
    } else {
      UpEvent event{};
      event.type = UpEvent::Type::N3PathFailure;
      event.ue = kNoUe;
      event.peer = {.bytes = {127, 0, 0, 1}, .len = 4};
      net.up.send_event(event);
    }
    net.run();
    ASSERT_TRUE(net.ngap.release_requests.empty()) << "it waits for the UE";
    const size_t before = net.slot.commands.size();
    ue.mode = Answer::AtOnce;
    ue.answer();
    net.run();

    EXPECT_TRUE(net.l2_commands_since(before).empty());
    EXPECT_EQ(ue.received.back().name, "rrcReestablishment");
    ASSERT_EQ(net.ngap.release_requests.size(), 1U);
    EXPECT_EQ(net.ngap.release_requests[0].cause.value,
              static_cast<uint8_t>(RadioNetworkCause::ReleaseDueToNgranReason));
    EXPECT_TRUE(net.up.ue(ue.key).drbs.empty());
    EXPECT_TRUE(net.up.ue(ue.key).sessions.empty());
    if (end == End::Core) {
      ASSERT_EQ(net.ngap.session_releases.size(), 1U);
      EXPECT_EQ(net.ngap.session_releases[0].sessions, std::vector<PduSessionId>{1});
      ASSERT_EQ(net.ngap.not_delivered.size(), 1U);
      EXPECT_EQ(net.ngap.not_delivered[0].nas, (Bytes{0x7E, 0xD3}));
    } else {
      ASSERT_EQ(net.ngap.notifications.size(), 1U);
      EXPECT_TRUE(net.ngap.notifications[0].session_released.has_value());
    }
    net.deliver(ue, ContextReleaseCommand{});
    net.pass(10);
    EXPECT_EQ(ue.received.back().name, "rrcRelease");
    EXPECT_TRUE(net.empty());
  }
}

// The same for a UE whose last session had ended before, and whose next one finds no room any more
// when it is tried again.
TEST(Reestablishment, TheOnlySessionFailsBeforeTheBearersAreBack) {
  Network net;
  TestUe& ue = net.active_ue();
  TestUe& other = net.active_ue();
  net.deliver(ue, SessionReleaseCommand{{{1, {}}}, {}});
  net.run();
  ue.deaf = true;
  net.set_up_session(ue, 2, {Network::voice(1, 400'000)});
  ue.deaf = false;
  ASSERT_EQ(net.state(ue), UeState::ReconfigPending);
  ue.mode = Answer::Held;
  ue.reestablish();
  net.run();
  ASSERT_TRUE(ue.held && ue.held->name == "rrcReestablishment");
  net.set_up_session(other, 2, {Network::voice(1, 400'000)});
  ASSERT_TRUE(net.ngap.session_setups.back().sessions.at(0).ok);
  const size_t before = net.slot.commands.size();
  ue.mode = Answer::AtOnce;
  ue.answer();
  net.run();
  EXPECT_TRUE(net.l2_commands_since(before).empty());
  EXPECT_EQ(net.ngap.session_setups.back().ue, ue.key);
  EXPECT_FALSE(net.ngap.session_setups.back().sessions.at(0).ok);
  ASSERT_EQ(net.ngap.release_requests.size(), 1U);
  net.deliver(ue, ContextReleaseCommand{});
  net.pass(10);
  EXPECT_EQ(ue.received.back().name, "rrcRelease");
  EXPECT_TRUE(net.consistent(other));
}

// A request that nothing proves gets a new connection and leaves the old one alone.
TEST(Reestablishment, AWrongShortMacDoesNoHarm) {
  Network net;
  TestUe& ue = net.active_ue();
  TestUe& stranger = net.add_ue();
  const uint16_t pci = net.cell.phy.phys_cell_id;
  stranger.connect_with(reestablishment_request(ue.c_rnti, pci, 0x1234, 2));
  net.run();
  EXPECT_EQ(stranger.received.back().name, "rrcSetup");
  EXPECT_NE(stranger.key.index, ue.key.index);
  EXPECT_EQ(net.state(ue), UeState::Active);
  net.set_up_session(ue, 2, {Network::flow(9, 9)});
  EXPECT_TRUE(net.consistent(ue));
  EXPECT_TRUE(net.ngap.release_requests.empty());
  // Another cell, an unknown C-RNTI
  const uint16_t mac =
      short_mac_i(as_keys(ue.k_gnb, 2, 2).rrc_int, pci, net.cell.nr_cell_identity, ue.c_rnti);
  stranger.connect_with(reestablishment_request(ue.c_rnti, static_cast<uint16_t>(pci + 1), mac, 2));
  net.run();
  stranger.connect_with(reestablishment_request(0x5555, pci, mac, 2));
  net.run();
  EXPECT_EQ(stranger.count("rrcSetup"), 3U);
  EXPECT_EQ(net.state(ue), UeState::Active);
}

// The UE has carried out the request, but its answer got lost: it asks for its connection, and what
// it may have got from the request is released.
TEST(Reestablishment, StartsAnUnansweredRequestAgain) {
  for (const bool applied : {true, false}) {
    SCOPED_TRACE(applied);
    Network net;
    TestUe& ue = net.active_ue();
    ue.mode = Answer::Held;
    net.set_up_session(ue, 2, {Network::flow(5, 5)});
    ue.mode = Answer::AtOnce;
    if (applied) {
      net.lose_uplink = true;
      ue.answer();
      net.lose_uplink = false;
      EXPECT_EQ(ue.drbs.size(), 2U);
    }
    ue.reestablish();
    net.run();
    EXPECT_EQ(net.state(ue), UeState::Active);
    EXPECT_TRUE(net.consistent(ue));
    EXPECT_EQ(ue.drbs.size(), 2U);
    EXPECT_FALSE(ue.drbs.contains(2)) << "nobody knows whether the UE has it, so it gets another";
    ASSERT_EQ(net.ngap.session_setups.size(), 2U);
    EXPECT_TRUE(net.ngap.session_setups.back().sessions.at(0).ok);
    EXPECT_EQ(ue.nas.back(), (Bytes{0x7E, 2}));
  }
}

// The same for the end of a session and for the end of a flow
TEST(Reestablishment, StartsAnUnansweredReleaseAgain) {
  for (const bool applied : {true, false}) {
    SCOPED_TRACE(applied);
    Network net;
    TestUe& ue = net.active_ue();
    net.set_up_session(ue, 2, {Network::flow(5, 5)});
    ue.mode = Answer::Held;
    net.deliver(ue, SessionReleaseCommand{{{2, {}}}, {7}});
    net.run();
    ue.mode = Answer::AtOnce;
    if (applied) {
      net.lose_uplink = true;
      ue.answer();
      net.lose_uplink = false;
    }
    ue.reestablish();
    net.run();
    EXPECT_TRUE(net.consistent(ue));
    EXPECT_EQ(ue.drbs.size(), 1U);
    EXPECT_EQ(net.ngap.session_releases.size(), 1U);
    EXPECT_EQ(ue.nas.back(), Bytes{7});
  }
}

// 5.3.7.1: a UE asks only if it has SRB2 and a DRB, so it has carried out the first setup.
TEST(Reestablishment, ProvesTheFirstSetup) {
  Network net;
  net.start();
  TestUe& ue = net.add_ue();
  net.secure(ue);
  ue.mode = Answer::Held;
  net.set_up_session(ue, 1, {Network::flow(9, 9)});
  ue.mode = Answer::AtOnce;
  net.lose_uplink = true;
  ue.answer();
  net.lose_uplink = false;
  ue.reestablish();
  net.run();
  EXPECT_TRUE(net.consistent(ue));
  EXPECT_TRUE(ue.drbs.contains(1));
  EXPECT_TRUE(net.ngap.session_setups.at(0).sessions.at(0).ok);
}

// 5.3.5.8.2: the UE cannot comply, so the request fails and is not tried again.
TEST(Reestablishment, ARefusedReconfigurationFails) {
  Network net;
  TestUe& ue = net.active_ue();
  ue.mode = Answer::Held;
  net.set_up_session(ue, 2, {Network::flow(5, 5)});
  ue.mode = Answer::AtOnce;
  ue.reestablish(0);
  net.run();
  EXPECT_TRUE(net.consistent(ue));
  EXPECT_EQ(ue.drbs.size(), 1U);
  ASSERT_EQ(net.ngap.session_setups.size(), 2U);
  EXPECT_FALSE(net.ngap.session_setups.back().sessions.at(0).ok);
  EXPECT_FALSE(net.up.ue(ue.key).sessions.contains(2));
  net.set_up_session(ue, 2, {Network::flow(5, 5)});
  EXPECT_TRUE(net.consistent(ue));
  EXPECT_EQ(ue.drbs.size(), 2U);
}

// NAS that the UE has not acknowledged comes again, in its order.
// The UE has released a DRB, but its answer got lost, and the request cannot be repeated: it does
// not fit beside the NAS that was cut off, or the UE refuses it this time. Nobody knows what it
// has.
TEST(Reestablishment, ADoubtfulReleaseThatCannotBeRepeatedEndsTheConnection) {
  for (const bool refused : {false, true}) {
    SCOPED_TRACE(refused);
    Network net;
    TestUe& ue = net.active_ue();
    start_call(net, ue);
    ASSERT_EQ(ue.drbs.size(), 2U);
    ue.acknowledges = false;
    if (!refused) net.deliver(ue, DownlinkNas{Bytes(3000, 1), std::nullopt});
    SessionModify change{};
    change.id = 1;
    change.release = {{1, {NgapCause::Group::Nas, 0}}};
    change.nas = Bytes(7000, 2);
    net.lose_uplink = true;
    net.deliver(ue, SessionModifyRequest{{change}});
    net.run();
    net.lose_uplink = false;
    ASSERT_EQ(ue.drbs.size(), 1U);
    ASSERT_EQ(net.state(ue), UeState::ReconfigPending);
    const UeKey key = ue.key;
    if (refused) {
      ue.mode = Answer::Held;
      ue.reestablish();
      net.run();
      ue.answer();
      net.run();
      ASSERT_EQ(ue.held->name, "rrcReconfiguration");
      ue.reestablish(0);
    } else {
      ue.reestablish();
    }
    net.run();
    ASSERT_EQ(net.ngap.release_requests.size(), 1U);
    EXPECT_EQ(net.ngap.release_requests[0].ue, key);
    EXPECT_EQ(ue.received.back().name, refused ? "rrcSetup" : "rrcReestablishment");
    EXPECT_FALSE(net.ngap.session_modifies.back().sessions.at(0).ok);
  }
}

TEST(Reestablishment, DeliversNasThatWasCutOff) {
  Network net;
  TestUe& ue = net.active_ue();
  ue.acknowledges = false;
  ue.deaf = true;
  for (uint8_t i = 1; i <= 3; ++i) net.deliver(ue, DownlinkNas{{i}, std::nullopt});
  net.run();
  ue.deaf = false;
  ue.acknowledges = true;
  ue.reestablish();
  net.deliver(ue, DownlinkNas{{4}, std::nullopt});
  net.run();
  EXPECT_EQ(ue.nas, (std::vector<Bytes>{{0x7E, 1}, {1}, {2}, {3}, {4}}));
  EXPECT_TRUE(net.ngap.not_delivered.empty());
}

// More than fits beside the configuration goes back to the AMF (TS 38.413 8.6.4).
TEST(Reestablishment, ReturnsLongNasThatWasCutOff) {
  Network net;
  TestUe& ue = net.active_ue();
  ue.deaf = true;
  ue.acknowledges = false;
  for (uint8_t i = 1; i <= 5; ++i) net.deliver(ue, DownlinkNas{Bytes(1500, i), std::nullopt});
  net.run();
  ue.deaf = false;
  ue.reestablish();
  net.run();
  EXPECT_TRUE(net.consistent(ue));
  EXPECT_EQ(ue.nas, (std::vector<Bytes>{{0x7E, 1}, Bytes(1500, 1), Bytes(1500, 2)}));
  ASSERT_EQ(net.ngap.not_delivered.size(), 3U);
  EXPECT_EQ(net.ngap.not_delivered[0].nas, Bytes(1500, 3));
}

// The last session ends while the bearers of the UE are suspended. No message can resume them
// without a DRB, so the connection ends with it.
TEST(Reestablishment, WithoutASessionLeft) {
  Network net;
  TestUe& ue = net.active_ue();
  ue.mode = Answer::Held;
  ue.reestablish();
  net.run();
  net.deliver(ue, SessionReleaseCommand{{{1, {}}}, {8}});
  ue.answer();
  net.run();
  EXPECT_EQ(net.ngap.session_releases.size(), 1U);
  EXPECT_EQ(net.ngap.release_requests.size(), 1U);
  EXPECT_EQ(net.ngap.not_delivered.size(), 1U);
  net.deliver(ue, ContextReleaseCommand{});
  net.pass(120);
  EXPECT_TRUE(net.empty());
}

// The same if the UE had lost its last session before and refuses the next one.
TEST(Reestablishment, WithoutASessionAfterARefusal) {
  Network net;
  TestUe& ue = net.active_ue();
  net.deliver(ue, SessionReleaseCommand{{{1, {}}}, {8}});
  net.run();
  ue.mode = Answer::Held;
  net.set_up_session(ue, 2, {Network::flow(5, 5)});
  ASSERT_EQ(net.state(ue), UeState::ReconfigPending);
  ue.mode = Answer::AtOnce;
  ue.reestablish(0);
  net.run();
  EXPECT_FALSE(net.ngap.session_setups.back().sessions.at(0).ok);
  ASSERT_EQ(net.ngap.release_requests.size(), 1U);
  net.deliver(ue, ContextReleaseCommand{});
  net.pass(120);
  EXPECT_TRUE(net.empty());
}

// All that the UE may have has to go into one message, and it has room for 16 DRBs (6.8.6).
TEST(Reestablishment, OfTooManyDrbs) {
  Network net;
  TestUe& ue = net.active_ue();
  std::vector<QosFlowSetup> flows{Network::flow(1, 5)};
  for (Qfi qfi = 10; qfi < 18; ++qfi) flows.push_back(Network::voice(qfi, 1000));
  net.set_up_session(ue, 2, flows);
  ASSERT_EQ(ue.drbs.size(), 10U);
  ue.mode = Answer::Held;
  for (int i = 0; i < 3 && ue.received.back().name != "rrcSetup"; ++i) {
    // Every time six more DRBs that nobody knows about
    std::vector<QosFlowSetup> more;
    for (Qfi qfi = 20; qfi < 26; ++qfi) more.push_back(Network::voice(qfi, 1000));
    if (i == 0) net.set_up_session(ue, 3, more);
    ue.reestablish();
    net.run();
    if (ue.held->name == "rrcReestablishment") ue.answer();
    net.run();
  }
  EXPECT_EQ(ue.received.back().name, "rrcSetup");
  EXPECT_EQ(net.ngap.release_requests.size(), 1U);
}

TEST(Reestablishment, AUeThatStopsHalfwayIsReleased) {
  for (const bool first : {true, false}) {
    Network net;
    TestUe& ue = net.active_ue();
    ue.mode = Answer::Held;
    ue.reestablish();
    net.run();
    if (!first) {
      ue.answer();
      net.run();
    }
    net.pass(1020);
    EXPECT_EQ(net.ngap.release_requests.size(), 1U);
    net.deliver(ue, ContextReleaseCommand{});
    net.pass(120);
    EXPECT_TRUE(net.empty());
  }
}

// The AMF has given the UE up, or RRC has: it starts from the beginning.
TEST(Reestablishment, ComesTooLate) {
  Network net;
  TestUe& ue = net.active_ue();
  net.fail_link(ue, RlcMaxRetx);
  net.pass(5100);
  ASSERT_EQ(net.ngap.release_requests.size(), 1U);
  const UeKey old = ue.key;
  ue.reestablish();
  net.run();
  EXPECT_EQ(ue.received.back().name, "rrcSetup");
  EXPECT_NE(ue.key, old);
  EXPECT_EQ(net.ngap.ue_count(), 2U);
  net.ngap.deliver({old, ContextReleaseCommand{}});
  net.run();
  EXPECT_EQ(net.rrc->ue_count(), 1U);
}

// After StopCell ran-slot reports nothing, but every UE has to come back (2.12).
TEST(Reestablishment, FollowsAStopOfTheCell) {
  Network net;
  TestUe& ue = net.active_ue();
  net.rrc->set_radio(false);
  net.run();
  EXPECT_FALSE(net.slot.cell_running());
  net.set_up_session(ue, 2, {Network::flow(5, 5)});
  EXPECT_EQ(net.state(ue), UeState::Active) << "the request waits";
  net.pass(1000);
  net.rrc->set_radio(true);
  net.run();
  EXPECT_TRUE(net.slot.cell_running());
  ue.reestablish();
  net.run();
  EXPECT_TRUE(net.consistent(ue));
  EXPECT_EQ(ue.drbs.size(), 2U);
}

// --- Key refresh ------------------------------------------------------------------------------

// 9.5, step by step
TEST(KeyRefresh, ByTheAmf) {
  Network net;
  TestUe& ue = net.active_ue();
  ue.misses_t304 = true;  // up to the new C-RNTI
  const size_t l2 = net.slot.commands.size();
  rekey(net, ue, 0x30);
  net.deliver(ue, DownlinkNas{{5}, std::nullopt});
  net.run();
  EXPECT_EQ(net.state(ue), UeState::ReconfigPending);
  EXPECT_EQ(net.l2_commands_since(l2), std::vector<Command>{Command::QuiesceBearers});
  const L2Command::Bearers quiesce = net.slot.commands.back().bearers;
  EXPECT_TRUE(quiesce.on_arrival);
  EXPECT_EQ(quiesce.rnti, kFirstRefreshRnti);
  EXPECT_EQ(quiesce.lcid_mask, 0b10110U);
  EXPECT_EQ(net.up.ue(ue.key).drbs.at(1).waiting.size(), 1U);
  EXPECT_NE(ue.nas.back(), Bytes{5}) << "nothing goes out before the barrier";
  EXPECT_TRUE(net.ngap.context_modifications.empty());
  EXPECT_EQ(ue.c_rnti, kFirstRefreshRnti);

  ue.reach_new_c_rnti();
  net.run();
  EXPECT_EQ(net.state(ue), UeState::Active);
  ASSERT_EQ(net.ngap.context_modifications.size(), 1U);
  EXPECT_TRUE(net.ngap.context_modifications[0].ok);
  EXPECT_EQ(ue.nas.back(), Bytes{5});
  EXPECT_TRUE(net.consistent(ue));
  EXPECT_EQ(ue.k_gnb,
            horizontal_key(another_key(0x30), net.cell.phy.phys_cell_id, net.cell.phy.ssb_arfcn))
      << "TS 33.501 6.9.4.4";
  net.pass(11'000);
  EXPECT_TRUE(net.ngap.release_requests.empty());
}

TEST(KeyRefresh, OneAfterTheOther) {
  Network net;
  TestUe& ue = net.active_ue();
  ue.misses_t304 = true;
  rekey(net, ue, 1);
  net.run();
  net.deliver(ue, new_key(another_key(2)));  // while the first one is under way (6.8.6)
  net.set_up_session(ue, 2, {Network::flow(5, 5)});
  ue.misses_t304 = false;
  ue.reach_new_c_rnti();
  ue.next_k_gnb = another_key(2);
  net.run();
  EXPECT_EQ(net.ngap.context_modifications.size(), 2U);
  EXPECT_EQ(ue.drbs.size(), 2U);
  EXPECT_TRUE(net.consistent(ue));
  for (uint8_t i = 3; i < 40; ++i) {
    rekey(net, ue, i);
    net.run();
    ASSERT_TRUE(net.consistent(ue)) << int{i};
  }
}

// T304 runs out: the UE is back at its old key, asks for its connection, and the key of the AMF
// comes into use afterwards.
TEST(KeyRefresh, FailsAndIsRepeated) {
  Network net;
  TestUe& ue = net.active_ue();
  ue.misses_t304 = true;
  rekey(net, ue, 0x44);
  net.run();
  net.pass(1000);
  ue.misses_t304 = false;
  ue.expire_t304();
  net.run();
  EXPECT_EQ(net.state(ue), UeState::Active);
  EXPECT_TRUE(net.consistent(ue));
  EXPECT_EQ(ue.count("rrcReestablishment"), 1U);
  EXPECT_EQ(ue.count("rrcReconfiguration"), 4U);  // session, refresh, restoration, refresh
  EXPECT_EQ(net.ngap.context_modifications.size(), 1U);
  EXPECT_EQ(ue.k_gnb,
            horizontal_key(another_key(0x44), net.cell.phy.phys_cell_id, net.cell.phy.ssb_arfcn));
}

// A UE that comes back every time without the new key. The AMF uses that key already, so the
// connection cannot go on with the old one: three attempts or ten seconds, whatever is first.
TEST(KeyRefresh, IsNotTriedForEver) {
  for (const uint32_t attempt_ms : {1000U, 4000U}) {
    SCOPED_TRACE(attempt_ms);
    Network net;
    TestUe& ue = net.active_ue();
    ue.misses_t304 = true;
    const uint64_t start = net.now_ms;
    rekey(net, ue, 0x4A);
    net.run();
    const auto is_over = [&] { return !net.ngap.context_modifications.empty(); };
    size_t attempts = 0;
    while (!is_over()) {
      ASSERT_TRUE(ue.in_refresh()) << "it is tried again at once";
      ASSERT_LE(++attempts, 3U);
      for (uint32_t ms = 0; ms < attempt_ms && !is_over(); ms += 10) net.pass(10);
      if (is_over()) break;
      ue.expire_t304();
      net.run();
    }
    EXPECT_EQ(attempts, 3U);
    const uint64_t took_ms = net.now_ms - start;
    EXPECT_GE(took_ms, attempt_ms == 1000 ? 3000U : 10'000U);
    EXPECT_LE(took_ms, attempt_ms == 1000 ? 3000U : 10'020U);
    ASSERT_EQ(net.ngap.context_modifications.size(), 1U);
    EXPECT_FALSE(net.ngap.context_modifications[0].ok);
    EXPECT_EQ(net.ngap.context_modifications[0].cause.value,
              static_cast<uint8_t>(RadioNetworkCause::FailureInRadioInterfaceProcedure));
    ASSERT_EQ(net.ngap.release_requests.size(), 1U);
    const size_t messages = ue.count("rrcReconfiguration");
    net.pass(500);
    EXPECT_EQ(ue.count("rrcReconfiguration"), messages) << "nothing starts any more";
    net.deliver(ue, ContextReleaseCommand{});
    net.pass(120);
    if (attempt_ms == 1000) {
      EXPECT_EQ(ue.received.back().name, "rrcRelease");
    }
    EXPECT_TRUE(net.empty());
  }
}

// Each key of the AMF has its own attempts.
TEST(KeyRefresh, StartsToCountAgainAfterASuccess) {
  Network net;
  TestUe& ue = net.active_ue();
  for (const uint8_t seed : {uint8_t{0x4B}, uint8_t{0x4C}, uint8_t{0x4D}}) {
    ue.misses_t304 = true;
    rekey(net, ue, seed);
    net.run();
    for (int i = 0; i < 2; ++i) {
      net.pass(1000);
      if (i == 1) ue.misses_t304 = false;
      ue.expire_t304();
      net.run();
    }
    EXPECT_EQ(ue.k_gnb,
              horizontal_key(another_key(seed), net.cell.phy.phys_cell_id, net.cell.phy.ssb_arfcn));
  }
  EXPECT_EQ(net.ngap.context_modifications.size(), 3U);
  net.pass(11'000);
  EXPECT_TRUE(net.ngap.release_requests.empty());
  EXPECT_TRUE(net.consistent(ue));
}

// The second key waits while the first one needs all its attempts.
TEST(KeyRefresh, TheNextKeyHasItsOwnAttempts) {
  Network net;
  TestUe& ue = net.active_ue();
  ue.misses_t304 = true;
  rekey(net, ue, 0x50);
  net.deliver(ue, new_key(another_key(0x51)));
  net.run();
  ue.expire_t304();
  net.run();
  ASSERT_TRUE(ue.in_refresh());
  ue.misses_t304 = false;
  ue.mode = Answer::Held;
  ue.expire_t304();
  net.run();
  for (const char* const name : {"rrcReestablishment", "rrcReconfiguration"}) {
    ASSERT_TRUE(ue.held);
    EXPECT_EQ(ue.held->name, name);
    ue.answer();
    net.run();
  }
  ASSERT_TRUE(ue.held) << "the third attempt";
  ue.answer();
  net.run();
  ASSERT_TRUE(ue.held) << "the next key";
  EXPECT_EQ(net.ngap.context_modifications.size(), 1U);
  ue.next_k_gnb = another_key(0x51);
  ue.mode = Answer::AtOnce;
  ue.answer();
  net.run();
  ASSERT_EQ(net.ngap.context_modifications.size(), 2U);
  EXPECT_TRUE(net.ngap.context_modifications[0].ok && net.ngap.context_modifications[1].ok);
  EXPECT_TRUE(net.consistent(ue));
}

// The gNB wants a new key for itself. The re-establishment brings one as well, so there is nothing
// to repeat, and the time of the attempts ends with it.
TEST(KeyRefresh, ALocalOneIsNotRepeated) {
  Network net;
  TestUe& ue = net.active_ue();
  start_call(net, ue);
  net.send_up_event(ue, UpEvent::Type::CountThreshold, 1, 2, 0xFFF00000);
  ue.misses_t304 = true;
  end_call(net, ue);
  ASSERT_TRUE(ue.in_refresh());
  net.pass(1000);
  const KeyOctets before = ue.k_gnb;
  ue.expire_t304();
  net.run();
  EXPECT_FALSE(ue.in_refresh());
  EXPECT_EQ(ue.k_gnb, before) << "the same derivation from the same key (9.5)";
  net.pass(11'000);
  EXPECT_EQ(net.state(ue), UeState::Active);
  EXPECT_TRUE(net.ngap.release_requests.empty());
  EXPECT_TRUE(net.consistent(ue));
}

// ran-slot has changed over, but the UE did not get its grant and goes back to the old C-RNTI.
TEST(KeyRefresh, FailsAfterTheBarrier) {
  Network net;
  TestUe& ue = net.active_ue();
  ue.misses_t304 = true;
  rekey(net, ue, 0x45);
  net.run();
  net.slot.send_c_rnti(ue.c_rnti);
  net.run();
  EXPECT_EQ(net.state(ue), UeState::ReconfigPending);
  EXPECT_EQ(net.slot.ue(ue.key).c_rnti, kFirstRefreshRnti);
  ue.misses_t304 = false;
  ue.expire_t304();
  net.run();
  EXPECT_TRUE(net.consistent(ue));
  EXPECT_EQ(net.ngap.context_modifications.size(), 1U);
}

// The UE has changed over, and only its answer got lost: the new key is the base.
TEST(KeyRefresh, IsDoneIfTheUeSaysSoLater) {
  Network net;
  TestUe& ue = net.active_ue();
  ue.misses_t304 = true;
  rekey(net, ue, 0x46);
  net.run();
  net.lose_uplink = true;
  ue.reach_new_c_rnti();
  net.lose_uplink = false;
  net.run();
  EXPECT_EQ(net.state(ue), UeState::ReconfigPending);
  ue.misses_t304 = false;
  ue.reestablish();
  net.run();
  EXPECT_TRUE(net.consistent(ue));
  EXPECT_EQ(ue.count("rrcReconfiguration"), 3U) << "the refresh is not repeated";
  EXPECT_TRUE(net.ngap.context_modifications.at(0).ok);
}

// T304 + T311 + 1 s (9.5)
TEST(KeyRefresh, EndsTheConnectionIfTheUeIsGone) {
  Network net;
  TestUe& ue = net.active_ue();
  ue.misses_t304 = true;
  rekey(net, ue, 0x47);
  net.run();
  net.pass(4990);
  EXPECT_TRUE(net.ngap.release_requests.empty());
  net.pass(30);
  EXPECT_EQ(net.ngap.release_requests.size(), 1U);
  EXPECT_FALSE(net.ngap.context_modifications.at(0).ok);
  net.deliver(ue, ContextReleaseCommand{});
  net.pass(120);
  EXPECT_TRUE(net.empty());
}

// Nothing goes out before the barrier, not even the RRCRelease; if the UE arrives, it still gets
// it.
TEST(KeyRefresh, AReleaseWaitsForTheNewKey) {
  for (const bool arrives : {true, false}) {
    Network net;
    TestUe& ue = net.active_ue();
    ue.misses_t304 = true;
    rekey(net, ue, 0x48);
    net.run();
    net.deliver(ue, ContextReleaseCommand{});
    net.run();
    EXPECT_NE(ue.received.back().name, "rrcRelease");
    EXPECT_EQ(net.state(ue), UeState::Releasing);
    if (arrives) {
      net.pass(50);
      ue.reach_new_c_rnti();
      net.run();
      EXPECT_EQ(ue.received.back().name, "rrcRelease");
    }
    net.pass(120);
    EXPECT_TRUE(net.empty());
  }
}

// The Complete is the first message with the new key, so one with the old key is something else.
TEST(KeyRefresh, AnAnswerWithTheOldKeyDoesNotCount) {
  Network net;
  TestUe& ue = net.active_ue();
  ue.mode = Answer::Held;
  rekey(net, ue, 0x49);
  net.run();
  ASSERT_EQ(ue.held->name, "rrcReconfiguration");
  ue.send(1, reconfiguration_complete(net.open_transaction(ue)));
  net.run();
  EXPECT_EQ(net.state(ue), UeState::ReconfigPending);
  EXPECT_TRUE(net.ngap.context_modifications.empty());
  ue.answer();
  net.run();
  EXPECT_EQ(net.ngap.context_modifications.size(), 1U);
  EXPECT_TRUE(net.consistent(ue));
}

TEST(KeyRefresh, NeedsADrb) {
  Network net;
  net.start();
  TestUe& ue = net.add_ue();
  net.secure(ue);
  net.deliver(ue, new_key(another_key(9)));
  net.run();
  EXPECT_FALSE(net.ngap.context_modifications.at(0).ok);
  net.set_up_session(ue, 1, {Network::flow(9, 9)});
  EXPECT_TRUE(net.consistent(ue));
}

TEST(KeyRefresh, KeepsTheAlgorithms) {
  Network net;
  TestUe& ue = net.active_ue();
  ue.next_k_gnb = another_key(3);
  net.deliver(ue, ContextModificationRequest{another_key(3), std::nullopt,
                                             UeSecurityCapabilities{0x4000, 0x4000}, std::nullopt});
  net.run();
  EXPECT_TRUE(net.ngap.context_modifications.at(0).ok);
  EXPECT_TRUE(net.consistent(ue));
  // NEA2 is not among those of the UE any more.
  net.deliver(ue, ContextModificationRequest{another_key(4), std::nullopt,
                                             UeSecurityCapabilities{0x8000, 0x4000}, std::nullopt});
  net.run();
  EXPECT_FALSE(net.ngap.context_modifications.at(1).ok);
  EXPECT_TRUE(net.consistent(ue));
}

// 6.8.6: every call takes a new identity; before they run out the key changes, but not in a call.
TEST(DrbIdentities, AreNotUsedTwiceUnderOneKey) {
  Network net;
  TestUe& ue = net.active_ue();
  std::set<std::pair<KeyOctets, DrbId>> used{{ue.k_gnb, 1}};
  size_t refreshes = 0;
  for (int call = 0; call < 100; ++call) {
    const KeyOctets before = ue.k_gnb;
    start_call(net, ue);
    ASSERT_EQ(ue.drbs.size(), 2U);
    EXPECT_EQ(ue.k_gnb, before) << "no refresh during a call";
    EXPECT_TRUE(used.emplace(ue.k_gnb, ue.drbs.rbegin()->first).second) << call;
    end_call(net, ue);
    ASSERT_EQ(ue.drbs.size(), 1U);
    ASSERT_TRUE(net.consistent(ue)) << call;
    if (ue.k_gnb != before) {
      ++refreshes;
      EXPECT_TRUE(used.emplace(ue.k_gnb, ue.drbs.begin()->first).second);
    }
  }
  EXPECT_EQ(refreshes, 4U);  // a new key after 29 - 4 = 25 calls
}

// Without any identity left the key changes during the call (6.8.6).
// The UE comes back while it gets 15 sessions, so that their identities are used and not enough are
// left to repeat the request. The refresh that makes them free is not for suspended bearers
// (TS 38.331 5.3.5.2), which TestUe checks: first the bearers, then the key, then the sessions.
TEST(DrbIdentities, RunOutBeforeTheBearersAreBack) {
  Network net;
  TestUe& ue = net.active_ue();
  std::vector<SessionSetup> sessions;
  for (PduSessionId id = 2; id <= 16; ++id) {
    sessions.push_back(Network::session(id, {Network::flow(9, 9)}));
  }
  ue.mode = Answer::Held;
  net.deliver(ue, SessionSetupRequest{sessions, std::nullopt, {}});
  net.run();
  ASSERT_TRUE(ue.held);
  ue.held.reset();
  ue.mode = Answer::AtOnce;
  const KeyOctets before = ue.k_gnb;
  const size_t messages = ue.count("rrcReconfiguration");
  ue.reestablish();
  net.run();
  EXPECT_EQ(ue.count("rrcReconfiguration"), messages + 3);
  const auto next = [&](const KeyOctets& key) {
    return horizontal_key(key, net.cell.phy.phys_cell_id, net.cell.phy.ssb_arfcn);
  };
  EXPECT_EQ(ue.k_gnb, next(next(before)));
  ASSERT_EQ(net.ngap.session_setups.size(), 2U);
  for (const SessionResult& session : net.ngap.session_setups[1].sessions) EXPECT_TRUE(session.ok);
  EXPECT_EQ(ue.drbs.size(), 16U);
  EXPECT_TRUE(net.consistent(ue));
}

// 4.5: PDCP drops what the UE has not acknowledged. NAS goes again, with the new key.
TEST(KeyRefresh, NasThatWasCutOffComesAgain) {
  Network net;
  TestUe& ue = net.active_ue();
  ue.deaf = true;
  net.deliver(ue, DownlinkNas{{0x7E, 0x61}, std::nullopt});
  net.deliver(ue, DownlinkNas{{0x7E, 0x62}, std::nullopt});
  net.run();
  ue.deaf = false;
  const size_t before = ue.nas.size();
  rekey(net, ue, 0x4E);
  net.run();
  ASSERT_EQ(ue.nas.size(), before + 2);
  EXPECT_EQ(ue.nas[before], (Bytes{0x7E, 0x61}));
  EXPECT_EQ(ue.nas[before + 1], (Bytes{0x7E, 0x62}));
  EXPECT_TRUE(net.ngap.not_delivered.empty());
  EXPECT_TRUE(net.consistent(ue));
}

TEST(DrbIdentities, RunOutDuringACall) {
  Network net;
  TestUe& ue = net.active_ue();
  start_call(net, ue);
  const KeyOctets before = ue.k_gnb;
  for (int i = 0; i < 40; ++i) {
    SessionModify change{};
    change.id = 1;
    change.add_or_modify = {Network::voice(2)};
    net.deliver(ue, SessionModifyRequest{{change}});
    net.run();
    ASSERT_TRUE(net.consistent(ue)) << i;
    ASSERT_EQ(ue.drbs.size(), 3U);
    change.add_or_modify.clear();
    change.release = {{2, {}}};
    net.deliver(ue, SessionModifyRequest{{change}});
    net.run();
    ASSERT_TRUE(net.consistent(ue)) << i;
  }
  EXPECT_NE(ue.k_gnb, before);
  EXPECT_EQ(ue.drbs.size(), 2U);
}

// 4.5: COUNT of RLC UM starts anew with the key; that of RLC AM does not, so the DRB is replaced.
TEST(CountThreshold, OfAnUmDrbChangesTheKey) {
  Network net;
  TestUe& ue = net.active_ue();
  start_call(net, ue);
  const KeyOctets before = ue.k_gnb;
  net.send_up_event(ue, UpEvent::Type::CountThreshold, 1, 2, 0xFFF00000);
  EXPECT_EQ(ue.k_gnb, before) << "not during the call";
  end_call(net, ue);
  EXPECT_NE(ue.k_gnb, before);
  EXPECT_TRUE(net.consistent(ue));
}

TEST(CountThreshold, OfAnAmDrbReplacesIt) {
  Network net;
  TestUe& ue = net.active_ue();
  start_call(net, ue);
  const KeyOctets before = ue.k_gnb;
  const std::set<Qfi> flows = ue.drbs.at(1).flows;
  const size_t l2 = net.slot.commands.size(), up = net.up.commands.size();
  ue.mode = Answer::Held;
  net.send_up_event(ue, UpEvent::Type::CountThreshold, 1, 1, 0xFFF00000);
  net.send_up_event(ue, UpEvent::Type::CountThreshold, 1, 1, 0xFFF00000);
  ASSERT_TRUE(ue.held);
  // Up to the answer the old DRB goes on, and ran-up takes UL data on both.
  EXPECT_TRUE(net.slot.ue(ue.key).bearers.at(4).dl_open);
  EXPECT_FALSE(net.slot.ue(ue.key).bearers.at(6).dl_open);
  EXPECT_EQ(net.up.ue(ue.key).drbs.size(), 3U);
  EXPECT_EQ(net.up.ue(ue.key).drbs.at(3).sdap.qfi_mask, net.up.ue(ue.key).drbs.at(1).sdap.qfi_mask);
  ue.mode = Answer::AtOnce;
  ue.answer();
  net.run();
  EXPECT_EQ(ue.k_gnb, before);
  EXPECT_FALSE(ue.drbs.contains(1));
  ASSERT_TRUE(ue.drbs.contains(3));
  EXPECT_EQ(ue.drbs.at(3).flows, flows);
  EXPECT_TRUE(ue.drbs.at(3).default_drb);
  EXPECT_TRUE(net.consistent(ue));
  EXPECT_EQ(net.l2_commands_since(l2),
            (std::vector<Command>{Command::ReconfigureUe, Command::ActivateConfig,
                                  Command::ResumeBearers, Command::ReconfigureUe,
                                  Command::ActivateConfig, Command::RemoveBearers}));
  // The DL of the flows moves to the new DRB with RemoveDrb, when it is open.
  ASSERT_EQ(net.up.commands.size(), up + 2);
  EXPECT_EQ(net.up.commands[up].type, UpCommand::Type::AddDrb);
  EXPECT_EQ(net.up.commands[up + 1].type, UpCommand::Type::RemoveDrb);
  EXPECT_LT(net.slot.commands[l2 + 2].seq, net.up.commands[up + 1].seq);
  EXPECT_EQ(net.ngap.notifications.size(), 0U) << "nobody else sees it";
}

TEST(CountThreshold, AReplacementSurvivesAReestablishment) {
  for (const bool applied : {true, false}) {
    SCOPED_TRACE(applied);
    Network net;
    TestUe& ue = net.active_ue();
    ue.mode = Answer::Held;
    net.send_up_event(ue, UpEvent::Type::CountThreshold, 1, 1, 0xFFF00000);
    ue.mode = Answer::AtOnce;
    if (applied) {
      net.lose_uplink = true;
      ue.answer();
      net.lose_uplink = false;
    }
    ue.reestablish();
    net.run();
    EXPECT_TRUE(net.consistent(ue));
    ASSERT_EQ(ue.drbs.size(), 1U);
    EXPECT_FALSE(ue.drbs.contains(1)) << "its COUNT goes on with the new key";
  }
}

// 9.5: two keys of a DRB wait in ran-up at most. The third change waits for Applied.
TEST(Handshake, NoThirdKeyWaitsInRanUp) {
  Network net;
  TestUe& ue = net.active_ue();
  net.up_stands_still = true;
  ue.misses_t304 = true;
  rekey(net, ue, 0x51);
  net.run();
  ue.misses_t304 = false;
  ue.expire_t304();
  net.run();
  EXPECT_EQ(net.rings->up_cmd.size(), 2U);
  EXPECT_EQ(net.state(ue), UeState::Active);
  EXPECT_TRUE(net.ngap.context_modifications.empty()) << "the key of the AMF waits";
  ue.reestablish();
  net.run();
  EXPECT_EQ(ue.count("rrcReestablishment"), 1U) << "and so does the request of the UE";
  net.up_stands_still = false;
  net.run();
  EXPECT_EQ(ue.count("rrcReestablishment"), 2U);
  EXPECT_EQ(net.state(ue), UeState::Active);
  EXPECT_EQ(net.ngap.context_modifications.size(), 1U);
  EXPECT_TRUE(net.consistent(ue));
}

// types.h: the C-RNTIs of the refreshes go round.
// 9.5, step 7: ran-slot writes the barriers of both SRBs before a message of the new epoch.
void lose_barrier_of_srb2(Network& net) {
  std::vector<RlcRxSdu> messages;
  for (RlcRxSdu sdu{}; net.rings->ul_srb.try_pop(sdu);) messages.push_back(sdu);
  for (const RlcRxSdu& sdu : messages) {
    if (sdu.barrier && sdu.bearer.lcid == 2) continue;
    ASSERT_TRUE(net.rings->ul_srb.try_push(sdu));
  }
}

TEST(HandshakeDeathTest, TheBarrierOfSrb2IsMissing) {
  Network net;
  TestUe& ue = net.active_ue();
  EXPECT_DEATH(
      {
        ue.reestablish();
        net.run_cp();
        net.slot.run();
        lose_barrier_of_srb2(net);
        net.run();
      },
      "before the barriers of all SRBs");
  ue.misses_t304 = true;
  rekey(net, ue, 0x4A);
  net.run();
  EXPECT_DEATH(
      {
        ue.reach_new_c_rnti();
        lose_barrier_of_srb2(net);
        net.run();
      },
      "before the barriers of all SRBs");
  ue.reach_new_c_rnti();
  net.run();
  EXPECT_TRUE(net.consistent(ue));
}

TEST(RefreshRntis, ComeBack) {
  Network net;
  net.audits = false;
  net.ran.stop_recording();
  TestUe& ue = net.active_ue();
  std::set<Rnti> seen;
  Rnti last = 0;
  for (int i = 0; i < 4200; ++i) {
    rekey(net, ue, static_cast<uint32_t>(i));
    net.run();
    ASSERT_NE(ue.c_rnti, last);
    last = ue.c_rnti;
    ASSERT_GE(last, kFirstRefreshRnti);
    ASSERT_LE(last, kLastRefreshRnti);
    ASSERT_EQ(seen.insert(last).second, i < 4080) << "the one that was free longest";
  }
  EXPECT_EQ(net.state(ue), UeState::Active);
}

// The same for the C-RNTI of a refresh that has failed.
TEST(RefreshRntis, ComeBackAfterAFailure) {
  Network net;
  net.audits = false;
  net.ran.stop_recording();
  TestUe& ue = net.active_ue();
  std::map<Rnti, int> used;
  std::vector<Rnti> failed;
  for (uint32_t i = 0; i < 2100; ++i) {
    ue.misses_t304 = true;
    rekey(net, ue, i);
    net.run();
    ASSERT_TRUE(ue.in_refresh());
    failed.push_back(ue.c_rnti);
    ++used[ue.c_rnti];
    ue.misses_t304 = false;
    ue.expire_t304();
    net.run();
    ASSERT_FALSE(ue.in_refresh());
    ++used[ue.c_rnti];
  }
  // 4200 refreshes with 4080 C-RNTIs: the first ones have had their second turn.
  EXPECT_EQ(used.size(), 4080U);
  for (size_t i = 0; i < 50; ++i) EXPECT_EQ(used.at(failed.at(i)), 2) << i;
  EXPECT_EQ(net.state(ue), UeState::Active);
}

}  // namespace
}  // namespace gstack::ran::rrc::test
