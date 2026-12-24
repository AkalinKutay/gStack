#include <algorithm>

#include "tests/core/amf_gmm/toy_fixture.h"

// PDU sessions of a connected UE: their messages, their resources at the gNB and their end.
// Clauses without a number are those of TS 38.413 V17.15.0.
namespace gstack::core::amf::test {
namespace {

using nas::MmType;
using nas::RegistrationKind;

class SessionTest : public ToyNetwork {
 protected:
  static nas::DlNasTransport transport(uint8_t session, const Bytes& n1) {
    nas::DlNasTransport message;
    message.payload = BytesView(n1);
    message.pdu_session_id = session;
    return message;
  }
  // The NAS PDU that `send` hands to the gNB; the UE does not see it.
  template <class Send>
  Bytes sent_by(Send&& send) {
    std::deque<Bytes>& downlink = n_.n2.downlink[kFirst.value];
    const size_t before = downlink.size();
    send();
    GSTACK_ASSERT(downlink.size() == before + 1);
    Bytes pdu = std::move(downlink.back());
    downlink.pop_back();
    return pdu;
  }
  Connection& connection() { return *n_.gmm.find(kFirst); }

  const Bytes n1_{0x2E, 4, 0, 0xCB};
};

// ---- 8.6.4: the gNB returns the ciphered NAS PDU

TEST_F(SessionTest, FindsTheSessionOfAMessageThatWasNotDelivered) {
  register_ue();
  const Bytes first = sent_by([&] { n_.gmm.send(connection(), transport(4, n1_)); });
  const Bytes second = sent_by([&] { n_.gmm.send(connection(), transport(5, n1_)); });
  n_.gmm.on_nas_not_delivered(kFirst, second);
  EXPECT_EQ(n_.procedures.not_delivered, (std::vector<uint8_t>{5}));
  n_.gmm.on_nas_not_delivered(kFirst, first);
  EXPECT_EQ(n_.procedures.not_delivered, (std::vector<uint8_t>{5, 4}));
  n_.gmm.on_nas_not_delivered(kFirst, first);  // once is enough
  EXPECT_EQ(n_.procedures.not_delivered.size(), 2U);
}

TEST_F(SessionTest, OtherMessagesThatWereNotDelivered) {
  register_ue();
  const Bytes status = sent_by([&] { n_.gmm.send(connection(), nas::MmStatus{}); });
  n_.gmm.on_nas_not_delivered(kFirst, status);
  // The AMF returns a message of the UE, the SMF knows nothing of it (TS 24.501 5.4.5.3.1 e).
  nas::DlNasTransport refused = transport(4, n1_);
  refused.cause = nas::MmCause::payload_not_forwarded;
  const Bytes returned = sent_by([&] { n_.gmm.send(connection(), refused); });
  n_.gmm.on_nas_not_delivered(kFirst, returned);
  // Not a message that a verified UE gets: too short, without protection, for another connection
  const Bytes pdu = sent_by([&] { n_.gmm.send(connection(), transport(4, n1_)); });
  n_.gmm.on_nas_not_delivered(kFirst, {});
  n_.gmm.on_nas_not_delivered(kFirst, BytesView(pdu).first(6));
  n_.gmm.on_nas_not_delivered(kSecond, pdu);
  Bytes plain = pdu;
  plain.at(1) = 0;
  n_.gmm.on_nas_not_delivered(kFirst, plain);
  EXPECT_TRUE(n_.procedures.not_delivered.empty());
  n_.gmm.on_nas_not_delivered(kFirst, pdu);
  EXPECT_EQ(n_.procedures.not_delivered, std::vector<uint8_t>{4});
}

// TS 24.501 4.4.3.1: the sequence number has 8 bits.
TEST_F(SessionTest, SequenceNumberThatIsUsedAgain) {
  register_ue();
  const Bytes old = sent_by([&] { n_.gmm.send(connection(), transport(4, n1_)); });
  Bytes status;
  for (int i = 0; i < 256; ++i) {
    status = sent_by([&] { n_.gmm.send(connection(), nas::MmStatus{}); });
  }
  ASSERT_EQ(status[6], old[6]);
  n_.gmm.on_nas_not_delivered(kFirst, status);
  EXPECT_TRUE(n_.procedures.not_delivered.empty());
}

TEST_F(SessionTest, MessageWithResourcesThatWasNotDelivered) {
  register_ue();
  const Bytes plain = encode(transport(4, n1_));
  const Bytes setup =
      sent_by([&] { n_.gmm.send_session_request(connection(), 4, plain, N2SetupRequest{}); });
  const Bytes modify =
      sent_by([&] { n_.gmm.send_session_request(connection(), 5, plain, N2ModifyRequest{}); });
  const Bytes release =
      sent_by([&] { n_.gmm.send_session_request(connection(), 6, plain, N2ReleaseCommand{}); });
  for (const Bytes& pdu : {release, setup, modify}) {
    n_.gmm.on_nas_not_delivered(kFirst, pdu);
  }
  EXPECT_EQ(n_.procedures.not_delivered, (std::vector<uint8_t>{6, 4, 5}));
}

// ---- Requests of the SMF

TEST_F(SessionTest, RequestsGoToTheGnbWithTheirMessage) {
  register_ue();
  n_.add_session(kSupi, 4);
  const Bytes plain = encode(transport(4, n1_));
  N2SetupRequest setup;
  setup.ul.teid = 0x1234;
  ASSERT_TRUE(n_.gmm.send_session_request(connection(), 4, plain, setup));
  ASSERT_EQ(n_.n2.session_setups.size(), 1U);
  EXPECT_EQ(n_.n2.session_setups[0].id, kFirst);
  EXPECT_EQ(n_.n2.session_setups[0].sessions.at(0).pdu_session_id, 4);
  EXPECT_EQ(n_.n2.session_setups[0].sessions[0].request.ul.teid, 0x1234U);
  EXPECT_EQ(n_.n2.session_setups[0].ue_ambr.dl, 1'000'000'000U);

  N2ModifyRequest modify;
  modify.release.push_back({2, {0, 0}});
  ASSERT_TRUE(n_.gmm.send_session_request(connection(), 4, plain, modify));
  ASSERT_EQ(n_.n2.modifications.size(), 1U);
  EXPECT_EQ(n_.n2.modifications[0].id, kFirst);
  EXPECT_EQ(n_.n2.modifications[0].sessions.at(0).pdu_session_id, 4);
  EXPECT_EQ(n_.n2.modifications[0].sessions[0].request.release.size(), 1U);

  ASSERT_TRUE(n_.gmm.send_session_request(connection(), 4, plain, N2ReleaseCommand{{0, 5}}));
  ASSERT_EQ(n_.n2.session_releases.size(), 1U);
  EXPECT_EQ(n_.n2.session_releases[0].sessions.at(0).pdu_session_id, 4);
  EXPECT_EQ(n_.n2.session_releases[0].sessions[0].command.cause.value, 5);

  // The UE reads all three.
  for (int i = 0; i < 3; ++i) {
    ASSERT_TRUE(n_.step(kFirst, ue_));
    EXPECT_EQ(hex(last<nas::DlNasTransport>(ue_).payload), "2E0400CB");
  }
  // Without a message, as when the SMF restores the flows of the gNB (core-network.md 1.3)
  ASSERT_TRUE(n_.gmm.send_session_request(connection(), 5, {}, modify));
  EXPECT_TRUE(n_.n2.modifications.at(1).sessions[0].nas.empty());
  EXPECT_FALSE(n_.next(kFirst));
  // The answer is for the SMF.
  n_.gmm.on_session_report(kFirst, 4, N2ReleaseResponse{});
  EXPECT_EQ(n_.procedures.session_reports, std::vector<uint8_t>{4});
}

// TS 24.501 4.4.3.5: no message without a NAS COUNT, and nothing half sent
class LastCountsTest : public SessionTest {
 protected:
  LastCountsTest() { fakes::fake_security().first_nas_count = ue_.first_count = 0xFFFFFF - 3; }
};
TEST_F(LastCountsTest, RequestWithoutANasCount) {
  // Two are left after SECURITY MODE COMMAND and REGISTRATION ACCEPT.
  n_.initial(kFirst, ue_.initial());
  n_.run_until(kFirst, ue_, MmType::registration_accept);
  n_.gmm.on_context_setup(kFirst, true);
  Connection& c = connection();
  const Bytes plain = encode(transport(4, n1_));
  while (n_.gmm.find(kFirst) != nullptr) {
    const size_t before = n_.n2.modifications.size();
    const bool sent = n_.gmm.send_session_request(c, 4, plain, N2ModifyRequest{});
    ASSERT_EQ(n_.n2.modifications.size(), before + (sent ? 1 : 0));
    ASSERT_EQ(n_.gmm.find(kFirst) != nullptr, sent);
    ASSERT_LE(before, 2U);
  }
  EXPECT_EQ(n_.n2.modifications.size(), 2U);
  EXPECT_TRUE(n_.n2.released(kFirst));
}

// The request waits for the gNB, and when its turn comes the connection ends: the report about the
// session, which is still the same, has no connection any more.
TEST_F(LastCountsTest, RequestHeldBackWithoutANasCount) {
  n_.initial(kFirst, ue_.initial());
  n_.run_until(kFirst, ue_, MmType::registration_accept);
  n_.gmm.on_context_setup(kFirst, true);
  n_.add_session(kSupi, 4);
  Connection& c = connection();
  const Bytes plain = encode(transport(4, n1_));
  ASSERT_TRUE(n_.gmm.send_session_request(c, 4, {}, N2ReleaseCommand{}));
  ASSERT_TRUE(n_.gmm.send_session_request(c, 4, plain, N2SetupRequest{}));  // held back
  for (int i = 0; i < 2; ++i) {
    ASSERT_TRUE(n_.gmm.send_session_request(c, 5, plain, N2ModifyRequest{}));
  }
  n_.gmm.on_session_report(kFirst, 4, N2ReleaseResponse{});
  EXPECT_TRUE(n_.n2.released(kFirst));
  EXPECT_EQ(n_.gmm.find(kFirst), nullptr);
  EXPECT_TRUE(n_.n2.session_setups.empty());
  EXPECT_TRUE(n_.procedures.session_reports.empty());
}

// ---- Sessions that end while the connection stays

// TS 24.501 6.4.1.7 c: the UE sets a session up again whose end the network has not noticed.
TEST_F(SessionTest, SamePduSessionIdAgain) {
  register_ue();
  const SmContextRef ref = n_.add_session(kSupi, 4);
  n_.add_session(kSupi, 5);
  const Bytes old = sent_by([&] { n_.gmm.send(connection(), transport(4, n1_)); });
  n_.gmm.end_session(context(), 4, SmReleaseCause::replaced);
  ASSERT_EQ(n_.smf.release_calls.size(), 1U);
  EXPECT_EQ(n_.smf.release_calls[0].ref, ref);
  EXPECT_EQ(n_.smf.release_calls[0].cause, SmReleaseCause::replaced);
  EXPECT_EQ(n_.procedures.ended_sessions, std::vector<uint8_t>{4});
  ASSERT_EQ(n_.n2.session_releases.size(), 1U);
  EXPECT_EQ(n_.n2.session_releases[0].id, kFirst);
  ASSERT_EQ(n_.n2.session_releases[0].sessions.size(), 1U);
  EXPECT_EQ(n_.n2.session_releases[0].sessions[0].pdu_session_id, 4);
  EXPECT_EQ(n_.n2.session_releases[0].sessions[0].command.cause.group, 2);  // NAS, normal release
  EXPECT_EQ(n_.n2.session_releases[0].sessions[0].command.cause.value, 0);
  EXPECT_FALSE(n_.next(kFirst));  // nothing for the UE

  // 8.2.2.2: the gNB is ready for the PDU session ID after its answer, not before.
  n_.add_session(kSupi, 4);
  const Bytes accept{0x2E, 4, 1, 0xC2};
  ASSERT_TRUE(
      n_.gmm.send_session_request(connection(), 4, encode(transport(4, accept)), N2SetupRequest{}));
  EXPECT_TRUE(n_.gmm.send_session_request(connection(), 5, {}, N2SetupRequest{}));
  ASSERT_EQ(n_.n2.session_setups.size(), 1U);
  EXPECT_EQ(n_.n2.session_setups[0].sessions.at(0).pdu_session_id, 5);
  // What comes until then is about the session before.
  n_.gmm.on_session_report(kFirst, 4, N2SetupFailure{});
  n_.gmm.on_nas_not_delivered(kFirst, old);
  EXPECT_TRUE(n_.procedures.session_reports.empty());
  EXPECT_TRUE(n_.procedures.not_delivered.empty());
  n_.gmm.on_session_report(kFirst, 5, N2SetupResponse{});
  EXPECT_EQ(n_.procedures.session_reports, std::vector<uint8_t>{5});
  EXPECT_EQ(n_.n2.session_setups.size(), 1U);

  n_.gmm.on_session_report(kFirst, 4, N2ReleaseResponse{});
  ASSERT_EQ(n_.n2.session_setups.size(), 2U);
  EXPECT_EQ(n_.n2.session_setups[1].sessions.at(0).pdu_session_id, 4);
  ASSERT_TRUE(n_.step(kFirst, ue_));
  EXPECT_EQ(hex(last<nas::DlNasTransport>(ue_).payload), "2E0401C2");
  n_.gmm.on_session_report(kFirst, 4, N2SetupResponse{});
  EXPECT_EQ(n_.procedures.session_reports, (std::vector<uint8_t>{5, 4}));
}

// One command releases both; the gNB answers for one session at a time.
TEST_F(SessionTest, TwoSessionsThatComeBackTogether) {
  register_ue();
  n_.add_session(kSupi, 4);
  n_.add_session(kSupi, 5);
  n_.uplink(kFirst, ue_.secured(ue_.request(RegistrationKind::initial)));
  n_.run(kFirst, ue_);
  ASSERT_EQ(n_.n2.session_releases.size(), 1U);
  ASSERT_EQ(n_.n2.session_releases[0].sessions.size(), 2U);
  for (const uint8_t id : {uint8_t{4}, uint8_t{5}}) {
    n_.add_session(kSupi, id);
    ASSERT_TRUE(n_.gmm.send_session_request(connection(), id, {}, N2SetupRequest{}));
  }
  EXPECT_TRUE(n_.n2.session_setups.empty());
  size_t answered = 0;
  for (const uint8_t id : {uint8_t{5}, uint8_t{4}}) {
    n_.gmm.on_session_report(kFirst, id, N2ReleaseResponse{});
    ASSERT_EQ(n_.n2.session_setups.size(), ++answered);
    ASSERT_EQ(n_.n2.session_setups.back().sessions.size(), 1U);
    EXPECT_EQ(n_.n2.session_setups.back().sessions[0].pdu_session_id, id);
  }
}

TEST_F(SessionTest, NewSessionThatEndsBeforeTheGnbKnowsIt) {
  register_ue();
  n_.add_session(kSupi, 4);
  n_.gmm.end_session(context(), 4, SmReleaseCause::replaced);
  n_.add_session(kSupi, 4);
  n_.gmm.send_session_request(connection(), 4, encode(transport(4, n1_)), N2SetupRequest{});
  n_.gmm.end_session(context(), 4, SmReleaseCause::replaced);
  EXPECT_EQ(n_.n2.session_releases.size(), 1U);  // the gNB has only one to release
  n_.gmm.on_session_report(kFirst, 4, N2ReleaseResponse{});
  EXPECT_TRUE(n_.n2.session_setups.empty());
  EXPECT_FALSE(n_.next(kFirst));
  EXPECT_TRUE(n_.procedures.session_reports.empty());
}

// core-network.md 8.2: the SMF has ended the session itself, and the UE is faster than the gNB.
TEST_F(SessionTest, NewSessionWhileTheGnbReleasesWhatTheSmfEnded) {
  register_ue();
  n_.add_session(kSupi, 4);
  n_.gmm.send_session_request(connection(), 4, {}, N2ReleaseCommand{});
  n_.gmm.end_session(context(), 4, SmReleaseCause::replaced);
  EXPECT_EQ(n_.n2.session_releases.size(), 1U);
  n_.add_session(kSupi, 4);
  n_.gmm.send_session_request(connection(), 4, encode(transport(4, n1_)), N2SetupRequest{});
  EXPECT_TRUE(n_.n2.session_setups.empty());
  n_.gmm.on_session_report(kFirst, 4, N2ReleaseResponse{});  // not for the new context
  EXPECT_TRUE(n_.procedures.session_reports.empty());
  EXPECT_EQ(n_.n2.session_setups.size(), 1U);
}

// TS 23.527 V17.6.0 5.3.2.1: the user plane is closed and opened again, the session stays.
TEST_F(SessionTest, UserPlaneIsOpenedAgain) {
  register_ue();
  n_.add_session(kSupi, 4);
  n_.gmm.send_session_request(connection(), 4, {}, N2ReleaseCommand{});
  n_.gmm.send_session_request(connection(), 4, {}, N2SetupRequest{});
  EXPECT_TRUE(n_.n2.session_setups.empty());
  n_.gmm.on_session_report(kFirst, 4, N2SetupFailure{});  // of a setup before the release
  EXPECT_EQ(n_.procedures.session_reports, std::vector<uint8_t>{4});
  EXPECT_TRUE(n_.n2.session_setups.empty());
  n_.gmm.on_session_report(kFirst, 4, N2ReleaseResponse{});
  EXPECT_EQ(n_.procedures.session_reports, (std::vector<uint8_t>{4, 4}));
  EXPECT_EQ(n_.n2.session_setups.size(), 1U);
}

// core-network.md 8.2: the SMF hears of the end of the connection for every session, also for those
// that the gNB does not know (well).
TEST_F(SessionTest, ConnectionEndsWhileSetupsAreOpen) {
  register_ue();
  n_.add_session(kSupi, 3);
  for (const uint8_t id : {uint8_t{4}, uint8_t{5}}) {
    const Bytes n1{0x2E, id, 1, 0xC1, 0xFF, 0xFF};
    CreateSmContext request;
    request.key = {kSupi, id};
    request.n1 = n1;
    context().sessions[id] = {*n_.smf.create_sm_context(request).ref, SNssai{}};
  }
  n_.gmm.send_session_request(connection(), 4, {}, N2SetupRequest{});  // not answered
  n_.gmm.send_session_request(connection(), 5, {}, N2ReleaseCommand{});
  n_.gmm.send_session_request(connection(), 5, {}, N2SetupRequest{});  // not even sent
  n_.gmm.on_release_request(kFirst, {0, 21}, AnReleaseCause::other);
  for (const uint8_t id : {uint8_t{3}, uint8_t{4}, uint8_t{5}}) {
    EXPECT_EQ(n_.smf.context(context().sessions[id]->ref).last_deactivation, AnReleaseCause::other)
        << int{id};
  }
}

// The user plane of the new session is opened by a registration in the meantime.
TEST_F(SessionTest, RegistrationWhileTheGnbReleasesTheSession) {
  register_ue();
  n_.add_session(kSupi, 4);
  n_.gmm.end_session(context(), 4, SmReleaseCause::replaced);
  n_.add_session(kSupi, 4);
  n_.add_session(kSupi, 5);
  nas::RegistrationRequest request = ue_.request(RegistrationKind::mobility_updating);
  request.uplink_data_status = nas::PduSessionSet{1U << 4 | 1U << 5};
  n_.uplink(kFirst, ue_.secured(request));
  ASSERT_EQ(n_.n2.session_setups.size(), 1U);
  ASSERT_EQ(n_.n2.session_setups[0].sessions.size(), 1U);
  EXPECT_EQ(n_.n2.session_setups[0].sessions[0].pdu_session_id, 5);
  n_.run(kFirst, ue_);
  EXPECT_EQ(n_.state(kFirst), State::registered);
  n_.gmm.on_session_report(kFirst, 4, N2ReleaseResponse{});
  ASSERT_EQ(n_.n2.session_setups.size(), 2U);
  EXPECT_EQ(n_.n2.session_setups[1].sessions.at(0).pdu_session_id, 4);
}

TEST_F(SessionTest, SessionThatEndsWithoutTheGnb) {
  register_ue();
  n_.gmm.end_session(context(), 4, SmReleaseCause::replaced);  // there is none
  EXPECT_TRUE(n_.smf.release_calls.empty());
  EXPECT_TRUE(n_.procedures.ended_sessions.empty());
  n_.add_session(kSupi, 4);
  n_.release(kFirst, ue_);
  n_.gmm.end_session(context(), 4, SmReleaseCause::replaced);
  EXPECT_EQ(n_.smf.release_calls.size(), 1U);
  EXPECT_EQ(n_.procedures.ended_sessions, std::vector<uint8_t>{4});
  EXPECT_TRUE(n_.n2.session_releases.empty());
}

// TS 24.501 5.5.1.3.4: the UE has ended a session on its own.
TEST_F(SessionTest, SessionThatTheConnectedUeNoLongerHas) {
  register_ue();
  n_.add_session(kSupi, 4);
  n_.add_session(kSupi, 5);
  nas::RegistrationRequest request = ue_.request(RegistrationKind::mobility_updating);
  request.pdu_session_status = nas::PduSessionSet{1U << 5};
  n_.uplink(kFirst, ue_.secured(request));
  ASSERT_EQ(n_.n2.session_releases.size(), 1U);
  ASSERT_EQ(n_.n2.session_releases[0].sessions.size(), 1U);
  EXPECT_EQ(n_.n2.session_releases[0].sessions[0].pdu_session_id, 4);
}

// TS 24.501 5.5.1.2.8 f: the sessions end, the connection stays.
TEST_F(SessionTest, InitialRegistrationOnTheSameConnection) {
  register_ue();
  n_.add_session(kSupi, 4);
  n_.add_session(kSupi, 5);
  n_.uplink(kFirst, ue_.secured(ue_.request(RegistrationKind::initial)));
  n_.run(kFirst, ue_);
  EXPECT_EQ(n_.state(kFirst), State::registered);
  EXPECT_EQ(n_.smf.release_calls.size(), 2U);
  ASSERT_EQ(n_.n2.session_releases.size(), 1U);
  ASSERT_EQ(n_.n2.session_releases[0].sessions.size(), 2U);
  EXPECT_EQ(n_.n2.session_releases[0].sessions[0].pdu_session_id, 4);
  EXPECT_EQ(n_.n2.session_releases[0].sessions[1].pdu_session_id, 5);
  // The same PDU session ID works again.
  n_.gmm.on_session_report(kFirst, 4, N2ReleaseResponse{});
  n_.gmm.on_session_report(kFirst, 5, N2ReleaseResponse{});
  n_.add_session(kSupi, 4);
  n_.gmm.send_session_request(connection(), 4, {}, N2SetupRequest{});
  EXPECT_EQ(n_.n2.session_setups.size(), 1U);
}

// TS 24.501 5.5.2.3.5 d: the UE registers again instead of an answer.
TEST_F(SessionTest, InitialRegistrationDuringNetworkDeregistration) {
  register_ue();
  n_.add_session(kSupi, 4);
  n_.gmm.start_procedure(connection(), State::deregistration, nas::NetworkDeregistrationRequest{},
                         6s);
  n_.uplink(kFirst, ue_.secured(ue_.request(RegistrationKind::initial)));
  EXPECT_EQ(n_.smf.release_calls.size(), 1U);
  ASSERT_EQ(n_.n2.session_releases.size(), 1U);
  EXPECT_EQ(n_.n2.session_releases[0].sessions.at(0).pdu_session_id, 4);
}

// The UE CONTEXT RELEASE COMMAND ends the resources of all sessions.
TEST_F(SessionTest, DeregistrationThatEndsTheConnection) {
  register_ue();
  n_.add_session(kSupi, 4);
  nas::UeDeregistrationRequest request;
  request.ngksi = {ue_.ngksi, false};
  request.mobile_identity = *ue_.guti;
  n_.uplink(kFirst, ue_.secured(request));
  EXPECT_EQ(n_.smf.release_calls.size(), 1U);
  EXPECT_TRUE(n_.n2.released(kFirst));
  EXPECT_TRUE(n_.n2.session_releases.empty());
}

// ---- All registered UEs, for amf/voice and the shutdown (core-network.md 2.5, 7.2)

class ManyUesTest : public ToyNetwork {
 protected:
  ManyUesTest() : other_(fakes::make_subscriber("001010123456780")) {
    n_.udm.add(fakes::make_subscriber("001010123456780"));
    other_.make_auts = ue_.make_auts;
  }
  std::vector<std::string> registered() {
    std::vector<std::string> found;
    n_.gmm.for_each_registered([&](UeContext& ue) { found.push_back(ue.supi.imsi); });
    std::sort(found.begin(), found.end());
    return found;
  }
  TestUe other_;
};

TEST_F(ManyUesTest, VisitsRegisteredUesOnly) {
  EXPECT_TRUE(registered().empty());
  register_and_release();
  n_.attach(kSecond, other_);
  EXPECT_EQ(registered(), (std::vector<std::string>{other_.supi.imsi, kSupi.imsi}));
  n_.gmm.deregister(context(), SmReleaseCause::ue_deregistered);
  EXPECT_EQ(registered(), std::vector<std::string>{other_.supi.imsi});
}

TEST_F(ManyUesTest, VisitorEndsWhatItSees) {
  register_ue();
  n_.attach(kSecond, other_);
  int visits = 0;
  n_.gmm.for_each_registered([&](UeContext& ue) {
    ++visits;
    // The other one goes too, so it is not visited any more.
    for (const Supi& supi : {kSupi, other_.supi}) {
      UeContext& any = *n_.gmm.find(supi);
      Connection* connection = any.connection;
      n_.gmm.deregister(any, SmReleaseCause::ue_deregistered);
      n_.gmm.close(*connection, n2_cause::kNasDeregister, AnReleaseCause::other);
    }
    EXPECT_FALSE(ue.registered);
  });
  EXPECT_EQ(visits, 1);
  EXPECT_EQ(n_.gmm.connection_count(), 0U);
}

}  // namespace
}  // namespace gstack::core::amf::test
