#include <gtest/gtest.h>

#include <algorithm>
#include <functional>
#include <utility>
#include <vector>

#include "tests/ran/rrc_ue/network.h"
#include "tests/ran/rrc_ue/uplink.h"

// ran-protocols.md 2.12 and 6.6: a lost radio link is a flag, not a state.
namespace gstack::ran::rrc::test {
namespace {

using enum L2Event::RlfCause;

size_t released_with(const Network& net, RadioNetworkCause cause) {
  return static_cast<size_t>(std::count_if(
      net.ngap.release_requests.begin(), net.ngap.release_requests.end(),
      [&](const auto& request) { return request.cause.value == static_cast<uint8_t>(cause); }));
}

TEST(LostLink, AUeThatIsNotHeardFromIsReleased) {
  Network net;
  TestUe& ue = net.active_ue();
  net.fail_link(ue, Dtx);
  EXPECT_EQ(net.state(ue), UeState::Active);
  net.pass(4990);  // T310 + T311 + 1 s
  EXPECT_TRUE(net.ngap.release_requests.empty());
  net.pass(30);
  EXPECT_EQ(released_with(net, RadioNetworkCause::RadioConnectionWithUeLost), 1U);
  net.deliver(ue, ContextReleaseCommand{});
  net.run();
  EXPECT_TRUE(net.empty()) << "nobody listens to an RRCRelease";
}

TEST(LostLink, RequestsWaitAndNothingIsSent) {
  Network net;
  TestUe& ue = net.active_ue();
  net.fail_link(ue, TimingAlignment);
  const size_t messages = ue.received.size();
  net.deliver(ue, DownlinkNas{{1}, std::nullopt});
  net.set_up_session(ue, 2, {Network::flow(5, 5)});
  net.deliver(ue, DownlinkNas{{2}, std::nullopt});
  net.pass(3000);
  EXPECT_EQ(net.state(ue), UeState::Active);
  EXPECT_EQ(net.slot.ue(ue.key).prepared, kNoUeConfig) << "no RRC procedure starts";
  EXPECT_EQ(ue.received.size(), messages);
  net.slot.send_c_rnti(ue.c_rnti);  // the answer to a PDCCH order
  net.run();
  EXPECT_EQ(ue.nas, (std::vector<Bytes>{{0x7E, 1}, {1}, {0x7E, 2}, {2}}));
  EXPECT_EQ(net.ngap.open_requests(ue.key), 0U);
  EXPECT_EQ(ue.drbs.size(), 2U);
  EXPECT_TRUE(net.consistent(ue));
  net.pass(6000);
  EXPECT_TRUE(net.ngap.release_requests.empty()) << "the 5 s do not go on";
}

// The guard time stands still, so that the UE has its 5 s; then it starts again.
TEST(LostLink, AProcedureGoesOnWhereItWas) {
  Network net;
  TestUe& ue = net.active_ue();
  ue.mode = Answer::Held;
  net.set_up_session(ue, 2, {Network::flow(5, 5)});
  EXPECT_EQ(net.state(ue), UeState::ReconfigPending);
  net.pass(900);
  net.fail_link(ue, Dtx);
  net.pass(4000);
  EXPECT_EQ(net.state(ue), UeState::ReconfigPending);
  EXPECT_TRUE(net.ngap.release_requests.empty());
  net.slot.send_c_rnti(ue.c_rnti);
  net.run();
  net.pass(900);
  EXPECT_TRUE(net.ngap.release_requests.empty());
  ue.mode = Answer::AtOnce;
  ue.answer();
  net.run();
  EXPECT_EQ(net.state(ue), UeState::Active);
  EXPECT_TRUE(net.ngap.session_setups.back().sessions.at(0).ok);
  EXPECT_EQ(ue.count("rrcReconfiguration"), 3U) << "the UL resources again (2.6)";
  EXPECT_TRUE(net.consistent(ue));
}

// Then it is a whole second again, also for a UE that is there but does not answer.
TEST(LostLink, TheGuardTimeStartsAgainWithTheRecovery) {
  Network net;
  TestUe& ue = net.active_ue();
  ue.mode = Answer::Held;
  net.set_up_session(ue, 2, {Network::flow(5, 5)});
  net.pass(900);
  net.fail_link(ue, Dtx);
  net.pass(2000);
  net.slot.send_c_rnti(ue.c_rnti);
  net.pass(980);
  EXPECT_TRUE(net.ngap.release_requests.empty());
  net.pass(40);
  EXPECT_EQ(net.ngap.release_requests.size(), 1U);
}

TEST(LostLink, WithoutALossTheGuardTimeEndsTheConnection) {
  Network net;
  TestUe& ue = net.active_ue();
  ue.mode = Answer::Held;
  net.set_up_session(ue, 2, {Network::flow(5, 5)});
  net.pass(990);
  EXPECT_TRUE(net.ngap.release_requests.empty());
  net.pass(30);
  EXPECT_EQ(released_with(net, RadioNetworkCause::FailureInRadioInterfaceProcedure), 1U);
  EXPECT_FALSE(net.ngap.session_setups.back().sessions.at(0).ok);
  EXPECT_EQ(net.ngap.open_requests(ue.key), 0U);
  // The answer is too late.
  ue.mode = Answer::AtOnce;
  ue.answer();
  net.run();
  EXPECT_EQ(net.ngap.session_setups.size(), 2U);
  net.deliver(ue, ContextReleaseCommand{});
  net.run();
  EXPECT_EQ(ue.received.back().name, "rrcRelease") << "it may still listen";
  EXPECT_TRUE(net.empty());
}

// Losses that repeat do not keep a procedure open for ever: 10 s in all.
TEST(LostLink, AProcedureHasTenSeconds) {
  Network net;
  TestUe& ue = net.active_ue();
  ue.mode = Answer::Held;
  net.set_up_session(ue, 2, {Network::flow(5, 5)});
  uint32_t passed = 0;
  while (net.ngap.release_requests.empty() && passed < 20'000) {
    net.fail_link(ue, Dtx);
    net.pass(1500);
    net.slot.send_c_rnti(ue.c_rnti);
    net.run();
    net.pass(500);
    passed += 2000;
  }
  EXPECT_GE(passed, 10'000U);
  EXPECT_LE(passed, 12'000U);
  EXPECT_FALSE(net.ngap.session_setups.back().sessions.at(0).ok);
}

// ran-slot hands the UE over with the answer that it was waiting for (10.2).
TEST(LostLink, AnAnswerThatComesWithTheRecoveryCounts) {
  Network net;
  TestUe& ue = net.active_ue();
  ue.mode = Answer::Held;
  net.set_up_session(ue, 2, {Network::flow(5, 5)});
  net.fail_link(ue, Dtx);
  ue.mode = Answer::AtOnce;
  ue.answer();  // on the grant for its SR
  net.run();
  EXPECT_EQ(net.state(ue), UeState::Active);
  EXPECT_TRUE(net.consistent(ue));
}

// In every state the flag is only a flag.
TEST(LostLink, StatesStayAsTheyAre) {
  const std::vector<std::pair<UeState, std::function<TestUe&(Network&)>>> states{
      {UeState::SetupSent,
       [](Network& net) -> TestUe& {
         TestUe& ue = net.add_ue();
         ue.mode = Answer::Held;
         ue.connect();
         net.run();
         return ue;
       }},
      {UeState::Connected,
       [](Network& net) -> TestUe& {
         TestUe& ue = net.add_ue();
         ue.connect();
         net.run();
         ue.mode = Answer::Held;
         return ue;
       }},
      {UeState::SecurityPending,
       [](Network& net) -> TestUe& {
         TestUe& ue = net.add_ue();
         ue.mode = Answer::Held;
         ue.connect();
         net.run();
         ue.answer();
         net.run();
         net.context_setup(ue);
         return ue;
       }},
      {UeState::CapabilityPending,
       [](Network& net) -> TestUe& {
         TestUe& ue = net.add_ue();
         ue.mode = Answer::Held;
         ue.connect();
         net.run();
         ue.answer();
         net.run();
         net.context_setup(ue);
         ue.answer();
         net.run();
         return ue;
       }},
      {UeState::ReconfigPending, [](Network& net) -> TestUe& {
         TestUe& ue = net.active_ue();
         ue.mode = Answer::Held;
         net.set_up_session(ue, 2, {Network::flow(5, 5)});
         return ue;
       }}};
  for (const auto& [state, reach] : states) {
    SCOPED_TRACE(static_cast<int>(state));
    Network net;
    net.start();
    TestUe& ue = reach(net);
    ASSERT_EQ(net.state(ue), state);
    net.fail_link(ue, Dtx);
    net.pass(4500);
    EXPECT_EQ(net.state(ue), state) << "the guard time stands still";
    net.slot.send_c_rnti(ue.c_rnti);
    ue.mode = Answer::AtOnce;
    if (ue.held) ue.answer();
    net.run();
    if (state == UeState::SetupSent || state == UeState::Connected) {
      EXPECT_EQ(net.state(ue), UeState::Connected);
      net.context_setup(ue);
    }
    net.set_up_session(ue, 7, {Network::flow(9, 9)});
    EXPECT_EQ(net.state(ue), UeState::Active);
    EXPECT_TRUE(net.consistent(ue));
    net.fail_link(ue, Dtx);
    net.pass(6000);
    EXPECT_EQ(net.ngap.release_requests.size(), 1U);
  }
}

// 6.4: 100 ms are 100 ms.
// ran-slot reports the loss before it reads the QuiesceBearers that ends it. No RadioLinkRecovered
// follows, so a flag would end a connection that is in order after 5 s.
TEST(LostLink, AFailureFromBeforeAReestablishmentIsDropped) {
  Network net;
  TestUe& ue = net.active_ue();
  for (const L2Event::RlfCause cause : {Dtx, TimingAlignment, RlcMaxRetx}) {
    ue.reestablish();
    net.run_cp();
    net.fail_link(ue, cause);
    EXPECT_TRUE(net.consistent(ue));
    net.deliver(ue, DownlinkNas{{0x51}, std::nullopt});
    net.run();
    EXPECT_EQ(ue.nas.back(), Bytes{0x51}) << "the link is there";
    ue.nas.clear();
    net.pass(5100);
    EXPECT_TRUE(net.ngap.release_requests.empty());
    // One of the present epoch counts.
    net.fail_link(ue, cause);
    net.deliver(ue, DownlinkNas{{0x52}, std::nullopt});
    net.run();
    EXPECT_TRUE(ue.nas.empty());
    ue.reestablish();
    net.run();
    EXPECT_EQ(ue.nas, std::vector<Bytes>{{0x52}});
  }
}

// The epoch goes round (9.5).
TEST(LostLink, AFailureIsOlderAlsoAfterTheEpochHasGoneRound) {
  Network net;
  TestUe& ue = net.active_ue();
  const auto fail_with = [&](int behind) {
    L2Event event{};
    event.type = L2Event::Type::RadioLinkFailure;
    event.ue = ue.key;
    const int epoch = net.slot.ue(ue.key).bearers.at(1).epoch - behind;
    event.rlf = {.cause = Dtx, .lcid = 0, .epoch = static_cast<uint16_t>(epoch)};
    net.rrc->on_l2(event);
    net.deliver(ue, DownlinkNas{{0x53}, std::nullopt});
    net.run();
    return ue.nas.back() != Bytes{0x53};
  };
  EXPECT_FALSE(fail_with(1));
  ue.nas.push_back({});
  EXPECT_FALSE(fail_with(3)) << "65534 comes before 1";
  ue.nas.push_back({});
  EXPECT_TRUE(fail_with(0));
}

// StopCell ends every link, and what ran-slot has written before it read that does not change it.
TEST(LostLink, WhatIsFromBeforeTheEndOfTheCellIsDropped) {
  Network net;
  TestUe& ue = net.active_ue();
  TestUe& other = net.active_ue();
  net.fail_link(ue, Dtx);
  net.pass(1000);
  net.slot.send_c_rnti(ue.c_rnti);  // RadioLinkRecovered
  net.send_event(other, L2Event::Type::RadioLinkFailure,
                 [](L2Event& event) { event.rlf = {.cause = Dtx, .lcid = 0, .epoch = 0}; });
  net.rrc->set_radio(false);
  net.run();
  net.rrc->set_radio(true);
  net.run();
  ASSERT_TRUE(net.slot.cell_running());
  for (TestUe* const each : {&ue, &other}) {
    const size_t messages = net.slot.ue(each->key).bearers.at(1).held.size();
    net.deliver(*each, DownlinkNas{{0x54}, std::nullopt});
    net.run();
    EXPECT_EQ(net.slot.ue(each->key).bearers.at(1).held.size(), messages);
    EXPECT_TRUE(net.slot.ue(each->key).bearers.at(2).held.empty()) << "nothing is sent to it";
  }
  net.pass(3900);
  EXPECT_TRUE(net.ngap.release_requests.empty());
  other.reestablish();
  net.run();
  EXPECT_EQ(other.nas.back(), Bytes{0x54});
  EXPECT_TRUE(net.consistent(other));
  net.pass(200);
  EXPECT_EQ(released_with(net, RadioNetworkCause::RadioConnectionWithUeLost), 1U)
      << "5 s after the first loss";
  EXPECT_EQ(net.ngap.release_requests.at(0).ue, ue.key);
}

// Its random access has ended with the cell. An answer would start the guard time of 1 s, but the
// UE looks for the cell for 3 s.
TEST(LostLink, ARequestFromBeforeTheEndOfTheCellIsDropped) {
  Network net;
  TestUe& ue = net.active_ue();
  TestUe& young = net.add_ue();
  ue.reestablish();
  young.connect();
  net.rrc->set_radio(false);
  net.run();
  EXPECT_EQ(net.rrc->ue_count(), 1U);
  EXPECT_EQ(ue.count("rrcReestablishment"), 0U);
  net.pass(2500);
  net.rrc->set_radio(true);
  net.run();
  ue.reestablish();
  young.connect();
  net.run();
  EXPECT_TRUE(net.consistent(ue));
  EXPECT_EQ(net.state(young), UeState::Connected);
}

TEST(LostLink, AReleaseDoesNotWait) {
  Network net;
  TestUe& ue = net.active_ue();
  ue.acknowledges = false;
  net.deliver(ue, ContextReleaseCommand{});
  net.run();
  net.fail_link(ue, Dtx);
  net.pass(120);
  EXPECT_TRUE(net.empty());
}

// 5 s are over; what was asked for meanwhile fails in the order of the requests.
TEST(LostLink, WhatWaitedFailsInItsOrder) {
  Network net;
  TestUe& ue = net.active_ue();
  net.fail_link(ue, RlcMaxRetx);
  net.set_up_session(ue, 2, {Network::flow(5, 5)});
  net.set_up_session(ue, 3, {Network::flow(5, 5)});
  net.deliver(ue, DownlinkNas{{1, 2, 3}, std::nullopt});
  SessionModify change{};
  change.id = 1;
  change.add_or_modify = {Network::voice(1)};
  net.deliver(ue, SessionModifyRequest{{change}});
  net.deliver(ue,
              ContextModificationRequest{KeyOctets{}, std::nullopt, std::nullopt, std::nullopt});
  net.pass(5020);
  ASSERT_EQ(net.ngap.session_setups.size(), 3U);
  EXPECT_EQ(net.ngap.session_setups[1].sessions.at(0).id, 2);
  EXPECT_EQ(net.ngap.session_setups[2].sessions.at(0).id, 3);
  EXPECT_FALSE(net.ngap.session_setups[2].sessions.at(0).ok);
  EXPECT_FALSE(net.ngap.session_modifies.at(0).sessions.at(0).ok);
  EXPECT_FALSE(net.ngap.context_modifications.at(0).ok);
  ASSERT_EQ(net.ngap.not_delivered.size(), 1U);  // TS 38.413 8.6.4
  EXPECT_EQ(net.ngap.not_delivered[0].nas, (Bytes{1, 2, 3}));
  EXPECT_EQ(net.ngap.open_requests(ue.key), 0U);
  // And what comes while the AMF makes up its mind
  net.set_up_session(ue, 4, {Network::flow(5, 5)});
  EXPECT_FALSE(net.ngap.session_setups.at(3).sessions.at(0).ok);
  net.deliver(ue, ContextReleaseCommand{});
  net.run();
  EXPECT_TRUE(net.empty());
}

// TS 38.413 8.6.4: nobody knows whether the UE has got what it has not acknowledged.
TEST(LostLink, WhatWasNotAcknowledgedGoesBack) {
  Network net;
  TestUe& ue = net.active_ue();
  net.deliver(ue, DownlinkNas{{0x7E, 1}, std::nullopt});
  net.run();
  ue.acknowledges = false;
  for (uint8_t i = 2; i <= 4; ++i) net.deliver(ue, DownlinkNas{{0x7E, i}, std::nullopt});
  net.run();
  net.fail_link(ue, RlcMaxRetx);
  net.pass(5020);
  ASSERT_EQ(net.ngap.not_delivered.size(), 3U);
  for (uint8_t i = 0; i < 3; ++i) {
    EXPECT_EQ(net.ngap.not_delivered[i].nas, (Bytes{0x7E, static_cast<uint8_t>(i + 2)}));
  }
}

// A UE that does not acknowledge holds a few buffers and no more; the others are served.
TEST(LostLink, ASilentUeCannotTakeTheBuffersOfTheOthers) {
  Network::Options options = Network::defaults();
  options.blocks = 128;
  Network net(options);
  TestUe& silent = net.active_ue();
  TestUe& other = net.active_ue();
  silent.acknowledges = false;
  for (int i = 0; i < 300; ++i) {
    net.deliver(silent, DownlinkNas{Bytes(100, static_cast<uint8_t>(i)), std::nullopt});
    net.deliver(other, DownlinkNas{Bytes(100, static_cast<uint8_t>(i)), std::nullopt});
    net.run();
  }
  EXPECT_LT(silent.nas.size(), 20U);
  EXPECT_EQ(other.nas.size(), 301U);
  EXPECT_GT(net.ngap.not_delivered.size(), 200U);
  EXPECT_EQ(silent.nas.size() + net.ngap.not_delivered.size() + 16, 301U)
      << "the rest waits, up to the length of the queue";
  silent.acknowledges = true;
  net.slot.acknowledge_srb(silent.key, 2);
  net.run();
  EXPECT_EQ(silent.nas.size() + net.ngap.not_delivered.size(), 301U);
}

// Of the large ones it gets one at a time (9.1).
TEST(LostLink, ASilentUeHoldsOneLargeBuffer) {
  Network net;
  TestUe& silent = net.active_ue();
  silent.acknowledges = false;
  for (const uint8_t text : {uint8_t{1}, uint8_t{2}, uint8_t{3}}) {
    net.deliver(silent, DownlinkNas{Bytes(3000, text), std::nullopt});
  }
  net.run();
  EXPECT_EQ(silent.nas.back(), Bytes(3000, 1));
  silent.acknowledges = true;
  net.slot.acknowledge_srb(silent.key, 2);
  net.run();
  EXPECT_EQ(silent.nas,
            (std::vector<Bytes>{{0x7E, 1}, Bytes(3000, 1), Bytes(3000, 2), Bytes(3000, 3)}));
  EXPECT_TRUE(net.ngap.not_delivered.empty());
}

TEST(LostLink, AnAmfThatDoesNotWaitLosesTheUe) {
  Network net;
  TestUe& ue = net.active_ue();
  net.fail_link(ue, Dtx);
  for (PduSessionId id = 2; id < 20; ++id) {
    net.deliver(ue, SessionSetupRequest{{Network::session(id, {Network::flow(9, 9)})}, {}, {}});
  }
  net.run();
  EXPECT_EQ(net.ngap.open_requests(ue.key), 0U);
  EXPECT_EQ(net.ngap.release_requests.size(), 1U);
}

// 2.6: SR, CSI and SRS resources come back with an RRCReconfiguration.
TEST(UlResources, AreGivenBack) {
  Network net;
  TestUe& ue = net.active_ue();
  const size_t before = net.slot.commands.size();
  net.slot.send_c_rnti(ue.c_rnti);
  net.run();
  EXPECT_EQ(ue.count("rrcReconfiguration"), 2U);
  EXPECT_EQ(net.l2_commands_since(before),
            (std::vector<L2Command::Type>{L2Command::Type::ReconfigureUe,
                                          L2Command::Type::ActivateConfig}));
  EXPECT_TRUE(net.consistent(ue));

  // Also before AS security
  TestUe& young = net.add_ue();
  young.connect();
  net.run();
  net.slot.send_c_rnti(young.c_rnti);
  net.run();
  EXPECT_EQ(young.count("rrcReconfiguration"), 1U);
  EXPECT_EQ(net.state(young), UeState::Connected);
  net.context_setup(young);
  EXPECT_EQ(net.state(young), UeState::Secured);
}

TEST(UlResources, GoWithARequestThatWaits) {
  Network net;
  TestUe& ue = net.active_ue();
  net.fail_link(ue, TimingAlignment);
  net.set_up_session(ue, 2, {Network::flow(5, 5)});
  net.slot.send_c_rnti(ue.c_rnti);
  net.run();
  EXPECT_EQ(net.state(ue), UeState::Active);
  EXPECT_TRUE(net.consistent(ue));
  EXPECT_LE(ue.count("rrcReconfiguration"), 3U);
}

// 6.4
TEST(Inactivity, EndsTheConnection) {
  Network net;
  TestUe& ue = net.active_ue();
  net.pass(10'100);
  EXPECT_TRUE(net.ngap.release_requests.empty()) << "ran-up counts the data";
  net.send_up_event(ue, UpEvent::Type::Activity, 0, 0, 9000);
  EXPECT_TRUE(net.ngap.release_requests.empty());
  net.send_up_event(ue, UpEvent::Type::Activity, 0, 0, 10'000);
  EXPECT_EQ(released_with(net, RadioNetworkCause::UserInactivity), 1U);
  net.send_up_event(ue, UpEvent::Type::Activity, 0, 0, 11'000);
  EXPECT_EQ(net.ngap.release_requests.size(), 1U) << "asked for once";

  TestUe& calling = net.active_ue();
  SessionModify call{};
  call.id = 1;
  call.add_or_modify = {Network::voice(1)};
  net.deliver(calling, SessionModifyRequest{{call}});
  net.pass(11'000);
  net.send_up_event(calling, UpEvent::Type::Activity, 0, 0, 11'000);
  EXPECT_EQ(net.ngap.release_requests.size(), 1U) << "a call may be silent";

  // Signalling is activity too.
  TestUe& talking = net.active_ue();
  net.pass(5000);
  talking.send_nas({1});
  net.run();
  net.pass(6000);
  net.send_up_event(talking, UpEvent::Type::Activity, 0, 0, 11'000);
  EXPECT_EQ(net.ngap.release_requests.size(), 1U);
}

TEST(Inactivity, AlsoWithoutASession) {
  Network net;
  net.start();
  TestUe& ue = net.add_ue();
  net.secure(ue);
  net.pass(9900);
  EXPECT_TRUE(net.ngap.release_requests.empty());
  net.pass(200);
  EXPECT_EQ(released_with(net, RadioNetworkCause::UserInactivity), 1U);
}

}  // namespace
}  // namespace gstack::ran::rrc::test
