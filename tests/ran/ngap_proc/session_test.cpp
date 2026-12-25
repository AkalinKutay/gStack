// PDU sessions (TS 38.413 V17.15.0 8.2.1-8.2.4).

#include "tests/ran/ngap_proc/support.h"

namespace gstack::ran::ngap::test {
namespace {

class NgapSessions : public NgapTest {
 protected:
  NgapSessions() {
    amf.listen();
    set_up_ng();
  }
  Pdu setup(UeKey ue, const std::vector<SessionItem>& sessions,
            const std::optional<Octets>& message = {}) const {
    std::vector<Ie> ies;
    if (message) ies.push_back({ie::kNasPdu, kReject, nas(*message)});
    ies.push_back({ie::kSessionsSetup, kReject, sessions_to_set_up(sessions)});
    return about(ue, kInitiating, procedure::kSessionSetup, kReject, ies);
  }
  Pdu modify(UeKey ue, const std::vector<SessionItem>& sessions,
             std::optional<Slice> slice = {}) const {
    return about(ue, kInitiating, procedure::kSessionModify, kReject,
                 {{ie::kSessionsModify, kReject, sessions_to_modify(sessions, slice)}});
  }
  // The gNB's answers; the lists are left out if they are empty.
  using Transfers = std::vector<std::pair<unsigned, Octets>>;
  Pdu setup_response(UeKey ue, const Transfers& done, const Transfers& failed) const {
    return response(ue, procedure::kSessionSetup, ie::kSessionsSet, done, ie::kSessionsFailedSetup,
                    failed);
  }
  Pdu modify_response(UeKey ue, const Transfers& done, const Transfers& failed) const {
    return response(ue, procedure::kSessionModify, ie::kSessionsModified, done,
                    ie::kSessionsFailedModify, failed);
  }
  // Sends the request to modify session 1 and has RRC carry it out.
  void change(UeKey ue, const Octets& transfer) {
    amf_sends(ue, modify(ue, {{1, transfer}}));
    rrc_gets<SessionModifyRequest>();
    rrc.answer_next();
  }
  // Sessions 1 and 2, each with flow 1
  UeKey make_active_with_two(uint16_t index) {
    const UeKey ue = make_active(index, 1);
    amf_sends(ue, setup(ue, {{2, setup_request_transfer(1)}}));
    rrc_gets<SessionSetupRequest>();
    rrc.answer_next();
    EXPECT_EQ(next(stream_of(ue)).procedure, procedure::kSessionSetup);
    return ue;
  }
  // Two sessions with the same identifier: decode() refuses them, and RRC hears nothing.
  static std::vector<SessionItem> twice(unsigned id, const Octets& transfer) {
    return {{id, transfer}, {id, transfer}};
  }

 private:
  Pdu response(UeKey ue, uint8_t code, unsigned done_id, const Transfers& done, unsigned failed_id,
               const Transfers& failed) const {
    std::vector<Ie> ies;
    if (!done.empty()) ies.push_back({done_id, kIgnore, session_list(done)});
    if (!failed.empty()) ies.push_back({failed_id, kIgnore, session_list(failed)});
    ies.push_back({ie::kLocation, kIgnore, location()});
    return answer(ue, kSuccessful, code, kIgnore, ies);
  }
};

// --- Setup (8.2.1) ----------------------------------------------------------------------------

TEST_F(NgapSessions, Setup) {
  const UeKey ue = make_active(0);
  amf_sends(ue, setup(ue, {{5, setup_request_transfer(9), Octets{0x7E, 0x03}}}, Octets{0x7E}));
  const auto& request = rrc_gets<SessionSetupRequest>();
  EXPECT_EQ(rrc.from_ngap.back().ue, ue);
  EXPECT_EQ(request.nas, (Octets{0x7E}));
  ASSERT_EQ(request.sessions.size(), 1U);
  const SessionSetup& session = request.sessions[0];
  EXPECT_EQ(session.id, 5);
  EXPECT_EQ(session.nas, (Octets{0x7E, 0x03}));
  EXPECT_EQ(session.ul.teid, 0x01020304U);
  ASSERT_EQ(session.flows.size(), 1U);
  EXPECT_EQ(session.flows[0].qfi, 9);
  EXPECT_EQ(session.flows[0].arp.priority, 8);
  expect_silence();
  rrc.answer_next();
  EXPECT_EQ(next(stream_of(ue)), setup_response(ue, {{5, setup_response_transfer(1, {9})}}, {}));
}

TEST_F(NgapSessions, SetupInTheContext) {
  const UeKey ue = attach(0);
  const Octets sessions = sessions_to_set_up({{1, setup_request_transfer(1)},
                                              {2, setup_request_transfer(2)},
                                              {2, setup_request_transfer(2)}});
  amf_sends(ue, context_setup_request(ue, {}, sessions));
  EXPECT_EQ(rrc_gets<ContextSetupRequest>().sessions.size(), 1U);
  rrc.answer_next();
  EXPECT_EQ(next(stream_of(ue)),
            answer(ue, kSuccessful, procedure::kInitialContextSetup, kIgnore,
                   {{ie::kSessionsSetInContext, kIgnore,
                     session_list({{1, setup_response_transfer(1, {1})}})},
                    {ie::kSessionsFailedSetupInContext, kIgnore,
                     session_list({{2, unsuccessful_transfer(kSessionTwice)}})}}));
}

// One session fails in RRC, one in the codec, one works.
TEST_F(NgapSessions, SetupFailsInPart) {
  const UeKey ue = make_active(0, 1);
  const Octets transfer = setup_request_transfer(1);
  amf_sends(ue, setup(ue, {{1, transfer}, {2, transfer}, {3, transfer}, {3, transfer}}));
  EXPECT_EQ(rrc_gets<SessionSetupRequest>().sessions.size(), 2U);
  rrc.answer_next();
  EXPECT_EQ(next(stream_of(ue)), setup_response(ue, {{2, setup_response_transfer(2, {1})}},
                                                {{1, unsuccessful_transfer(kSessionTwice)},
                                                 {3, unsuccessful_transfer(kSessionTwice)}}));
}

TEST_F(NgapSessions, SetupOfNothing) {
  const UeKey ue = make_active(0);
  const Octets transfer = setup_request_transfer(1);
  amf_sends(ue, setup(ue, {{3, transfer}, {3, transfer}}));
  const Pdu response = setup_response(ue, {}, {{3, unsuccessful_transfer(kSessionTwice)}});
  EXPECT_EQ(next(stream_of(ue)), response);
  expect_silence();
  EXPECT_EQ(count<SessionSetupRequest>() + count<DownlinkNas>(), 0U);
  // The NAS message outside of the list goes to the UE all the same (8.2.1.2).
  amf_sends(ue, setup(ue, {{3, transfer}, {3, transfer}}, Octets{0x7E, 0x01}));
  EXPECT_EQ(next(stream_of(ue)), response);
  EXPECT_EQ(rrc_gets<DownlinkNas>().nas, (Octets{0x7E, 0x01}));
}

TEST_F(NgapSessions, WithoutAContext) {
  const UeKey ue = attach(0);
  const auto without_location = [](Pdu pdu) {
    pdu.ies.pop_back();
    return pdu;
  };
  const Octets failed = unsuccessful_transfer(kIncompatibleState);
  amf_sends(ue, setup(ue, {{1, setup_request_transfer(1)}}));
  EXPECT_EQ(next(stream_of(ue)), without_location(setup_response(ue, {}, {{1, failed}})));
  amf_sends(ue, modify(ue, {{1, modify_request_transfer({1}, {}, {})}}));
  EXPECT_EQ(next(stream_of(ue)), without_location(modify_response(ue, {}, {{1, failed}})));
  amf_sends(ue, about(ue, kInitiating, procedure::kSessionRelease, kReject,
                      {{ie::kSessionsRelease, kReject,
                        session_list({{1, cause_transfer(kNasNormalRelease)}})}}));
  EXPECT_EQ(next(stream_of(ue)),
            error_indication(amf_id_of(ue), ran_id_of(ue), kIncompatibleState,
                             Diagnostics{procedure::kSessionRelease, 0, {}, {}}));
  expect_silence();
  EXPECT_EQ(rrc.from_ngap.size(), 1U);
}

// A session that RRC could not set up is not there: RRC refuses what comes for it.
TEST_F(NgapSessions, FailedSetupLeavesNoSession) {
  const UeKey ue = make_active(0);
  amf_sends(ue, setup(ue, {{2, setup_request_transfer(1)}}));
  rrc_gets<SessionSetupRequest>();
  const SessionResult result = failed_session(2, {NgapCause::Group::RadioNetwork, 22});
  rrc.call([&](INgap& to) { to.session_setup_result({.ue = ue, .sessions = {result}}); });
  EXPECT_EQ(next(stream_of(ue)),
            setup_response(ue, {}, {{2, unsuccessful_transfer(kNoRadioResources)}}));
  amf_sends(ue, modify(ue, {{2, modify_request_transfer({}, {7}, {})}}));
  rrc_gets<SessionModifyRequest>();
  const SessionResult unknown = failed_session(2, {NgapCause::Group::RadioNetwork, 26});
  rrc.call([&](INgap& to) { to.session_modify_result({.ue = ue, .sessions = {unknown}}); });
  EXPECT_EQ(next(stream_of(ue)),
            modify_response(ue, {}, {{2, unsuccessful_transfer(kUnknownSession)}}));
}

// --- Release (8.2.2) --------------------------------------------------------------------------

TEST_F(NgapSessions, Release) {
  const UeKey ue = make_active(0, 1);
  const Octets transfer = cause_transfer(kNasNormalRelease);
  // The UE does not have session 9.
  amf_sends(ue,
            about(ue, kInitiating, procedure::kSessionRelease, kReject,
                  {{ie::kNasPdu, kIgnore, nas({0x7E, 0x04})},
                   {ie::kSessionsRelease, kReject, session_list({{1, transfer}, {9, transfer}})}}));
  const auto& command = rrc_gets<SessionReleaseCommand>();
  EXPECT_EQ(command.nas, (Octets{0x7E, 0x04}));
  EXPECT_EQ(command.sessions.size(), 2U);
  expect_silence();
  rrc.answer_next();
  EXPECT_EQ(next(stream_of(ue)),
            answer(ue, kSuccessful, procedure::kSessionRelease, kIgnore,
                   {{ie::kSessionsReleased, kIgnore, session_list({{1, {0x00}}, {9, {0x00}}})},
                    {ie::kLocation, kIgnore, location()}}));
  // Its flows are gone with it: now the session is what RRC does not know.
  amf_sends(ue, modify(ue, {{1, modify_request_transfer({}, {7}, {})}}));
  rrc_gets<SessionModifyRequest>();
  rrc.answer_next();
  EXPECT_EQ(next(stream_of(ue)),
            modify_response(ue, {}, {{1, unsuccessful_transfer(kUnknownSession)}}));
  // The identifier is free again (8.2.2.2).
  amf_sends(ue, setup(ue, {{1, setup_request_transfer(1)}}));
  rrc_gets<SessionSetupRequest>();
  rrc.answer_next();
  EXPECT_EQ(next(stream_of(ue)), setup_response(ue, {{1, setup_response_transfer(2, {1})}}, {}));
}

// --- Modify (8.2.3) ---------------------------------------------------------------------------

TEST_F(NgapSessions, ModifyAddsAndReleasesFlows) {
  const UeKey ue = make_active(0, 1);
  amf_sends(ue, modify(ue, {{1, modify_request_transfer({2}, {}, {1}), Octets{0x7E, 0x05}}}));
  const auto& request = rrc_gets<SessionModifyRequest>();
  ASSERT_EQ(request.sessions.size(), 1U);
  EXPECT_EQ(request.sessions[0].nas, (Octets{0x7E, 0x05}));
  EXPECT_EQ(request.sessions[0].add_or_modify.at(0).qfi, 2);
  EXPECT_EQ(request.sessions[0].release.at(0).qfi, 1);
  expect_silence();
  rrc.answer_next();
  EXPECT_EQ(next(stream_of(ue)), modify_response(ue, {{1, modify_response_transfer({2})}}, {}));
}

// NGAP knows the flows of the session from what RRC has reported.
TEST_F(NgapSessions, FlowsWithoutQosParameters) {
  const UeKey ue = make_active(0, 1);  // with flow 1
  change(ue, modify_request_transfer({2}, {1, 3}, {}));
  EXPECT_EQ(next(stream_of(ue)),
            modify_response(ue, {{1, modify_response_transfer({2, 1}, {{3, kUnknownFlow}})}}, {}));
  change(ue, modify_request_transfer({}, {1, 2}, {}));
  EXPECT_EQ(next(stream_of(ue)), modify_response(ue, {{1, modify_response_transfer({1, 2})}}, {}));
  change(ue, modify_request_transfer({}, {2}, {1}));
  EXPECT_EQ(next(stream_of(ue)), modify_response(ue, {{1, modify_response_transfer({2})}}, {}));
  change(ue, modify_request_transfer({4}, {1}, {}));  // released before
  EXPECT_EQ(next(stream_of(ue)),
            modify_response(ue, {{1, modify_response_transfer({4}, {{1, kUnknownFlow}})}}, {}));
}

// 8.2.3.2: with nothing done for it the session has failed, and its NAS message is not delivered.
TEST_F(NgapSessions, ModifyWithNothingToDo) {
  const UeKey ue = make_active(0, 1);
  const SessionItem impossible{1, modify_request_transfer({}, {7}, {}), Octets{0x7E, 0x05}};
  amf_sends(ue, modify(ue, {impossible}));
  const std::pair<unsigned, Octets> failed{1, unsuccessful_transfer(kUnknownFlow)};
  EXPECT_EQ(next(stream_of(ue)), modify_response(ue, {}, {failed}));
  expect_silence();
  EXPECT_EQ(count<SessionModifyRequest>(), 0U);

  // RRC hears only of the other session, which does not exist.
  amf_sends(ue, modify(ue, {impossible, {2, modify_request_transfer({}, {7}, {})}}));
  const auto& request = rrc_gets<SessionModifyRequest>();
  ASSERT_EQ(request.sessions.size(), 1U);
  EXPECT_EQ(request.sessions[0].id, 2);
  rrc.answer_next();
  EXPECT_EQ(next(stream_of(ue)),
            modify_response(ue, {}, {{2, unsuccessful_transfer(kUnknownSession)}, failed}));
}

// Something else is asked for, too: the session has not failed.
TEST_F(NgapSessions, UnknownFlowIsNotAll) {
  const UeKey ue = make_active(0, 1);
  Per tunnels;  // one, with its UL and its DL end
  tunnels.bits(0, 2).bits(0, 2);
  put(tunnels, Tunnel{{10, 1, 2, 3}, 9});
  put(tunnels, Tunnel{{127, 0, 0, 2}, 1});
  const Ie rates{130, kReject, ambr(7, 8)}, path{140, kReject, tunnels.done()};
  const Pdu response =
      modify_response(ue, {{1, modify_response_transfer({}, {{7, kUnknownFlow}})}}, {});
  change(ue, modify_request_transfer({}, {7}, {}, {rates}));
  EXPECT_TRUE(last<SessionModifyRequest>().sessions.at(0).ambr);
  EXPECT_EQ(next(stream_of(ue)), response);
  change(ue, modify_request_transfer({}, {7}, {}, {path}));
  EXPECT_TRUE(last<SessionModifyRequest>().sessions.at(0).ul);
  EXPECT_EQ(next(stream_of(ue)), response);
}

// The flows of one session have nothing to do with those of another.
TEST_F(NgapSessions, ModifySeveralSessions) {
  const UeKey ue = make_active_with_two(0);
  const std::pair<unsigned, Octets> failed{1, unsuccessful_transfer(kUnknownFlow)};
  amf_sends(ue, modify(ue, {{1, modify_request_transfer({}, {7}, {})},
                            {2, modify_request_transfer({}, {1}, {})}}));
  ASSERT_EQ(rrc_gets<SessionModifyRequest>().sessions.size(), 1U);
  EXPECT_EQ(last<SessionModifyRequest>().sessions[0].id, 2);
  rrc.answer_next();
  EXPECT_EQ(next(stream_of(ue)),
            modify_response(ue, {{2, modify_response_transfer({1})}}, {failed}));
  // Only a NAS message for session 2
  amf_sends(ue, modify(ue, {{1, modify_request_transfer({}, {7}, {})},
                            {2, modify_request_transfer({}, {}, {}), Octets{0x7E, 0x05}}}));
  ASSERT_EQ(rrc_gets<SessionModifyRequest>().sessions.size(), 1U);
  EXPECT_EQ(last<SessionModifyRequest>().sessions[0].id, 2);
  rrc.answer_next();
  EXPECT_EQ(next(stream_of(ue)),
            modify_response(ue, {{2, modify_response_transfer({})}}, {failed}));

  amf_sends(ue, modify(ue, {{1, modify_request_transfer({5}, {}, {1})},
                            {2, modify_request_transfer({6}, {}, {})}}));
  rrc_gets<SessionModifyRequest>();
  rrc.answer_next();
  EXPECT_EQ(next(stream_of(ue)),
            modify_response(
                ue, {{1, modify_response_transfer({5})}, {2, modify_response_transfer({6})}}, {}));
  amf_sends(ue, modify(ue, {{1, modify_request_transfer({}, {1, 5}, {})},
                            {2, modify_request_transfer({}, {1, 5}, {})}}));
  rrc_gets<SessionModifyRequest>();
  rrc.answer_next();
  EXPECT_EQ(next(stream_of(ue)),
            modify_response(ue,
                            {{1, modify_response_transfer({5}, {{1, kUnknownFlow}})},
                             {2, modify_response_transfer({1}, {{5, kUnknownFlow}})}},
                            {}));
}

TEST_F(NgapSessions, ModifyThatFailsChangesNothing) {
  const UeKey ue = make_active(0, 1);
  amf_sends(ue, modify(ue, {{1, modify_request_transfer({2}, {}, {1})}}));
  rrc_gets<SessionModifyRequest>();
  SessionResult result{};
  result.id = 1;
  result.cause = {NgapCause::Group::RadioNetwork, 22};
  rrc.call([&](INgap& to) { to.session_modify_result({.ue = ue, .sessions = {result}}); });
  EXPECT_EQ(next(stream_of(ue)),
            modify_response(ue, {}, {{1, unsuccessful_transfer(kNoRadioResources)}}));
  amf_sends(ue, modify(ue, {{1, modify_request_transfer({3}, {1, 2}, {})}}));
  rrc_gets<SessionModifyRequest>();
  result.ok = true;
  result.flows = {3};
  rrc.call([&](INgap& to) { to.session_modify_result({.ue = ue, .sessions = {result}}); });
  EXPECT_EQ(next(stream_of(ue)),
            modify_response(ue, {{1, modify_response_transfer({3, 1}, {{2, kUnknownFlow}})}}, {}));
}

// RRC refuses 5QI and ARP that need another DRB; the flow stays as it was (ran-protocols.md 6.8.3).
TEST_F(NgapSessions, FlowThatCannotBeModified) {
  const UeKey ue = make_active(0, 1);
  amf_sends(ue, modify(ue, {{1, modify_request_transfer({1, 2}, {}, {})}}));
  rrc_gets<SessionModifyRequest>();
  SessionResult result{};
  result.id = 1;
  result.ok = true;
  result.flows = {2};
  result.failed = {{1, {NgapCause::Group::RadioNetwork, 34}}};
  rrc.call([&](INgap& to) { to.session_modify_result({.ue = ue, .sessions = {result}}); });
  EXPECT_EQ(next(stream_of(ue)),
            modify_response(ue, {{1, modify_response_transfer({2}, {{1, kNotSupported5qi}})}}, {}));
  amf_sends(ue, modify(ue, {{1, modify_request_transfer({}, {1, 2}, {})}}));
  rrc_gets<SessionModifyRequest>();
  result.flows.clear();
  result.failed.clear();
  rrc.call([&](INgap& to) { to.session_modify_result({.ue = ue, .sessions = {result}}); });
  EXPECT_EQ(next(stream_of(ue)), modify_response(ue, {{1, modify_response_transfer({1, 2})}}, {}));
}

// Another S-NSSAI is no reason to refuse the session.
TEST_F(NgapSessions, ModifyWithASlice) {
  const UeKey ue = make_active(0, 1);
  amf_sends(ue, modify(ue, {{1, modify_request_transfer({2}, {}, {})}}, Slice{2, 0x0A0B0C}));
  rrc_gets<SessionModifyRequest>();
  rrc.answer_next();
  EXPECT_EQ(next(stream_of(ue)), modify_response(ue, {{1, modify_response_transfer({2})}}, {}));
}

// --- Notify (8.2.4) ---------------------------------------------------------------------------

TEST_F(NgapSessions, Notify) {
  const UeKey ue = make_active(0, 1);
  change(ue, modify_request_transfer({2, 3}, {}, {}));
  next(stream_of(ue));
  rrc.call([&](INgap& to) {
    to.session_notify({.ue = ue,
                       .id = 1,
                       .flows = {{1, false}, {2, true}},
                       .released = {{3, {NgapCause::Group::RadioNetwork, 22}}},
                       .session_released = {}});
  });
  Per transfer;
  transfer.bits(0, 1).bits(1, 1).bits(1, 1).bits(0, 1).bits(2 - 1, 6);
  transfer.bits(0, 2);
  put_qfi(transfer, 1);
  transfer.bits(0, 1).bits(1, 1).bits(0, 2);  // not-fulfilled
  put_qfi(transfer, 2);
  transfer.bits(0, 1).bits(0, 1);  // fulfilled
  put(transfer, std::vector<FailedFlow>{{3, kNoRadioResources}});
  EXPECT_EQ(next(stream_of(ue)),
            answer(ue, kInitiating, procedure::kSessionNotify, kReject,
                   {{ie::kSessionsNotify, kReject, session_list({{1, transfer.done()}})},
                    {ie::kLocation, kIgnore, location()}}));
  // The flow is gone.
  amf_sends(ue, modify(ue, {{1, modify_request_transfer({}, {3}, {})}}));
  EXPECT_EQ(next(stream_of(ue)),
            modify_response(ue, {}, {{1, unsuccessful_transfer(kUnknownFlow)}}));

  rrc.call([&](INgap& to) {
    to.session_notify({.ue = ue,
                       .id = 1,
                       .flows = {},
                       .released = {},
                       .session_released = NgapCause{NgapCause::Group::RadioNetwork, 22}});
  });
  EXPECT_EQ(next(stream_of(ue)), answer(ue, kInitiating, procedure::kSessionNotify, kReject,
                                        {{ie::kSessionsReleasedNotify, kIgnore,
                                          session_list({{1, cause_transfer(kNoRadioResources)}})},
                                         {ie::kLocation, kIgnore, location()}}));
  // So is the session: what comes for it is for RRC to refuse.
  amf_sends(ue, modify(ue, {{1, modify_request_transfer({}, {7}, {})}}));
  rrc_gets<SessionModifyRequest>();
  const SessionResult result = failed_session(1, {NgapCause::Group::RadioNetwork, 26});
  rrc.call([&](INgap& to) { to.session_modify_result({.ue = ue, .sessions = {result}}); });
  EXPECT_EQ(next(stream_of(ue)),
            modify_response(ue, {}, {{1, unsuccessful_transfer(kUnknownSession)}}));
}

// --- Order ------------------------------------------------------------------------------------
// NGAP has no transaction ID: the AMF takes an answer for that of its oldest request of the
// procedure (core-network.md 8.2).

TEST_F(NgapSessions, AnswersFollowTheRequests) {
  const UeKey ue = make_active(0, 1);
  const Octets transfer = setup_request_transfer(1);
  amf_sends(ue, setup(ue, {{2, transfer}, {3, transfer}, {3, transfer}}));
  rrc_gets<SessionSetupRequest>();
  amf_sends(ue, setup(ue, {{4, transfer}}));
  rrc_gets<SessionSetupRequest>();
  expect_silence();
  rrc.answer_next();
  EXPECT_EQ(next(stream_of(ue)), setup_response(ue, {{2, setup_response_transfer(2, {1})}},
                                                {{3, unsuccessful_transfer(kSessionTwice)}}));
  expect_silence();
  rrc.answer_next();
  EXPECT_EQ(next(stream_of(ue)), setup_response(ue, {{4, setup_response_transfer(3, {1})}}, {}));
}

// The second request names the flow that the first one adds.
TEST_F(NgapSessions, FlowThatRrcStillAdds) {
  const UeKey ue = make_active(0, 1);
  const auto ask = [&] {
    amf_sends(ue, modify(ue, {{1, modify_request_transfer({2}, {}, {})}}));
    rrc_gets<SessionModifyRequest>();
    amf_sends(ue, modify(ue, {{1, modify_request_transfer({}, {2}, {})}}));
    rrc_gets<SessionModifyRequest>();
    expect_silence();
  };
  ask();
  SessionResult result = failed_session(1, {NgapCause::Group::RadioNetwork, 22});
  const auto rrc_answers = [&] {
    rrc.call([&](INgap& to) { to.session_modify_result({.ue = ue, .sessions = {result}}); });
  };
  rrc_answers();
  EXPECT_EQ(next(stream_of(ue)),
            modify_response(ue, {}, {{1, unsuccessful_transfer(kNoRadioResources)}}));
  // RRC had nothing to do for the session, and there is no such flow now (8.2.3.2).
  result.ok = true;
  rrc_answers();
  EXPECT_EQ(next(stream_of(ue)),
            modify_response(ue, {}, {{1, unsuccessful_transfer(kUnknownFlow)}}));

  ask();
  result.flows = {2};
  rrc_answers();
  EXPECT_EQ(next(stream_of(ue)), modify_response(ue, {{1, modify_response_transfer({2})}}, {}));
  result.flows.clear();
  rrc_answers();
  EXPECT_EQ(next(stream_of(ue)), modify_response(ue, {{1, modify_response_transfer({2})}}, {}));
}

// A session that is being set up or released may still change as well.
TEST_F(NgapSessions, FlowOfASessionThatRrcStillReleases) {
  const UeKey ue = make_active(0, 1);
  amf_sends(ue, about(ue, kInitiating, procedure::kSessionRelease, kReject,
                      {{ie::kSessionsRelease, kReject,
                        session_list({{1, cause_transfer(kNasNormalRelease)}})}}));
  rrc_gets<SessionReleaseCommand>();
  amf_sends(ue, modify(ue, {{1, modify_request_transfer({}, {7}, {})}}));
  rrc_gets<SessionModifyRequest>();
  rrc.answer_next();
  EXPECT_EQ(next(stream_of(ue)).procedure, procedure::kSessionRelease);
  rrc.answer_next();
  EXPECT_EQ(next(stream_of(ue)),
            modify_response(ue, {}, {{1, unsuccessful_transfer(kUnknownSession)}}));
}

TEST_F(NgapSessions, RefusalWaitsForTheAnswersBefore) {
  const UeKey ue = make_active(0, 1);
  const Octets transfer = setup_request_transfer(1), change = modify_request_transfer({2}, {}, {});
  // Setup: decode() refuses the only session of the second and the third request.
  amf_sends(ue, setup(ue, {{2, transfer}}));
  rrc_gets<SessionSetupRequest>();
  amf_sends(ue, setup(ue, twice(3, transfer)));
  amf_sends(ue, setup(ue, twice(4, transfer)));
  // Modify: the same, and then one that lacks its mandatory list, which has no failure message
  amf_sends(ue, modify(ue, {{1, change}}));
  rrc_gets<SessionModifyRequest>();
  amf_sends(ue, modify(ue, twice(1, change)));
  amf_sends(ue, about(ue, kInitiating, procedure::kSessionModify, kReject, {}));
  expect_silence();

  rrc.answer_next();
  EXPECT_EQ(next(stream_of(ue)), setup_response(ue, {{2, setup_response_transfer(2, {1})}}, {}));
  EXPECT_EQ(next(stream_of(ue)),
            setup_response(ue, {}, {{3, unsuccessful_transfer(kSessionTwice)}}));
  EXPECT_EQ(next(stream_of(ue)),
            setup_response(ue, {}, {{4, unsuccessful_transfer(kSessionTwice)}}));
  expect_silence();
  rrc.answer_next();
  EXPECT_EQ(next(stream_of(ue)), modify_response(ue, {{1, modify_response_transfer({2})}}, {}));
  EXPECT_EQ(next(stream_of(ue)),
            modify_response(ue, {}, {{1, unsuccessful_transfer(kSessionTwice)}}));
  EXPECT_EQ(next(stream_of(ue)),
            error_indication(
                amf_id_of(ue), ran_id_of(ue), kSyntaxReject,
                Diagnostics{procedure::kSessionModify, 0, 0, {{0, ie::kSessionsModify, 1}}}));
  expect_silence();
  // With nothing to wait for it goes at once.
  amf_sends(ue, setup(ue, twice(5, transfer)));
  EXPECT_EQ(next(stream_of(ue)),
            setup_response(ue, {}, {{5, unsuccessful_transfer(kSessionTwice)}}));
}

// It has waited while the AMF gave the UE another identifier (8.3.4.2).
TEST_F(NgapSessions, AnswerThatHasWaitedHasTheNewIdentifier) {
  const UeKey ue = make_active(0, 1);
  const Octets transfer = setup_request_transfer(1);
  amf_sends(ue, setup(ue, {{2, transfer}}));
  rrc_gets<SessionSetupRequest>();
  amf_sends(ue, setup(ue, twice(3, transfer)));
  amf_sends(ue, about(ue, kInitiating, procedure::kContextModification, kReject,
                      {{ie::kNewAmfUeId, kReject, amf_id(0x77777)}}));
  rrc_gets<ContextModificationRequest>();
  rrc.answer_all();
  for (int i = 0; i < 3; ++i) {
    EXPECT_EQ(next(stream_of(ue)).ies.at(0), (Ie{ie::kAmfUeId, kIgnore, amf_id(0x77777)}));
  }
}

// --- Answers that violate TS 38.413 -----------------------------------------------------------

// A session without flows cannot be reported. Only this UE is given up.
TEST_F(NgapSessions, AnswerThatCannotBeEncoded) {
  const UeKey ue = make_active(0);
  const UeKey stays = make_active(1);
  amf_sends(ue, setup(ue, {{1, setup_request_transfer(1)}}));
  rrc_gets<SessionSetupRequest>();
  SessionResult result{};
  result.id = 1;
  result.ok = true;
  rrc.call([&](INgap& to) { to.session_setup_result({.ue = ue, .sessions = {result}}); });
  EXPECT_EQ(next(), gnb_reset(kNgranReason, {amf_id_of(ue), ran_id_of(ue)}));
  EXPECT_EQ(rrc_gets<ContextReleaseCommand>().cause.value, 3);
  EXPECT_EQ(rrc.from_ngap.back().ue, ue);
  rrc.answer_all();
  EXPECT_FALSE(rrc.knows(ue));
  expect_silence();
  EXPECT_TRUE(amf.connected());
  EXPECT_EQ(count<AmfLost>(), 0U);
  send_downlink_nas(stays);
  attach(0, 2);
}

}  // namespace
}  // namespace gstack::ran::ngap::test
