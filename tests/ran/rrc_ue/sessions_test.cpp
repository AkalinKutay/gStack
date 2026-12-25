#include <gtest/gtest.h>

#include <algorithm>
#include <set>
#include <utility>
#include <vector>

#include "ran/rrc/codec/capability.h"
#include "tests/ran/rrc_ue/network.h"

// PDU sessions and QoS flows of a UE: ran-protocols.md 2.4.1, 6.2, 6.7, 6.8.3, and the order of
// the commands in 9.5 and 10.3. What becomes of a request is in plan_test.cpp.
namespace gstack::ran::rrc::test {
namespace {

using Command = L2Command::Type;
using Up = UpCommand::Type;

constexpr NgapCause kNas{NgapCause::Group::Nas, 0};

std::vector<Up> up_commands_since(const Network& net, size_t place) {
  std::vector<Up> types;
  for (size_t i = place; i < net.up.commands.size(); ++i) types.push_back(net.up.commands[i].type);
  return types;
}
void modify(Network& net, TestUe& ue, SessionModify change) {
  net.deliver(ue, SessionModifyRequest{{std::move(change)}});
  net.run();
}
SessionModify add_flow(PduSessionId id, const QosFlowSetup& flow, Bytes nas = {}) {
  SessionModify change{};
  change.id = id;
  change.add_or_modify = {flow};
  change.nas = std::move(nas);
  return change;
}
SessionModify release_flow(PduSessionId id, Qfi qfi, Bytes nas = {}) {
  SessionModify change{};
  change.id = id;
  change.release = {{qfi, kNas}};
  change.nas = std::move(nas);
  return change;
}

// 6.8.3, both columns of the table
TEST(Sessions, ACallComesAndGoes) {
  Network net;
  TestUe& ue = net.active_ue();
  size_t l2 = net.slot.commands.size(), up = net.up.commands.size();
  ue.mode = Answer::Held;
  modify(net, ue, add_flow(1, Network::voice(1), {0x7E, 0x51}));
  EXPECT_EQ(net.l2_commands_since(l2), std::vector<Command>{Command::ReconfigureUe});
  EXPECT_EQ(up_commands_since(net, up), std::vector<Up>{Up::AddDrb});
  EXPECT_LT(net.slot.commands.back().seq, net.up.commands.back().seq);
  EXPECT_FALSE(net.slot.ue(ue.key).bearers.at(5).dl_open);
  EXPECT_TRUE(net.slot.ue(ue.key).bearers.at(4).dl_open) << "the data goes on";
  ue.answer();
  net.run();
  EXPECT_EQ(net.l2_commands_since(l2),
            (std::vector<Command>{Command::ReconfigureUe, Command::ActivateConfig,
                                  Command::ResumeBearers}));
  EXPECT_EQ(ue.nas.back(), (Bytes{0x7E, 0x51}));
  EXPECT_TRUE(net.ngap.session_modifies.back().sessions.at(0).ok);
  EXPECT_TRUE(net.consistent(ue));

  l2 = net.slot.commands.size();
  up = net.up.commands.size();
  modify(net, ue, release_flow(1, 1, {0x7E, 0x52}));
  EXPECT_EQ(net.l2_commands_since(l2), std::vector<Command>{Command::ReconfigureUe});
  EXPECT_TRUE(up_commands_since(net, up).empty()) << "UL is taken until the UE has answered";
  EXPECT_FALSE(net.slot.ue(ue.key).bearers.at(5).dl_open);
  ue.answer();
  net.run();
  EXPECT_EQ(net.l2_commands_since(l2),
            (std::vector<Command>{Command::ReconfigureUe, Command::ActivateConfig,
                                  Command::RemoveBearers}));
  EXPECT_EQ(up_commands_since(net, up), std::vector<Up>{Up::RemoveDrb});
  EXPECT_LT(net.up.commands.back().seq, net.slot.commands.back().seq);
  EXPECT_EQ(net.up.commands.back().epoch, net.slot.commands.back().bearers.epoch);
  EXPECT_EQ(ue.nas.back(), (Bytes{0x7E, 0x52}));
  EXPECT_TRUE(net.consistent(ue));
}

// Only GFBR, MFBR or AMBR: the UE hears nothing of it (10.3).
TEST(Sessions, RatesChangeWithoutTheUe) {
  Network net;
  TestUe& ue = net.active_ue();
  modify(net, ue, add_flow(1, Network::voice(1, 40'000)));
  const size_t messages = ue.received.size();
  size_t l2 = net.slot.commands.size();
  modify(net, ue, add_flow(1, Network::voice(1, 60'000)));  // 7.5 of 8 kByte/s
  const std::vector<Command> direct{Command::ReconfigureUe, Command::ActivateConfig};
  EXPECT_EQ(net.l2_commands_since(l2), direct);
  EXPECT_EQ(ue.received.size(), messages);
  const auto channel_of_call = [&] {
    return net.configs->view(net.slot.ue(ue.key).active).channels[3];
  };
  EXPECT_EQ(channel_of_call().qos.gfbr_ul, 60'000U);
  EXPECT_TRUE(net.ngap.session_modifies.back().sessions.at(0).ok);

  // The NAS message goes all the same.
  SessionModify slower{};
  slower.id = 1;
  slower.ambr = Ambr{3'000'000, 2'000'000};
  slower.nas = {0x55};
  l2 = net.slot.commands.size();
  modify(net, ue, slower);
  EXPECT_EQ(net.l2_commands_since(l2), direct);
  EXPECT_EQ(ue.received.back().name, "dlInformationTransfer");
  EXPECT_EQ(ue.nas.back(), Bytes{0x55});
  EXPECT_EQ(net.configs->view(net.slot.ue(ue.key).active).sched.ambr_dl, 3'000'000U);

  // A higher PBR is for the UE.
  modify(net, ue, add_flow(1, Network::voice(1, 100'000)));
  EXPECT_EQ(ue.received.back().name, "rrcReconfiguration");
  EXPECT_EQ(channel_of_call().pbr_kbyte_s, 16U);

  l2 = net.slot.commands.size();
  net.deliver(ue, DownlinkNas{{}, Ambr{1'000'000, 1'000'000}});
  net.run();
  EXPECT_EQ(net.l2_commands_since(l2), direct);
  EXPECT_EQ(net.configs->view(net.slot.ue(ue.key).active).sched.ambr_ul, 1'000'000U);
  EXPECT_TRUE(net.consistent(ue));
}

TEST(Sessions, ATunnelMoves) {
  Network net;
  TestUe& ue = net.active_ue();
  const uint32_t dl_teid = net.up.ue(ue.key).sessions.at(1).dl_teid;
  SessionModify change{};
  change.id = 1;
  change.ul = GtpTunnel{{.bytes = {10, 0, 0, 1}, .len = 4}, 0x99};
  modify(net, ue, change);
  EXPECT_EQ(net.up.commands.back().type, Up::ModifySession);
  EXPECT_EQ(net.up.ue(ue.key).sessions.at(1).ul.teid, 0x99U);
  EXPECT_EQ(net.up.ue(ue.key).sessions.at(1).dl_teid, dl_teid) << "7.3";
}

// A flow that joins or leaves a DRB: ran-up takes both sets while the UE changes over.
TEST(Sessions, FlowsJoinAndLeaveADrb) {
  Network net;
  TestUe& ue = net.active_ue();
  ue.mode = Answer::Held;
  SessionModify change = add_flow(1, Network::flow(8, 9));
  modify(net, ue, change);
  EXPECT_EQ(net.up.ue(ue.key).drbs.at(1).sdap.qfi_mask, 0x300U) << "before the UE may use it";
  ue.answer();
  net.run();
  EXPECT_EQ(ue.drbs.at(1).flows, (std::set<Qfi>{8, 9}));
  modify(net, ue, release_flow(1, 9));
  EXPECT_EQ(net.up.ue(ue.key).drbs.at(1).sdap.qfi_mask, 0x300U);
  ue.answer();
  net.run();
  EXPECT_EQ(net.up.ue(ue.key).drbs.at(1).sdap.qfi_mask, 0x100U);
  EXPECT_TRUE(net.consistent(ue));
  EXPECT_EQ(ue.drbs.at(1).flows, std::set<Qfi>{8});
}

TEST(Sessions, SeveralInOneMessage) {
  Network net;
  net.start();
  TestUe& ue = net.add_ue();
  net.secure(ue);
  SessionSetup wrong = Network::session(3, {Network::flow(1, 9)}, {3});
  wrong.snssai.sst = 200;
  net.deliver(ue, SessionSetupRequest{{Network::session(1, {Network::flow(9, 9)}, {1}), wrong,
                                       Network::session(2, {Network::flow(5, 5)}, {2})},
                                      std::nullopt,
                                      {0}});
  net.run();
  EXPECT_EQ(ue.count("rrcReconfiguration"), 1U);
  EXPECT_EQ(ue.nas, (std::vector<Bytes>{{0}, {1}, {2}}));
  EXPECT_EQ(net.ngap.session_setups.at(0).sessions.size(), 3U);
  EXPECT_FALSE(net.ngap.session_setups[0].sessions[1].ok);
  EXPECT_TRUE(net.consistent(ue));

  net.deliver(ue, SessionReleaseCommand{{{1, kNas}, {9, kNas}, {1, kNas}}, {4}});
  net.run();
  EXPECT_EQ(net.ngap.session_releases.at(0).sessions, std::vector<PduSessionId>{1});
  EXPECT_EQ(ue.nas.back(), Bytes{4});
  EXPECT_TRUE(net.consistent(ue));
  EXPECT_FALSE(net.up.ue(ue.key).sessions.contains(1));
}

// If nothing can be set up, the UE still gets the NAS message of the request itself (TS 38.413
// 8.2.1.2), but not those of the sessions.
TEST(Sessions, AFailedSetupDoesNotTouchTheUe) {
  Network net;
  TestUe& ue = net.active_ue();
  const size_t before = ue.count("rrcReconfiguration");
  SessionSetup wrong = Network::session(3, {Network::flow(1, 9)}, {3});
  wrong.snssai.sst = 200;
  net.deliver(ue, SessionSetupRequest{{wrong}, std::nullopt, {8}});
  net.run();
  EXPECT_EQ(ue.count("rrcReconfiguration"), before);
  EXPECT_EQ(ue.nas.back(), Bytes{8});
  EXPECT_FALSE(net.ngap.session_setups.back().sessions.at(0).ok);
  EXPECT_TRUE(net.consistent(ue));
}

// TS 38.413 V17.15.0 8.2.1.2: the NAS message of the request itself is for the UE whatever becomes
// of the sessions.
TEST(Sessions, NasOfARequestThatFailsIsNotLost) {
  const Bytes nas{0x7E, 0x77};
  for (const bool refused : {true, false}) {
    SCOPED_TRACE(refused);
    Network net;
    TestUe& ue = net.active_ue();
    // Refused by the UE, or too long for one message
    SessionSetup session =
        Network::session(2, {Network::flow(5, 5)}, refused ? Bytes{0x7E, 2} : Bytes(9000, 4));
    if (refused) ue.mode = Answer::Held;
    net.deliver(ue, SessionSetupRequest{{session}, std::nullopt, nas});
    net.run();
    if (refused) {
      ASSERT_TRUE(ue.held);
      ue.held.reset();
      ue.mode = Answer::AtOnce;
      ue.reestablish(0);
      net.run();
    }
    ASSERT_EQ(net.ngap.session_setups.size(), 2U);
    EXPECT_FALSE(net.ngap.session_setups[1].sessions.at(0).ok);
    EXPECT_EQ(std::count(ue.nas.begin(), ue.nas.end(), nas), 1);
    EXPECT_TRUE(net.ngap.not_delivered.empty());
    EXPECT_TRUE(net.consistent(ue));
  }
  // A UE that is gone
  Network net;
  TestUe& ue = net.active_ue();
  net.fail_link(ue, L2Event::RlfCause::RlcMaxRetx);
  net.deliver(ue,
              SessionSetupRequest{{Network::session(2, {Network::flow(5, 5)})}, std::nullopt, nas});
  net.pass(5020);
  ASSERT_EQ(net.ngap.not_delivered.size(), 1U);
  EXPECT_EQ(net.ngap.not_delivered[0].nas, nas);
}

// 16 DRBs, and one request that ends a flow and starts another. Up to the answer of the UE both
// DRBs would be in ran-slot and ran-up, and that is one too many: the old one goes first.
TEST(Sessions, AFlowTakesTheLastPlaceOfAnother) {
  Network net;
  TestUe& ue = net.active_ue();
  for (PduSessionId id = 2; id <= 15; ++id) net.set_up_session(ue, id, {Network::flow(9, 9)});
  modify(net, ue, add_flow(1, Network::voice(1, 5000)));
  ASSERT_EQ(ue.drbs.size(), 16U);
  SessionModify change = add_flow(1, Network::voice(2, 5000), {0x7E, 0x56});
  change.release = {{1, kNas}};
  const size_t before = ue.count("rrcReconfiguration");
  ue.mode = Answer::Held;
  modify(net, ue, change);
  for (const size_t drbs : {size_t{16}, size_t{16}}) {
    ASSERT_TRUE(ue.held);
    EXPECT_LE(net.slot.ue(ue.key).bearers.size(), 2 + drbs);
    EXPECT_LE(net.up.ue(ue.key).drbs.size(), drbs);
    ue.answer();
    net.run();
  }
  EXPECT_FALSE(ue.held);
  EXPECT_EQ(ue.count("rrcReconfiguration"), before + 2);
  ASSERT_EQ(net.ngap.session_modifies.size(), 2U) << "one answer to one request";
  EXPECT_TRUE(net.ngap.session_modifies[1].sessions.at(0).ok);
  EXPECT_EQ(net.ngap.session_modifies[1].sessions.at(0).flows, std::vector<Qfi>{2});
  EXPECT_EQ(std::count(ue.nas.begin(), ue.nas.end(), (Bytes{0x7E, 0x56})), 1);
  EXPECT_EQ(ue.drbs.size(), 16U);
  EXPECT_TRUE(net.consistent(ue));
}

// The same in two sessions: 1 has the flows 1 and 4 of 16 DRBs, loses both and gets 2; 2 gets 3.
SessionModifyRequest request_in_two_parts(Network& net, TestUe& ue) {
  for (PduSessionId id = 2; id <= 14; ++id) net.set_up_session(ue, id, {Network::flow(9, 9)});
  modify(net, ue, add_flow(1, Network::voice(1, 5000)));
  modify(net, ue, add_flow(1, Network::voice(4, 5000)));
  SessionModify first = add_flow(1, Network::voice(2, 5000), {0x7E, 0x56});
  first.release = {{1, kNas}, {4, kNas}};
  first.ambr = Ambr{7'000'000, 8'000'000};
  return {{first, add_flow(2, Network::voice(3, 5000), {0x7E, 0x57})}};
}

// The UE refuses the second part. The flows of the first one are gone, and the core has to know:
// the session counts as modified, without the new flow (TS 38.413 V17.15.0 8.2.3.2).
TEST(Sessions, TheSecondPartOfARequestIsRefused) {
  Network net;
  TestUe& ue = net.active_ue();
  const SessionModifyRequest request = request_in_two_parts(net, ue);
  ASSERT_EQ(ue.drbs.size(), 16U);
  const size_t answers = net.ngap.session_modifies.size();
  ue.mode = Answer::Held;
  net.deliver(ue, request);
  net.run();
  ue.answer();
  net.run();
  EXPECT_EQ(ue.drbs.size(), 14U);
  ASSERT_TRUE(ue.held);
  EXPECT_EQ(net.ngap.session_modifies.size(), answers) << "not before the second part";
  ue.mode = Answer::AtOnce;
  ue.reestablish(0);
  net.run();

  ASSERT_EQ(net.ngap.session_modifies.size(), answers + 1);
  const std::vector<SessionResult>& results = net.ngap.session_modifies.back().sessions;
  ASSERT_EQ(results.size(), 2U);
  EXPECT_TRUE(results[0].ok);
  EXPECT_TRUE(results[0].flows.empty());
  ASSERT_EQ(results[0].failed.size(), 1U);
  EXPECT_EQ(results[0].failed[0].qfi, 2);
  EXPECT_EQ(results[0].failed[0].cause.value,
            static_cast<uint8_t>(RadioNetworkCause::FailureInRadioInterfaceProcedure));
  EXPECT_FALSE(results[1].ok) << "nothing of it is done";
  EXPECT_EQ(std::count(ue.nas.begin(), ue.nas.end(), (Bytes{0x7E, 0x56})), 1);
  EXPECT_EQ(std::count(ue.nas.begin(), ue.nas.end(), (Bytes{0x7E, 0x57})), 0);
  EXPECT_EQ(ue.drbs.size(), 14U);
  EXPECT_TRUE(net.consistent(ue));
  modify(net, ue, add_flow(1, Network::voice(2, 5000)));
  EXPECT_TRUE(net.ngap.session_modifies.back().sessions.at(0).ok);
  EXPECT_EQ(ue.drbs.size(), 15U);
}

// Of a first part that the UE refuses nothing is done.
TEST(Sessions, TheFirstPartOfARequestIsRefused) {
  Network net;
  TestUe& ue = net.active_ue();
  const SessionModifyRequest request = request_in_two_parts(net, ue);
  const size_t answers = net.ngap.session_modifies.size();
  const auto drbs = ue.drbs;
  ue.mode = Answer::Held;
  net.deliver(ue, request);
  net.run();
  ASSERT_TRUE(ue.held);
  ue.mode = Answer::AtOnce;
  ue.reestablish(0);
  net.run();
  ASSERT_EQ(net.ngap.session_modifies.size(), answers + 1);
  for (const SessionResult& result : net.ngap.session_modifies.back().sessions) {
    EXPECT_FALSE(result.ok);
  }
  EXPECT_EQ(std::count(ue.nas.begin(), ue.nas.end(), (Bytes{0x7E, 0x56})), 0);
  EXPECT_EQ(ue.drbs.size(), drbs.size());
  for (const auto& [id, drb] : drbs) EXPECT_TRUE(ue.drbs.contains(id)) << int{id};
  EXPECT_TRUE(net.consistent(ue));
}

// The link fails in either part: all of the request is done in the end, with one answer.
TEST(Sessions, TheLinkFailsInARequestOfTwoParts) {
  for (const int part : {1, 2}) {
    for (const bool applied : {false, true}) {
      SCOPED_TRACE(testing::Message() << part << (applied ? " applied" : " lost"));
      Network net;
      TestUe& ue = net.active_ue();
      const SessionModifyRequest request = request_in_two_parts(net, ue);
      const size_t answers = net.ngap.session_modifies.size();
      ue.mode = Answer::Held;
      net.deliver(ue, request);
      net.run();
      if (part == 2) {
        ue.answer();
        net.run();
      }
      ASSERT_TRUE(ue.held);
      ue.mode = Answer::AtOnce;
      if (applied) {
        net.lose_uplink = true;
        ue.answer();
        net.lose_uplink = false;
      }
      ue.reestablish();
      net.run();
      ASSERT_EQ(net.ngap.session_modifies.size(), answers + 1);
      const std::vector<SessionResult>& results = net.ngap.session_modifies.back().sessions;
      EXPECT_TRUE(results.at(0).ok && results.at(1).ok);
      EXPECT_EQ(results.at(0).flows, std::vector<Qfi>{2});
      EXPECT_EQ(results.at(1).flows, std::vector<Qfi>{3});
      EXPECT_GE(std::count(ue.nas.begin(), ue.nas.end(), (Bytes{0x7E, 0x56})), 1);
      EXPECT_EQ(ue.drbs.size(), 16U);
      EXPECT_TRUE(net.consistent(ue));
    }
  }
}

// One request takes a session all its GBR flows and gives it as many others. The DRBs that go and
// those that come need more than the 29 identities of a key: a new key helps only when the old DRBs
// are gone, for it has to know those that the UE has.
TEST(Sessions, ARequestThatWantsMoreIdentitiesThanThereAre) {
  for (size_t n = 12; n <= 15; ++n) {
    SCOPED_TRACE(n);
    Network net;
    TestUe& ue = net.active_ue();
    SessionModify first{};
    first.id = 1;
    SessionModify second = first;
    std::vector<Qfi> wanted;
    for (size_t i = 0; i < n; ++i) {
      const auto old_one = static_cast<Qfi>(10 + i), new_one = static_cast<Qfi>(30 + i);
      first.add_or_modify.push_back(Network::voice(old_one, 5000));
      second.release.push_back({old_one, kNas});
      second.add_or_modify.push_back(Network::voice(new_one, 5000));
      wanted.push_back(new_one);
    }
    modify(net, ue, first);
    ASSERT_EQ(ue.drbs.size(), 1 + n);
    ASSERT_TRUE(net.ngap.session_modifies.back().sessions.at(0).failed.empty());
    ue.mode = Answer::Held;
    modify(net, ue, second);
    int answers = 0;
    for (; ue.held && answers < 20; ++answers) {
      ue.answer();
      net.run();
    }
    EXPECT_LE(answers, 4) << "the old DRBs go, a new key, the new DRBs, and a key for what follows";
    ASSERT_EQ(net.ngap.session_modifies.size(), 2U);
    EXPECT_TRUE(net.ngap.session_modifies[1].sessions.at(0).ok);
    EXPECT_EQ(net.ngap.session_modifies[1].sessions.at(0).flows, wanted);
    EXPECT_EQ(ue.drbs.size(), 1 + n);
    EXPECT_TRUE(net.consistent(ue));
  }
}

// ran-up says every second what it says of a tunnel, also while the UE cannot be reached.
TEST(Sessions, TheUpfRepeatsItself) {
  Network net;
  TestUe& ue = net.active_ue();
  net.set_up_session(ue, 2, {Network::flow(5, 5)});
  net.fail_link(ue, L2Event::RlfCause::Dtx);
  for (int i = 0; i < 40; ++i) net.send_up_event(ue, UpEvent::Type::GtpErrorIndication, 2, 0);
  EXPECT_TRUE(net.ngap.release_requests.empty()) << "40 requests would be too many";
  ue.send_nas({0x7E});  // the link is back
  net.run();
  EXPECT_EQ(net.ngap.notifications.size(), 1U);
  EXPECT_EQ(ue.drbs.size(), 1U);
  EXPECT_TRUE(net.consistent(ue));
}

// 6.2: a UE keeps SRB2 and a DRB until its connection ends, so this ends with the last session -
// after the UE has had the time to talk to the core about it.
TEST(Sessions, TheLastOneEndsTheConnection) {
  Network net;
  TestUe& ue = net.active_ue();
  net.deliver(ue, SessionReleaseCommand{{{1, kNas}}, {0x7E, 0xD3}});
  net.run();
  EXPECT_EQ(net.ngap.session_releases.size(), 1U);
  EXPECT_EQ(ue.nas.back(), (Bytes{0x7E, 0xD3}));
  EXPECT_EQ(net.state(ue), UeState::Secured);
  EXPECT_TRUE(net.up.ue(ue.key).drbs.empty());
  EXPECT_TRUE(net.ngap.release_requests.empty());
  net.pass(500);
  ue.send_nas({0x7E, 0xD4});
  net.run();
  EXPECT_EQ(net.ngap.uplink.back().nas, (Bytes{0x7E, 0xD4}));
  net.pass(900);
  EXPECT_TRUE(net.ngap.release_requests.empty());
  net.pass(200);
  EXPECT_EQ(net.ngap.release_requests.size(), 1U);
  net.deliver(ue, ContextReleaseCommand{});
  net.run();
  EXPECT_TRUE(net.empty());
}

// The UE has had data only, so its last signalling is older than the inactivity timer. It has the
// same second to end the session with the core or to ask for another one.
TEST(Sessions, TheLastOneEndsAfterALongSilence) {
  Network net;
  TestUe& ue = net.active_ue();
  net.pass(20'000);
  net.deliver(ue, SessionReleaseCommand{{{1, kNas}}, {0x7E, 0xD3}});
  net.run();
  net.pass(990);
  EXPECT_TRUE(net.ngap.release_requests.empty());
  net.pass(30);
  ASSERT_EQ(net.ngap.release_requests.size(), 1U);
  EXPECT_EQ(net.ngap.release_requests[0].cause.value,
            static_cast<uint8_t>(RadioNetworkCause::ReleaseDueToNgranReason));
}

TEST(Sessions, ANewOneKeepsTheConnection) {
  Network net;
  TestUe& ue = net.active_ue();
  const DrbId old = ue.drbs.begin()->first;
  net.deliver(ue, SessionReleaseCommand{{{1, kNas}}, {}});
  net.run();
  net.pass(300);
  net.slot.send_c_rnti(ue.c_rnti);  // no message can give it its UL resources back now
  net.run();
  EXPECT_EQ(net.state(ue), UeState::Secured);
  net.set_up_session(ue, 1, {Network::flow(9, 9)});  // the same id (TS 38.413 8.2.2.2)
  EXPECT_EQ(net.state(ue), UeState::Active);
  EXPECT_TRUE(net.consistent(ue));
  EXPECT_FALSE(ue.drbs.contains(old)) << "the old DRB is released in the same message";
  net.pass(5000);
  EXPECT_TRUE(net.ngap.release_requests.empty());
}

// GTP-U Error Indication and a dead path (7.3): the gNB ends the session by itself.
TEST(Sessions, TheUpfHasLostASession) {
  Network net;
  TestUe& ue = net.active_ue();
  net.set_up_session(ue, 2, {Network::flow(5, 5)});
  net.send_up_event(ue, UpEvent::Type::GtpErrorIndication, 2, 0);
  ASSERT_EQ(net.ngap.notifications.size(), 1U);
  EXPECT_EQ(net.ngap.notifications[0].id, 2);
  ASSERT_TRUE(net.ngap.notifications[0].session_released.has_value());
  EXPECT_EQ(net.ngap.notifications[0].session_released->group, NgapCause::Group::Transport);
  EXPECT_EQ(ue.drbs.size(), 1U);
  EXPECT_TRUE(net.consistent(ue));

  TestUe& other = net.active_ue();
  SessionSetup far = Network::session(4, {Network::flow(5, 5)});
  far.ul.peer.bytes = {10, 0, 0, 9};
  net.deliver(other, SessionSetupRequest{{far}, std::nullopt, {}});
  net.run();
  UpEvent event{};
  event.type = UpEvent::Type::N3PathFailure;
  event.ue = kNoUe;
  event.peer = {.bytes = {10, 0, 0, 9}, .len = 4};
  net.up.send_event(event);
  net.up.send_event(event);
  net.run();
  EXPECT_EQ(net.ngap.notifications.size(), 2U);
  EXPECT_EQ(other.drbs.size(), 1U);
  EXPECT_TRUE(net.consistent(other));
  EXPECT_TRUE(net.consistent(ue));
}

// The same while the UE has not answered yet. ran-up says it only once, so it has to be kept.
TEST(Sessions, TheUpfLosesASessionThatIsBeingSetUp) {
  for (const bool path : {false, true}) {
    for (const bool refused : {false, true}) {
      SCOPED_TRACE(testing::Message() << path << refused);
      Network net;
      TestUe& ue = net.active_ue();
      ue.mode = Answer::Held;
      SessionSetup session = Network::session(2, {Network::flow(5, 5)});
      session.ul.peer.bytes = {10, 0, 0, 9};
      net.deliver(ue, SessionSetupRequest{{session}, std::nullopt, {}});
      net.run();
      UpEvent event{};
      event.type = path ? UpEvent::Type::N3PathFailure : UpEvent::Type::GtpErrorIndication;
      event.ue = path ? kNoUe : ue.key;
      event.session = path ? PduSessionId{0} : PduSessionId{2};
      event.peer = {.bytes = {10, 0, 0, 9}, .len = 4};
      net.up.send_event(event);
      net.run();
      EXPECT_EQ(net.state(ue), UeState::ReconfigPending);
      EXPECT_TRUE(net.ngap.notifications.empty());
      ue.mode = Answer::AtOnce;
      refused ? ue.reestablish(0) : ue.answer();
      net.run();
      ASSERT_EQ(net.ngap.session_setups.size(), 2U);
      EXPECT_EQ(net.ngap.session_setups[1].sessions.at(0).ok, !refused);
      ASSERT_EQ(net.ngap.notifications.size(), refused ? 0U : 1U);
      if (!refused) {
        EXPECT_EQ(net.ngap.notifications[0].id, 2);
        EXPECT_TRUE(net.ngap.notifications[0].session_released.has_value());
      }
      EXPECT_EQ(net.state(ue), UeState::Active);
      EXPECT_EQ(ue.drbs.size(), 1U);
      EXPECT_TRUE(net.consistent(ue));
    }
  }
}

// 2.4.1: GFBR and delay from ran-slot, the error rate from ran-up; the AMF hears of the change.
TEST(Gbr, NotificationsJoinBothSources) {
  Network net;
  TestUe& ue = net.active_ue();
  QosFlowSetup voice = Network::voice(1);
  voice.qos.notification_control = true;
  modify(net, ue, add_flow(1, voice));
  EXPECT_EQ(net.up.commands.back().drb_config.ul_per.averaging_ms, 2000);
  const auto at_slot = [&](L2Event::Type type) {
    net.send_event(ue, type, [](L2Event& event) { event.lcid = 5; });
    net.run();
  };
  at_slot(L2Event::Type::GbrNotFulfilled);
  at_slot(L2Event::Type::GbrNotFulfilled);
  net.send_up_event(ue, UpEvent::Type::UlPerNotFulfilled, 1, 2);
  at_slot(L2Event::Type::GbrFulfilled);
  ASSERT_EQ(net.ngap.notifications.size(), 1U);
  EXPECT_EQ(net.ngap.notifications[0].flows, (std::vector<std::pair<Qfi, bool>>{{1, false}}));
  net.send_up_event(ue, UpEvent::Type::UlPerFulfilled, 1, 2);
  ASSERT_EQ(net.ngap.notifications.size(), 2U);
  EXPECT_EQ(net.ngap.notifications[1].flows, (std::vector<std::pair<Qfi, bool>>{{1, true}}));

  // Without notification control nobody asks.
  modify(net, ue, add_flow(1, Network::voice(2)));
  net.send_event(ue, L2Event::Type::GbrNotFulfilled, [](L2Event& event) { event.lcid = 6; });
  net.run();
  EXPECT_EQ(net.ngap.notifications.size(), 2U);
}

// 2.4.1: the sum of GFBR / rate of the UE stays below 0.7.
TEST(Gbr, AdmissionCountsTheWholeCell) {
  Network net;
  TestUe& a = net.active_ue();
  TestUe& b = net.active_ue();
  const auto rate = [&](TestUe& ue, uint32_t kbps) {
    net.send_event(ue, L2Event::Type::LinkRate,
                   [&](L2Event& event) { event.link_rate = {.dl_kbps = kbps, .ul_kbps = kbps}; });
    net.run();
  };
  rate(a, 10'000);
  rate(b, 1000);  // at the edge of the cell
  const auto call = [&](TestUe& ue, Qfi qfi, uint64_t bits) {
    modify(net, ue, add_flow(1, Network::voice(qfi, bits)));
    return net.ngap.session_modifies.back().sessions.at(0).ok;
  };
  EXPECT_TRUE(call(a, 1, 3'000'000));  // 0.3
  EXPECT_TRUE(call(b, 1, 300'000));    // 0.3
  EXPECT_FALSE(call(b, 2, 200'000));   // 0.2
  EXPECT_EQ(net.ngap.session_modifies.back().sessions[0].cause.value,
            static_cast<uint8_t>(RadioNetworkCause::RadioResourcesNotAvailable));
  EXPECT_TRUE(call(a, 2, 900'000));  // 0.09
  EXPECT_FALSE(call(a, 1, 5'000'000)) << "a change counts only the difference";
  EXPECT_TRUE(call(a, 1, 3'050'000));
  EXPECT_TRUE(net.consistent(a));
  EXPECT_TRUE(net.consistent(b));
}

// TS 38.413 9.3.1.19: a flow of higher priority takes the place of a pre-emptable one.
TEST(Gbr, PreEmptsAFlowOfLowerPriority) {
  Network net;
  TestUe& a = net.active_ue();
  TestUe& b = net.active_ue();
  for (TestUe* const ue : {&a, &b}) {
    net.send_event(*ue, L2Event::Type::LinkRate,
                   [&](L2Event& event) { event.link_rate = {.dl_kbps = 1000, .ul_kbps = 1000}; });
  }
  QosFlowSetup low = Network::voice(1, 300'000);
  low.arp = {.priority = 12, .can_preempt = false, .preemptable = true};
  modify(net, a, add_flow(1, low));
  QosFlowSetup middle = Network::voice(2, 300'000);
  middle.arp = {.priority = 10, .can_preempt = false, .preemptable = true};
  modify(net, a, add_flow(1, middle));
  QosFlowSetup high = Network::voice(1, 300'000);
  high.arp = {.priority = 10, .can_preempt = true, .preemptable = false};
  modify(net, b, add_flow(1, high));
  EXPECT_TRUE(net.ngap.session_modifies.back().sessions.at(0).ok);
  net.pass(20);
  ASSERT_EQ(net.ngap.notifications.size(), 1U);
  EXPECT_EQ(net.ngap.notifications[0].ue, a.key);
  ASSERT_EQ(net.ngap.notifications[0].released.size(), 1U);
  EXPECT_EQ(net.ngap.notifications[0].released[0].qfi, 1) << "the lowest priority goes first";
  EXPECT_EQ(net.ngap.notifications[0].released[0].cause.value,
            static_cast<uint8_t>(RadioNetworkCause::ReleaseDueToPreemption));
  EXPECT_EQ(a.drbs.size(), 2U);
  EXPECT_TRUE(net.consistent(a));
  high.qfi = 3;
  modify(net, b, add_flow(1, high));
  EXPECT_FALSE(net.ngap.session_modifies.back().sessions.at(0).ok) << "priority 10 is not below 10";
}

// 6.7
TEST(Sessions, IntegrityLimitsReachBothThreads) {
  Network net;
  TestUe& ue = net.active_ue();
  SessionSetup session = Network::session(2, {Network::flow(9, 9)});
  session.security = SecurityPolicy{UpPolicy::Required, UpPolicy::Required, 64, 64};
  net.deliver(ue, SessionSetupRequest{{session}, std::nullopt, {}});
  net.run();
  EXPECT_TRUE(net.consistent(ue));
  EXPECT_TRUE(ue.drbs.at(2).integrity);
  EXPECT_EQ(net.up.ue(ue.key).integrity_max_kbps_dl, 64U);
  EXPECT_EQ(net.configs->view(net.slot.ue(ue.key).active).sched.integrity_max_kbps_ul, 64U);
  net.deliver(ue, SessionReleaseCommand{{{2, kNas}}, {}});
  net.run();
  EXPECT_EQ(net.up.ue(ue.key).integrity_max_kbps_dl, 0U);
  EXPECT_EQ(net.configs->view(net.slot.ue(ue.key).active).sched.integrity_max_kbps_ul, 0U);
}

// 6.8.4: UE RADIO CAPABILITY CHECK
TEST(CapabilityCheck, UsesWhatThereIs) {
  Network net;
  net.start();
  TestUe& ue = net.add_ue();
  ue.connect();
  net.run();
  net.deliver(ue, CapabilityCheckRequest{});
  net.run();
  EXPECT_TRUE(net.ngap.capability_checks.empty()) << "not before AS security (TS 33.501 6.5.3)";
  net.context_setup(ue);
  ASSERT_EQ(net.ngap.capability_checks.size(), 1U);
  EXPECT_TRUE(net.ngap.capability_checks[0].second);
  const auto container = [](const Bytes& capability) {
    return encode_radio_capability(std::vector<RatCapability>{{RatCapability::Rat::Nr, capability}})
        .value();
  };
  net.deliver(ue, CapabilityCheckRequest{container(minimal_capability())});
  net.deliver(ue, CapabilityCheckRequest{container(full_capability())});
  net.deliver(ue, CapabilityCheckRequest{{0xFF}});
  ASSERT_EQ(net.ngap.capability_checks.size(), 4U);
  EXPECT_FALSE(net.ngap.capability_checks[1].second);
  EXPECT_TRUE(net.ngap.capability_checks[2].second);
  EXPECT_FALSE(net.ngap.capability_checks[3].second);
}

// 6.8.2 with a UE that has ROHC and a gNB that has a compressor
TEST(Sessions, VoiceWithHeaderCompression) {
  Network::Options options = Network::defaults();
  options.options.header_compression = true;
  Network net(options);
  TestUe& ue = net.active_ue();
  modify(net, ue, add_flow(1, Network::voice(1)));
  const PdcpConfig& pdcp = net.up.ue(ue.key).drbs.at(2).pdcp;
  EXPECT_EQ(pdcp.rohc_max_cid, 15);
  EXPECT_TRUE(pdcp.rohc_rtp && pdcp.rohc_udp);
  EXPECT_TRUE(net.consistent(ue));
}

// --- What does not fit ------------------------------------------------------------------------

TEST(Limits, LongMessages) {
  Network net;
  TestUe& ue = net.active_ue();
  net.deliver(ue, DownlinkNas{Bytes(8900, 1), std::nullopt});
  net.run();
  EXPECT_EQ(ue.nas.back().size(), 8900U);
  net.deliver(ue, DownlinkNas{Bytes(9000, 2), std::nullopt});  // an SDU of PDCP has 9000 octets
  net.deliver(ue, DownlinkNas{{3}, std::nullopt});
  net.run();
  ASSERT_EQ(net.ngap.not_delivered.size(), 1U);
  EXPECT_EQ(net.ngap.not_delivered[0].nas.size(), 9000U);
  EXPECT_EQ(ue.nas.back(), Bytes{3});

  SessionSetup session = Network::session(2, {Network::flow(9, 9)}, Bytes(9000, 4));
  net.deliver(ue, SessionSetupRequest{{session}, std::nullopt, {}});
  net.run();
  EXPECT_FALSE(net.ngap.session_setups.back().sessions.at(0).ok);
  EXPECT_EQ(net.state(ue), UeState::Active);
  EXPECT_TRUE(net.consistent(ue));
  // A release cannot fail, so the connection ends.
  net.set_up_session(ue, 2, {Network::flow(5, 5)});
  net.deliver(ue, SessionReleaseCommand{{{2, kNas}}, Bytes(9000, 5)});
  net.run();
  EXPECT_EQ(net.ngap.release_requests.size(), 1U);
}

// pkt_cp is empty: NAS waits, and a procedure that cannot tell the UE ends.
TEST(Limits, NoBuffers) {
  Network net;
  TestUe& ue = net.active_ue();
  TestUe& other = net.active_ue();
  std::vector<BufferPtr> taken;
  for (BufferPool* const pool : {net.packets.get(), net.large_packets.get()}) {
    for (BufferPtr buffer = pool->try_acquire(); buffer; buffer = pool->try_acquire()) {
      taken.push_back(std::move(buffer));
    }
  }
  net.deliver(ue, DownlinkNas{{1}, std::nullopt});
  net.pass(50);
  EXPECT_NE(ue.nas.back(), Bytes{1});
  net.set_up_session(other, 2, {Network::flow(5, 5)});
  EXPECT_EQ(net.ngap.release_requests.size(), 1U);
  EXPECT_FALSE(net.ngap.session_setups.back().sessions.at(0).ok);
  TestUe& young = net.add_ue();
  young.connect();
  net.run();
  EXPECT_TRUE(young.received.empty());
  taken.clear();
  net.pass(20);
  EXPECT_EQ(ue.nas.back(), Bytes{1});
  net.deliver(other, ContextReleaseCommand{});
  net.pass(1200);
  EXPECT_EQ(net.rrc->ue_count(), 1U);
  EXPECT_TRUE(net.consistent(ue));
}

// The UE acknowledges nothing, and NAS messages pile up. Without the RRCRelease it would stay in
// RRC_CONNECTED until it finds out by itself; the messages that have no place left go back.
TEST(Limits, TheReleaseHasAPlace) {
  for (const size_t count :
       {size_t{4}, size_t{8}, size_t{14}, size_t{15}, size_t{16}, size_t{24}}) {
    SCOPED_TRACE(count);
    Network net;
    TestUe& ue = net.active_ue();
    ue.acknowledges = false;
    const size_t before = ue.nas.size();
    for (size_t i = 0; i < count; ++i) {
      net.deliver(ue, DownlinkNas{{0x7E, static_cast<uint8_t>(i)}, std::nullopt});
    }
    net.run();
    net.deliver(ue, ContextReleaseCommand{});
    net.run();
    EXPECT_EQ(ue.received.back().name, "rrcRelease");
    EXPECT_EQ(ue.nas.size() - before + net.ngap.not_delivered.size(), count);
    EXPECT_EQ(net.ngap.not_delivered.empty(), count <= 15);
    // In their order, and those that went back are the last ones.
    for (size_t i = before; i < ue.nas.size(); ++i) EXPECT_EQ(ue.nas[i].at(1), i - before);
    net.pass(120);
    EXPECT_TRUE(net.empty());
  }
}

// One NAS message in a block of pkt_cp_large waits for the acknowledgement of the one before (9.1).
// What fits into a block of pkt_cp does not wait.
TEST(Limits, TheLongestMessageInASmallBlock) {
  constexpr size_t kLongest = 2304 - 2 - 6 - 4;  // room for PDCP header, its alignment and MAC-I
  size_t small = 0, large = 0;
  for (size_t octets = kLongest - 12; octets <= kLongest; ++octets) {
    Network net;
    TestUe& ue = net.active_ue();
    ue.acknowledges = false;
    for (int i = 0; i < 2; ++i) net.deliver(ue, DownlinkNas{Bytes(octets, 1), std::nullopt});
    net.run();
    const size_t message = ue.last("dlInformationTransfer").size();
    const bool fits = message <= kLongest;
    EXPECT_EQ(ue.count("dlInformationTransfer"), fits ? 2U : 1U) << message;
    ++(fits ? small : large);
  }
  EXPECT_GT(small, 0U);
  EXPECT_GT(large, 0U);
}

// The UE leaves a gap in the order of an SRB. The messages behind it wait in PDCP, 16 large ones or
// 64 others; then nothing can come any more (4.3, 9.3).
TEST(Limits, AGapInAnSrbEndsTheConnection) {
  for (const auto& [octets, limit] : {std::pair<size_t, int>{3000, 16}, {100, 64}}) {
    SCOPED_TRACE(octets);
    Network net;
    TestUe& ue = net.active_ue();
    TestUe& other = net.active_ue();
    net.lose_uplink = true;
    ue.send_nas({1});
    net.lose_uplink = false;
    for (int i = 0; i < limit; ++i) {
      ue.send_nas(Bytes(octets, 2));
      net.run();
    }
    EXPECT_TRUE(net.ngap.release_requests.empty());
    const size_t received = net.ngap.uplink.size();
    for (int i = 0; i < 3; ++i) {
      ue.send_nas(Bytes(octets, 3));
      net.run();
    }
    ASSERT_EQ(net.ngap.release_requests.size(), 1U);
    EXPECT_EQ(net.ngap.release_requests[0].ue, ue.key);
    EXPECT_EQ(net.ngap.release_requests[0].cause.value,
              static_cast<uint8_t>(RadioNetworkCause::FailureInRadioInterfaceProcedure));
    EXPECT_EQ(net.ngap.uplink.size(), received);
    other.send_nas(Bytes(octets, 4));
    net.run();
    EXPECT_EQ(net.ngap.uplink.size(), received + 1);
    net.deliver(ue, ContextReleaseCommand{});
    net.pass(120);
    EXPECT_EQ(net.rrc->ue_count(), 1U);
    EXPECT_TRUE(net.consistent(other));
  }
}

TEST(Limits, ACapabilityCheckIsNotAskedForEver) {
  Network net;
  net.start();
  TestUe& ue = net.add_ue();
  ue.connect();
  net.run();
  for (int i = 0; i < 17; ++i) net.deliver(ue, CapabilityCheckRequest{});
  EXPECT_EQ(net.ngap.release_requests.size(), 1U);
}

}  // namespace
}  // namespace gstack::ran::rrc::test
