// What the gNB makes of messages that it cannot carry out (TS 38.413 V17.15.0 10).

#include "tests/ran/ngap_proc/support.h"

namespace gstack::ran::ngap::test {
namespace {

class NgapErrors : public NgapTest {
 protected:
  NgapErrors() {
    amf.listen();
    set_up_ng();
  }
  static Pdu downlink_nas(uint64_t amf, uint32_t ran) {
    return {kInitiating,
            procedure::kDownlinkNas,
            kIgnore,
            {{ie::kAmfUeId, kReject, amf_id(amf)},
             {ie::kRanUeId, kReject, ran_id(ran)},
             {ie::kNasPdu, kReject, nas({0x7E})}}};
  }
  // RRC has to release this UE, and the AMF does not hear of it.
  void expect_local_release(UeKey ue) {
    ASSERT_TRUE(run_until([&] { return count<ContextReleaseCommand>() == 1; }));
    EXPECT_EQ(rrc.from_ngap.back().ue, ue);
    rrc.answer_next();
    EXPECT_FALSE(rrc.knows(ue));
    expect_silence();
  }
};

// --- Unknown procedures (10.3.4.1) ------------------------------------------------------------

TEST_F(NgapErrors, UnknownProcedure) {
  constexpr uint8_t kNoProcedure = 200, kWriteReplaceWarning = 51;
  for (const uint8_t code : {kNoProcedure, kWriteReplaceWarning}) {
    SCOPED_TRACE(int{code});
    amf.send(0, {kInitiating, code, kReject, {}});
    EXPECT_EQ(next(), error_indication({}, {}, kSyntaxReject, Diagnostics{code, 0, 0, {}}));
    amf.send(0, {kInitiating, code, kNotify, {}});
    EXPECT_EQ(next(), error_indication({}, {}, kSyntaxNotify, Diagnostics{code, 0, 2, {}}));
    amf.send(0, {kInitiating, code, kIgnore, {}});
    expect_silence();
  }
  EXPECT_TRUE(amf.connected());
  EXPECT_EQ(rrc.from_ngap.size(), 1U);
}

// The gNB does not have RAN Configuration Update (ran-protocols.md 7.2).
TEST_F(NgapErrors, OutcomeOfAProcedureThatTheGnbNeverStarts) {
  constexpr uint8_t kCode = procedure::kRanConfigurationUpdate;
  amf.send(0, {kSuccessful, kCode, kReject, {}});
  EXPECT_EQ(next(), error_indication({}, {}, kSyntaxReject, Diagnostics{kCode, 1, 0, {}}));
  amf.send(0, {kUnsuccessful, kCode, kReject, {{ie::kCause, kIgnore, cause(kSemantic)}}});
  EXPECT_EQ(next(), error_indication({}, {}, kSyntaxReject, Diagnostics{kCode, 2, 0, {}}));
  expect_silence();
  EXPECT_TRUE(amf.connected());
  EXPECT_EQ(rrc.from_ngap.size(), 1U);
}

TEST_F(NgapErrors, UnknownProcedureAboutAUe) {
  // HANDOVER REQUEST is the first message about its UE: no AP ID error.
  amf.send(3, {kInitiating, 13, kReject, {{ie::kAmfUeId, kReject, amf_id(5)}}});
  EXPECT_EQ(next(1), error_indication(5, {}, kSyntaxReject, Diagnostics{13, 0, 0, {}}));
}

// --- Transfer syntax (10.2) -------------------------------------------------------------------

TEST_F(NgapErrors, TransferSyntaxError) {
  for (const Octets& octets : {Octets{0xFF}, Octets{0x00, 0x04, 0x40, 0x05, 0x00}}) {
    amf.send(0, kPpid, octets);
    const Pdu report = next();
    EXPECT_EQ(report.procedure, procedure::kErrorIndication);
    EXPECT_EQ(report.value(ie::kCause), cause(kTransferSyntax));
  }
  expect_silence();
  EXPECT_TRUE(amf.connected());
}

// --- Abstract syntax (10.3) -------------------------------------------------------------------

TEST_F(NgapErrors, RequestWithoutAMandatoryIe) {
  const UeKey ue = attach(0);
  Pdu request = context_setup_request(ue, {}, sessions_to_set_up({{4, setup_request_transfer(1)}}));
  request.ies.erase(request.ies.begin() + 3);  // GUAMI
  amf_sends(ue, request);
  EXPECT_EQ(next(stream_of(ue)),
            answer(ue, kUnsuccessful, procedure::kInitialContextSetup, kIgnore,
                   {{ie::kSessionsFailedInContextFailure, kIgnore,
                     session_list({{4, unsuccessful_transfer(kSyntaxReject)}})},
                    {ie::kCause, kIgnore, cause(kSyntaxReject)},
                    {ie::kDiagnostics, kIgnore, diagnostics({{}, {}, {}, {{0, ie::kGuami, 1}}})}}));
  expect_silence();
  EXPECT_EQ(count<ContextSetupRequest>(), 0U);
  // The UE has no context yet: the AMF may try again.
  amf_sends(ue, context_setup_request(ue));
  rrc_gets<ContextSetupRequest>();
  rrc.answer_next();
  EXPECT_EQ(next(stream_of(ue)).type, kSuccessful);
}

TEST_F(NgapErrors, IgnoreAndNotify) {
  const UeKey ue = make_active(0, 1);
  const Ie unknown{9999, kNotify, {0x00}};
  // The procedure has an answer that can tell it.
  amf_sends(ue, about(ue, kInitiating, procedure::kSessionRelease, kReject,
                      {{ie::kSessionsRelease, kReject,
                        session_list({{1, cause_transfer(kNasNormalRelease)}})},
                       unknown}));
  rrc_gets<SessionReleaseCommand>();
  rrc.answer_next();
  const Pdu response = next(stream_of(ue));
  EXPECT_EQ(response.procedure, procedure::kSessionRelease);
  EXPECT_EQ(response.type, kSuccessful);
  EXPECT_EQ(response.value(ie::kDiagnostics), diagnostics({{}, {}, {}, {{2, 9999, 0}}}));

  // It has none; the message is carried out all the same.
  Pdu message = downlink_nas(amf_id_of(ue), ran_id_of(ue));
  message.ies.push_back(unknown);
  amf_sends(ue, message);
  EXPECT_EQ(next(stream_of(ue)),
            error_indication(amf_id_of(ue), ran_id_of(ue), kSyntaxNotify,
                             Diagnostics{procedure::kDownlinkNas, 0, 1, {{2, 9999, 0}}}));
  EXPECT_EQ(rrc_gets<DownlinkNas>().nas, (Octets{0x7E}));
}

// --- AP IDs (10.6) ----------------------------------------------------------------------------

TEST_F(NgapErrors, UnknownRanUeId) {
  const UeKey ue = make_active(0);
  amf.send(9, downlink_nas(5, 1000));
  EXPECT_EQ(next(1 + 1000 % 32), error_indication(5, 1000, kUnknownLocalId));
  expect_silence();
  EXPECT_EQ(count<DownlinkNas>(), 0U);
  // The AMF takes the connection of this UE for another one: both sides end it.
  amf.send(9, downlink_nas(amf_id_of(ue), 1000));
  EXPECT_EQ(next(1 + 1000 % 32), error_indication(amf_id_of(ue), 1000, kUnknownLocalId));
  expect_local_release(ue);
}

TEST_F(NgapErrors, InconsistentAmfUeId) {
  const UeKey ue = make_active(0);
  const UeKey other = make_active(1);
  amf_sends(ue, downlink_nas(5, ran_id_of(ue)));
  EXPECT_EQ(next(stream_of(ue)), error_indication(5, ran_id_of(ue), kInconsistentId));
  expect_silence();
  EXPECT_EQ(count<DownlinkNas>(), 0U);
  EXPECT_EQ(count<ContextReleaseCommand>(), 0U);
  send_downlink_nas(ue);

  // The erroneous identifier is that of `other`.
  amf_sends(ue, downlink_nas(amf_id_of(other), ran_id_of(ue)));
  EXPECT_EQ(next(stream_of(ue)),
            error_indication(amf_id_of(other), ran_id_of(ue), kInconsistentId));
  expect_local_release(other);
  EXPECT_TRUE(rrc.knows(ue));
}

TEST_F(NgapErrors, FirstMessageWithAnAmfUeIdInUse) {
  const UeKey other = make_active(0);
  const UeKey ue = attach(1);
  amf_sends(ue, downlink_nas(amf_id_of(other), ran_id_of(ue)));
  EXPECT_EQ(next(stream_of(ue)),
            error_indication(amf_id_of(other), ran_id_of(ue), kInconsistentId));
  expect_local_release(other);
  send_downlink_nas(ue);  // its own first message
}

// 10.5: the AP ID error comes before the syntax error.
TEST_F(NgapErrors, ApIdErrorComesFirst) {
  Pdu message = downlink_nas(5, 6);
  message.ies.pop_back();  // the NAS PDU, mandatory with reject
  amf.send(7, message);
  EXPECT_EQ(next(7), error_indication(5, 6, kUnknownLocalId));
  const UeKey ue = make_active(0);
  message = downlink_nas(amf_id_of(ue), ran_id_of(ue));
  message.ies.pop_back();
  amf_sends(ue, message);
  EXPECT_EQ(next(stream_of(ue)),
            error_indication(amf_id_of(ue), ran_id_of(ue), kSyntaxReject,
                             Diagnostics{procedure::kDownlinkNas, 0, 1, {{0, ie::kNasPdu, 1}}}));
  expect_silence();
  EXPECT_EQ(count<DownlinkNas>(), 0U);
}

// 8.7.5.2: the ERROR INDICATION has both, if the gNB knows the UE by the one that is there.
TEST_F(NgapErrors, MessageWithoutOneOfTheIdentifiers) {
  const UeKey ue = make_active(4);
  const auto report = [](unsigned id) {
    return Diagnostics{procedure::kDownlinkNas, 0, 1, {{0, id, 1}}};
  };
  Pdu message = downlink_nas(amf_id_of(ue), 0);
  message.ies.erase(message.ies.begin() + 1);
  amf_sends(ue, message);
  EXPECT_EQ(next(stream_of(ue)),
            error_indication(amf_id_of(ue), ran_id_of(ue), kSyntaxReject, report(ie::kRanUeId)));
  message.ies.at(0).value = amf_id(5);  // of nobody
  amf_sends(ue, message);
  EXPECT_EQ(next(1), error_indication(5, {}, kSyntaxReject, report(ie::kRanUeId)));

  message = downlink_nas(0, ran_id_of(ue));
  message.ies.erase(message.ies.begin());
  amf_sends(ue, message);
  EXPECT_EQ(next(stream_of(ue)),
            error_indication(amf_id_of(ue), ran_id_of(ue), kSyntaxReject, report(ie::kAmfUeId)));
  const UeKey fresh = attach(5);  // the AMF has never named its own identifier
  message.ies.at(0).value = ran_id(ran_id_of(fresh));
  amf_sends(fresh, message);
  EXPECT_EQ(next(stream_of(fresh)),
            error_indication({}, ran_id_of(fresh), kSyntaxReject, report(ie::kAmfUeId)));
  expect_silence();
  EXPECT_TRUE(rrc.knows(ue));
}

TEST_F(NgapErrors, ReleaseCommandWithoutTheRanUeId) {
  const UeKey ue = make_active(2);
  amf.send(1, release_command(5, {}));  // of no UE
  EXPECT_EQ(next(1), error_indication(5, {}, kInconsistentId));
  amf_sends(ue, release_command(amf_id_of(ue), {}));
  rrc_gets<ContextReleaseCommand>();
  amf_sends(ue, release_command(amf_id_of(ue), {}));
  EXPECT_EQ(next(stream_of(ue)),
            error_indication(amf_id_of(ue), ran_id_of(ue), kIncompatibleState,
                             Diagnostics{procedure::kContextRelease, 0, {}, {}}));
  rrc.answer_next();
  EXPECT_EQ(next(stream_of(ue)).procedure, procedure::kContextRelease);
}

// --- ERROR INDICATION of the AMF --------------------------------------------------------------

TEST_F(NgapErrors, AmfDoesNotKnowTheUe) {
  for (const Cause why : {kUnknownLocalId, kInconsistentId}) {
    const auto index = static_cast<uint16_t>(why.value);
    const UeKey ue = make_active(index);
    const UeKey stays = make_active(static_cast<uint16_t>(index + 2));
    const size_t before = count<ContextReleaseCommand>();
    amf_sends(ue, error_indication(amf_id_of(ue), ran_id_of(ue), why));
    ASSERT_TRUE(run_until([&] { return count<ContextReleaseCommand>() == before + 1; }));
    EXPECT_EQ(rrc.from_ngap.back().ue, ue);
    EXPECT_EQ(last<ContextReleaseCommand>().cause.value, why.value);
    rrc.answer_next();
    expect_silence();
    EXPECT_FALSE(rrc.knows(ue));
    EXPECT_TRUE(rrc.knows(stays));
  }
}

// One of the identifiers is enough, if it is the erroneous one.
TEST_F(NgapErrors, AmfNamesTheUeByOneIdentifier) {
  const UeKey by_amf = make_active(0);
  const UeKey by_ran = make_active(1);
  const UeKey stays = make_active(2);
  amf_sends(by_amf, error_indication(amf_id_of(by_amf), {}, kUnknownLocalId));
  rrc_gets<ContextReleaseCommand>();
  EXPECT_EQ(rrc.from_ngap.back().ue, by_amf);
  amf_sends(by_ran, error_indication({}, ran_id_of(by_ran), kInconsistentId));
  rrc_gets<ContextReleaseCommand>();
  EXPECT_EQ(rrc.from_ngap.back().ue, by_ran);
  rrc.answer_all();
  expect_silence();
  EXPECT_TRUE(rrc.knows(stays));
}

// 10.6, 9.3.1.2: the AMF speaks of its own side. Its local identifier is the AMF UE NGAP ID, the
// remote one the RAN UE NGAP ID, and only the connection with the erroneous one has ended.
TEST_F(NgapErrors, AmfNamesTwoUesInOneMessage) {
  const UeKey a = make_active(0);
  const UeKey b = make_active(1);
  const UeKey c = make_active(2);
  amf_sends(a, error_indication(amf_id_of(b), ran_id_of(a), kInconsistentId));
  rrc_gets<ContextReleaseCommand>();
  EXPECT_EQ(rrc.from_ngap.back().ue, a);
  expect_silence();
  EXPECT_EQ(count<ContextReleaseCommand>(), 1U);
  rrc.answer_all();
  send_downlink_nas(b);

  amf_sends(c, error_indication(amf_id_of(b), ran_id_of(c), kUnknownLocalId));
  rrc_gets<ContextReleaseCommand>();
  EXPECT_EQ(rrc.from_ngap.back().ue, b);
  expect_silence();
  EXPECT_EQ(count<ContextReleaseCommand>(), 2U);
  rrc.answer_all();
  EXPECT_FALSE(rrc.knows(a));
  EXPECT_FALSE(rrc.knows(b));
  send_downlink_nas(c);
}

// The AMF has given the UE another identifier (8.3.4.2). What it says of the old one is about
// nobody any more.
TEST_F(NgapErrors, AmfNamesAnOldIdentifier) {
  constexpr uint64_t kNewId = 0x77777;
  const UeKey ue = make_active(0);
  amf_sends(ue, about(ue, kInitiating, procedure::kContextModification, kReject,
                      {{ie::kNewAmfUeId, kReject, amf_id(kNewId)}}));
  rrc_gets<ContextModificationRequest>();
  rrc.answer_next();
  EXPECT_EQ(next(stream_of(ue)).value(ie::kAmfUeId), amf_id(kNewId));
  amf_sends(ue, error_indication(amf_id_of(ue), {}, kUnknownLocalId));
  amf_sends(ue, error_indication(amf_id_of(ue), ran_id_of(ue), kUnknownLocalId));
  expect_silence();
  EXPECT_EQ(count<ContextReleaseCommand>(), 0U);
  amf_sends(ue, downlink_nas(kNewId, ran_id_of(ue)));
  rrc_gets<DownlinkNas>();
  EXPECT_EQ(rrc.from_ngap.back().ue, ue);
  // The new one is that of the UE.
  amf_sends(ue, error_indication(kNewId, {}, kUnknownLocalId));
  rrc_gets<ContextReleaseCommand>();
}

// Without the erroneous identifier nobody can tell which connection is meant.
TEST_F(NgapErrors, AmfLeavesTheErroneousIdentifierOut) {
  const UeKey ue = make_active(0);
  amf_sends(ue, error_indication({}, ran_id_of(ue), kUnknownLocalId));
  amf_sends(ue, error_indication(amf_id_of(ue), {}, kInconsistentId));
  expect_silence();
  EXPECT_EQ(count<ContextReleaseCommand>(), 0U);
  send_downlink_nas(ue);
}

// RRC hears of the release once, and nobody waits for a UE CONTEXT RELEASE COMPLETE any more.
TEST_F(NgapErrors, AmfForgetsAUeInItsRelease) {
  const UeKey ue = make_active(0);
  amf_sends(ue, release_command(ue));
  rrc_gets<ContextReleaseCommand>();
  amf_sends(ue, error_indication(amf_id_of(ue), ran_id_of(ue), kUnknownLocalId));
  expect_silence();
  EXPECT_EQ(count<ContextReleaseCommand>(), 1U);
  rrc.answer_next();
  EXPECT_FALSE(rrc.knows(ue));
  expect_silence();
}

TEST_F(NgapErrors, OtherErrorIndications) {
  const UeKey ue = make_active(0);
  const size_t before = rrc.from_ngap.size();
  amf_sends(ue, error_indication(amf_id_of(ue), ran_id_of(ue), kSemantic));
  amf.send(0, error_indication({}, {}, kUnknownLocalId));
  amf_sends(ue, error_indication(5, 6, kUnknownLocalId));  // of no UE
  amf.send(0, {kInitiating, procedure::kErrorIndication, kIgnore, {}});
  // 10.5: an error in an ERROR INDICATION is not reported.
  amf_sends(ue, {kInitiating, procedure::kErrorIndication, kIgnore, {{9999, kReject, {0x00}}}});
  amf_sends(ue,
            {kInitiating, procedure::kErrorIndication, kIgnore, {{ie::kAmfUeId, kIgnore, {0xFF}}}});
  expect_silence();
  EXPECT_EQ(rrc.from_ngap.size(), before);
  EXPECT_TRUE(amf.connected());
}

}  // namespace
}  // namespace gstack::ran::ngap::test
