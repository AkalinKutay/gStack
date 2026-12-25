// The procedures about one UE without its PDU sessions (TS 38.413 V17.15.0 8.3, 8.6, 8.14).

#include <set>

#include "tests/ran/ngap_proc/support.h"

namespace gstack::ran::ngap::test {
namespace {

class NgapUe : public NgapTest {
 protected:
  NgapUe() {
    amf.listen();
    set_up_ng();
  }
  void uplink(UeKey ue, const Octets& message) {
    rrc.call([&](INgap& to) { to.uplink_nas(ue, message); });
  }
  Pdu uplink_nas(UeKey ue, const Octets& message) const {
    return answer(ue, kInitiating, procedure::kUplinkNas, kReject,
                  {{ie::kNasPdu, kReject, nas(message)}, {ie::kLocation, kIgnore, location()}});
  }
  Pdu capability_info(UeKey ue, const Octets& capability) const {
    return answer(ue, kInitiating, procedure::kCapabilityInfo, kReject,
                  {{ie::kUeCapability, kIgnore, nas(capability)}});
  }
  Pdu capability_check(UeKey ue, const std::vector<Ie>& ies = {}) const {
    return about(ue, kInitiating, procedure::kCapabilityCheck, kReject, ies);
  }
  Pdu modification(UeKey ue, const std::vector<Ie>& ies) const {
    return about(ue, kInitiating, procedure::kContextModification, kReject, ies);
  }
  Pdu modification_failure(UeKey ue, Cause why) const {
    return answer(ue, kUnsuccessful, procedure::kContextModification, kIgnore,
                  {{ie::kCause, kIgnore, cause(why)}});
  }
  Pdu release_complete(UeKey ue, const std::vector<unsigned>& sessions) const {
    std::vector<Ie> ies = {{ie::kLocation, kIgnore, location()}};
    if (!sessions.empty()) {
      ies.push_back({ie::kSessionsInReleaseComplete, kReject, session_ids(sessions)});
    }
    return answer(ue, kSuccessful, procedure::kContextRelease, kIgnore, ies);
  }
};

// --- NAS transport (8.6) ----------------------------------------------------------------------

TEST_F(NgapUe, InitialUeMessage) {
  const auto expected = [&](const Octets& id, const std::vector<Ie>& tmsi) {
    Pdu pdu{kInitiating,
            procedure::kInitialUeMessage,
            kIgnore,
            {{ie::kRanUeId, kReject, id},
             {ie::kNasPdu, kReject, nas({0x7E, 0x00, 0x41})},
             {ie::kLocation, kReject, location()},
             {ie::kEstablishmentCause, kIgnore, enumerated(5, 4)}}};  // mo-VoiceCall
    pdu.ies.insert(pdu.ies.end(), tmsi.begin(), tmsi.end());
    // Without it the AMF may leave the UE without a context (8.6.1.2).
    pdu.ies.push_back({ie::kContextRequest, kIgnore, enumerated(0, 0)});
    return pdu;
  };
  InitialUeInfo info{.ue = {UeIndex{0}, 1},
                     .nas = {0x7E, 0x00, 0x41},
                     .cause = EstablishmentCause::MoVoiceCall,
                     .selected_plmn = make_cell().plmn,
                     .tmsi = {},
                     .amf_set = 7};
  rrc.attach(info);
  EXPECT_EQ(next(1), expected(ran_id(0), {}));
  info.ue = {UeIndex{31}, 1};
  info.tmsi = FiveGSTmsi{.amf_set = 0x201, .amf_pointer = 0x21, .tmsi = 0xDEADBEEF};
  rrc.attach(info);
  Per tmsi;
  tmsi.bits(0, 2).bits(0x201, 10).bits(0x21, 6).number(0xDEADBEEF, 4);
  const Pdu message = next(32);
  EXPECT_EQ(message,
            expected(message.value(ie::kRanUeId), {{ie::kFiveGSTmsi, kReject, tmsi.done()}}));
}

TEST_F(NgapUe, RanUeIdsAreNotUsedAgain) {
  std::set<uint32_t> ids;
  for (uint16_t round = 1; round <= 3; ++round) {
    std::set<uint16_t> streams;
    for (uint16_t index = 0; index < kMaxUe; ++index) {
      const UeKey ue = attach(index, round);
      EXPECT_TRUE(ids.insert(ran_id_of(ue)).second);
      streams.insert(stream_of(ue));
    }
    EXPECT_EQ(streams.size(), kMaxUe);  // each has a stream of its own
    for (uint16_t index = 0; index < kMaxUe; ++index) {
      const UeKey ue{UeIndex{index}, round};
      amf_sends(ue, release_command(ue));
      rrc_gets<ContextReleaseCommand>();
      rrc.answer_next();
      EXPECT_EQ(next(stream_of(ue)).procedure, procedure::kContextRelease);
    }
  }
}

TEST_F(NgapUe, NasInBothDirections) {
  const UeKey ue = attach(5);
  const Octets longer(200, 0x5A);
  amf_sends(ue,
            about(ue, kInitiating, procedure::kDownlinkNas, kIgnore,
                  {{ie::kNasPdu, kReject, nas(longer)}, {ie::kUeAmbr, kIgnore, ambr(1000, 2000)}}));
  const auto& message = rrc_gets<DownlinkNas>();
  EXPECT_EQ(rrc.from_ngap.back().ue, ue);
  EXPECT_EQ(message.nas, longer);
  ASSERT_TRUE(message.ue_ambr);
  EXPECT_EQ(message.ue_ambr->dl, 1000U);
  EXPECT_EQ(message.ue_ambr->ul, 2000U);
  uplink(ue, {1, 2, 3});
  EXPECT_EQ(next(stream_of(ue)), uplink_nas(ue, {1, 2, 3}));
}

TEST_F(NgapUe, NasBeforeTheAmfAnswers) {
  const UeKey ue = attach(5);
  for (uint8_t i = 0; i < 9; ++i) uplink(ue, {i});
  expect_silence();  // UPLINK NAS TRANSPORT needs the AMF UE NGAP ID
  send_downlink_nas(ue);
  for (uint8_t i = 0; i < 8; ++i) EXPECT_EQ(next(stream_of(ue)), uplink_nas(ue, {i}));
  expect_silence();  // no more than that many are kept
  uplink(ue, {9});
  EXPECT_EQ(next(stream_of(ue)), uplink_nas(ue, {9}));
}

TEST_F(NgapUe, NasNonDelivery) {
  const UeKey ue = attach(5);
  send_downlink_nas(ue);
  rrc.call([&](INgap& to) {
    to.nas_not_delivered(ue, Octets{0x7E, 0x00, 0x56},
                         {NgapCause::Group::RadioNetwork, 21});  // radio-connection-with-ue-lost
  });
  EXPECT_EQ(next(stream_of(ue)), answer(ue, kInitiating, procedure::kNasNonDelivery, kReject,
                                        {{ie::kNasPdu, kIgnore, nas({0x7E, 0x00, 0x56})},
                                         {ie::kCause, kIgnore, cause({0, 21})}}));
}

// Without an AMF nothing can become of the UE.
TEST_F(NgapUe, NewUeWithoutAnAmf) {
  amf.abort();
  rrc_gets<AmfLost>();
  const UeKey ue{UeIndex{0}, 1};
  rrc.attach({.ue = ue,
              .nas = {0x7E},
              .cause = EstablishmentCause::MoData,
              .selected_plmn = make_cell().plmn,
              .tmsi = {},
              .amf_set = {}});
  EXPECT_EQ(rrc_gets<ContextReleaseCommand>().cause.group, NgapCause::Group::Transport);
  EXPECT_EQ(rrc.from_ngap.back().ue, ue);
  pass(kSecond);
  set_up_ng();
  uplink(ue, {1});
  rrc.answer_next();
  expect_silence();  // the new association has never had the UE
}

// --- Initial Context Setup (8.3.1) ------------------------------------------------------------

TEST_F(NgapUe, InitialContextSetup) {
  const UeKey ue = attach(0);
  amf_sends(ue, context_setup_request(ue, {{ie::kUeCapability, kIgnore, nas({5, 6})},
                                           {ie::kNasPdu, kIgnore, nas({0x7E, 0x02})}}));
  const auto& request = rrc_gets<ContextSetupRequest>();
  EXPECT_EQ(rrc.from_ngap.back().ue, ue);
  EXPECT_EQ(request.guami.set, 0x201);
  EXPECT_EQ(request.security.nea_mask, 0xE000);
  EXPECT_EQ(request.security.nia_mask, 0x6000);
  EXPECT_EQ(request.k_gnb.at(31), 31);
  EXPECT_FALSE(request.ue_ambr);
  EXPECT_TRUE(request.sessions.empty());
  EXPECT_EQ(request.nas, (Octets{0x7E, 0x02}));
  EXPECT_EQ(request.radio_capability, (Octets{5, 6}));
  expect_silence();
  rrc.answer_next();
  EXPECT_EQ(next(stream_of(ue)),
            answer(ue, kSuccessful, procedure::kInitialContextSetup, kIgnore, {}));
}

TEST_F(NgapUe, InitialContextSetupFails) {
  const UeKey ue = attach(0);
  const Octets sessions =
      sessions_to_set_up({{1, setup_request_transfer(1)}, {2, setup_request_transfer(1)}});
  amf_sends(ue, context_setup_request(ue, {}, sessions));
  EXPECT_EQ(rrc_gets<ContextSetupRequest>().sessions.size(), 2U);
  SessionResult first{};
  first.id = 1;
  first.cause = {NgapCause::Group::RadioNetwork, 22};
  rrc.call([&](INgap& to) {
    to.context_setup_result({.ue = ue,
                             .ok = false,
                             .cause = {NgapCause::Group::RadioNetwork, 24},
                             .sessions = {first}});
  });
  // Every session of the request has an entry (8.3.1.3).
  EXPECT_EQ(next(stream_of(ue)),
            answer(ue, kUnsuccessful, procedure::kInitialContextSetup, kIgnore,
                   {{ie::kSessionsFailedInContextFailure, kIgnore,
                     session_list({{1, unsuccessful_transfer(kNoRadioResources)},
                                   {2, unsuccessful_transfer(kRadioFailure)}})},
                    {ie::kCause, kIgnore, cause(kRadioFailure)}}));
  // There is no context now.
  amf_sends(ue, modification(ue, {}));
  EXPECT_EQ(next(stream_of(ue)), modification_failure(ue, kIncompatibleState));
  amf_sends(ue, context_setup_request(ue));
  rrc_gets<ContextSetupRequest>();
}

TEST_F(NgapUe, SecondInitialContextSetup) {
  const UeKey ue = make_active(0, 1);
  amf_sends(ue,
            context_setup_request(ue, {}, sessions_to_set_up({{2, setup_request_transfer(1)}})));
  EXPECT_EQ(next(stream_of(ue)),
            answer(ue, kUnsuccessful, procedure::kInitialContextSetup, kIgnore,
                   {{ie::kSessionsFailedInContextFailure, kIgnore,
                     session_list({{2, unsuccessful_transfer(kIncompatibleState)}})},
                    {ie::kCause, kIgnore, cause(kIncompatibleState)}}));
  expect_silence();
  EXPECT_EQ(count<ContextSetupRequest>(), 1U);
}

// The AMF takes the first answer for that of its first request.
TEST_F(NgapUe, SecondInitialContextSetupWhileTheFirstIsOpen) {
  const UeKey ue = attach(0);
  amf_sends(ue, context_setup_request(ue));
  rrc_gets<ContextSetupRequest>();
  amf_sends(ue, context_setup_request(ue));
  Pdu faulty = context_setup_request(ue);
  faulty.ies.erase(faulty.ies.begin() + 2);  // GUAMI
  amf_sends(ue, faulty);
  expect_silence();
  rrc.answer_next();
  EXPECT_EQ(next(stream_of(ue)),
            answer(ue, kSuccessful, procedure::kInitialContextSetup, kIgnore, {}));
  EXPECT_EQ(next(stream_of(ue)), answer(ue, kUnsuccessful, procedure::kInitialContextSetup, kIgnore,
                                        {{ie::kCause, kIgnore, cause(kIncompatibleState)}}));
  EXPECT_EQ(next(stream_of(ue)),
            answer(ue, kUnsuccessful, procedure::kInitialContextSetup, kIgnore,
                   {{ie::kCause, kIgnore, cause(kSyntaxReject)},
                    {ie::kDiagnostics, kIgnore, diagnostics({{}, {}, {}, {{0, ie::kGuami, 1}}})}}));
  expect_silence();
  EXPECT_EQ(count<ContextSetupRequest>(), 1U);
}

TEST_F(NgapUe, InitialContextSetupDuringTheRelease) {
  const UeKey ue = attach(0);  // there has never been a context
  amf_sends(ue, release_command(ue));
  rrc_gets<ContextReleaseCommand>();
  amf_sends(ue, context_setup_request(ue));
  EXPECT_EQ(next(stream_of(ue)), answer(ue, kUnsuccessful, procedure::kInitialContextSetup, kIgnore,
                                        {{ie::kCause, kIgnore, cause(kIncompatibleState)}}));
  expect_silence();
  EXPECT_EQ(count<ContextSetupRequest>(), 0U);
  rrc.answer_next();
  EXPECT_EQ(next(stream_of(ue)), release_complete(ue, {}));
}

// --- UE Context Modification (8.3.4) ----------------------------------------------------------

TEST_F(NgapUe, ContextModification) {
  const UeKey ue = make_active(0);
  const Octets key(32, 0xAA);
  amf_sends(
      ue, modification(ue, {{ie::kSecurityKey, kReject, key}, {ie::kUeAmbr, kIgnore, ambr(1, 2)}}));
  const auto& request = rrc_gets<ContextModificationRequest>();
  ASSERT_TRUE(request.k_gnb && request.ue_ambr);
  EXPECT_EQ(request.k_gnb->at(0), 0xAA);
  EXPECT_FALSE(request.security || request.new_guami);
  expect_silence();
  rrc.answer_next();
  EXPECT_EQ(next(stream_of(ue)),
            answer(ue, kSuccessful, procedure::kContextModification, kIgnore, {}));

  amf_sends(ue, modification(ue, {{ie::kSecurityKey, kReject, key}}));
  rrc_gets<ContextModificationRequest>();
  rrc.call([&](INgap& to) {
    to.context_modification_result(
        {.ue = ue, .ok = false, .cause = {NgapCause::Group::RadioNetwork, 24}});
  });
  EXPECT_EQ(next(stream_of(ue)), modification_failure(ue, kRadioFailure));
}

TEST_F(NgapUe, RefusedContextModificationWaits) {
  const UeKey ue = make_active(0);
  amf_sends(ue, modification(ue, {{ie::kSecurityKey, kReject, Octets(32, 0xAA)}}));
  rrc_gets<ContextModificationRequest>();
  amf_sends(ue, modification(ue, {{9999, kReject, {0x00}}}));
  expect_silence();
  rrc.answer_next();
  EXPECT_EQ(next(stream_of(ue)),
            answer(ue, kSuccessful, procedure::kContextModification, kIgnore, {}));
  Pdu failure = modification_failure(ue, kSyntaxReject);
  failure.ies.push_back({ie::kDiagnostics, kIgnore, diagnostics({{}, {}, {}, {{0, 9999, 0}}})});
  EXPECT_EQ(next(stream_of(ue)), failure);
}

TEST_F(NgapUe, NewAmfUeId) {
  const UeKey ue = make_active(0);
  const UeKey other = make_active(1);
  const auto rename = [&](uint64_t id) {
    return modification(ue, {{ie::kNewAmfUeId, kReject, amf_id(id)}});
  };
  amf_sends(ue, rename(amf_id_of(other)));
  EXPECT_EQ(next(stream_of(ue)), modification_failure(ue, kSemantic));
  amf_sends(ue, rename(0x77777));
  rrc_gets<ContextModificationRequest>();
  rrc.answer_next();
  Pdu expected = answer(ue, kSuccessful, procedure::kContextModification, kIgnore, {});
  expected.ies.at(0).value = amf_id(0x77777);  // from now on (8.3.4.2)
  EXPECT_EQ(next(stream_of(ue)), expected);
  uplink(ue, {1});
  expected = uplink_nas(ue, {1});
  expected.ies.at(0).value = amf_id(0x77777);
  EXPECT_EQ(next(stream_of(ue)), expected);
}

// --- UE Context Release (8.3.2, 8.3.3) --------------------------------------------------------

TEST_F(NgapUe, ReleaseByTheAmf) {
  const UeKey ue = make_active(0, 3);
  amf_sends(ue, release_command(ue));
  const auto& command = rrc_gets<ContextReleaseCommand>();
  EXPECT_EQ(command.cause.group, NgapCause::Group::Nas);
  EXPECT_EQ(command.cause.value, 0);
  expect_silence();

  // Until RRC has finished, the procedures below are not compatible with the state (10.4).
  amf_sends(ue, release_command(ue));
  EXPECT_EQ(next(stream_of(ue)),
            error_indication(amf_id_of(ue), ran_id_of(ue), kIncompatibleState,
                             Diagnostics{procedure::kContextRelease, 0, {}, {}}));
  amf_sends(ue, capability_check(ue));
  EXPECT_EQ(next(stream_of(ue)),
            error_indication(amf_id_of(ue), ran_id_of(ue), kIncompatibleState,
                             Diagnostics{procedure::kCapabilityCheck, 0, {}, {}}));
  amf_sends(ue, modification(ue, {}));
  EXPECT_EQ(next(stream_of(ue)), modification_failure(ue, kIncompatibleState));

  rrc.answer_all();
  EXPECT_EQ(next(stream_of(ue)), release_complete(ue, {3}));
  EXPECT_FALSE(rrc.knows(ue));
  amf_sends(ue, release_command(ue));
  EXPECT_EQ(next(stream_of(ue)), error_indication(amf_id_of(ue), ran_id_of(ue), kUnknownLocalId));
}

// The first message of the AMF may be the release.
TEST_F(NgapUe, ReleaseAsTheFirstMessage) {
  const UeKey ue = attach(0);
  amf_sends(ue, release_command(ue));
  rrc_gets<ContextReleaseCommand>();
  rrc.answer_next();
  EXPECT_EQ(next(stream_of(ue)), release_complete(ue, {}));
}

TEST_F(NgapUe, ReleaseRequest) {
  const UeKey ue = make_active(0, 3);
  const std::vector<PduSessionId> active = {3};
  rrc.call([&](INgap& to) {
    to.request_release(ue, {NgapCause::Group::RadioNetwork, 20}, active);
  });
  EXPECT_EQ(next(stream_of(ue)), answer(ue, kInitiating, procedure::kContextReleaseRequest, kReject,
                                        {{ie::kSessionsInReleaseRequest, kReject, session_ids({3})},
                                         {ie::kCause, kIgnore, cause(kUserInactivity)}}));
  amf_sends(ue, release_command(ue));
  rrc_gets<ContextReleaseCommand>();
  pass(0);
  pass(60 * kSecond);  // RRC may take its time
  expect_silence();
  rrc.answer_next();
  EXPECT_EQ(next(stream_of(ue)), release_complete(ue, {3}));
}

TEST_F(NgapUe, ReleaseRequestThatNobodyAnswers) {
  const UeKey ue = make_active(0, 3);
  const std::vector<PduSessionId> active = {3};
  rrc.call([&](INgap& to) {
    to.request_release(ue, {NgapCause::Group::RadioNetwork, 20}, active);
  });
  EXPECT_EQ(next(stream_of(ue)).procedure, procedure::kContextReleaseRequest);
  pass(0);
  pass(10 * kSecond - 1);
  expect_silence();
  EXPECT_EQ(count<ContextReleaseCommand>(), 0U);
  pass(1);
  EXPECT_EQ(next(), gnb_reset(kNgranReason, {amf_id_of(ue), ran_id_of(ue)}));
  rrc_gets<ContextReleaseCommand>();
  rrc.answer_next();
  EXPECT_FALSE(rrc.knows(ue));
  expect_silence();
}

// The NG RESET of the AMF has ended the connection; there is nothing left to give up.
TEST_F(NgapUe, ReleaseRequestAndThenAReset) {
  const UeKey ue = make_active(0);
  rrc.call([&](INgap& to) { to.request_release(ue, {NgapCause::Group::RadioNetwork, 20}, {}); });
  EXPECT_EQ(next(stream_of(ue)).procedure, procedure::kContextReleaseRequest);
  const std::vector<Connection> named = {{amf_id_of(ue), ran_id_of(ue)}};
  amf.send(0, {kInitiating,
               procedure::kNgReset,
               kReject,
               {{ie::kCause, kIgnore, cause(kOverloadedAmf)},
                {ie::kResetType, kReject, reset_part(named)}}});
  rrc_gets<ResetUes>();
  pass(0);
  pass(60 * kSecond);  // RRC takes its time
  expect_silence();
  EXPECT_EQ(count<ContextReleaseCommand>(), 0U);
  rrc.answer_next();
  EXPECT_EQ(next().procedure, procedure::kNgReset);
}

// What NGAP still has for the UE is not for the next one with the index either.
TEST_F(NgapUe, RrcReleasesTheUeFirst) {
  const UeKey ue = attach(0);
  rrc.call([&](INgap& to) {
    to.request_release(ue, {NgapCause::Group::RadioNetwork, 20}, {});  // tells RRC to release it
    to.context_released(ue, {});
  });
  EXPECT_EQ(next(), gnb_reset(kUserInactivity, {{}, ran_id_of(ue)}));
  expect_silence();
  EXPECT_EQ(count<ContextReleaseCommand>(), 0U);
}

// An AMF that has never answered cannot be asked: UE CONTEXT RELEASE REQUEST needs its identifier.
TEST_F(NgapUe, ReleaseRequestWithoutAnAmfUeId) {
  const UeKey ue = attach(0);
  rrc.call([&](INgap& to) { to.request_release(ue, {NgapCause::Group::RadioNetwork, 20}, {}); });
  EXPECT_EQ(count<ContextReleaseCommand>(), 0U);
  EXPECT_EQ(next(), gnb_reset(kUserInactivity, {{}, ran_id_of(ue)}));
  EXPECT_EQ(rrc_gets<ContextReleaseCommand>().cause.value, 20);
  rrc.answer_next();
  expect_silence();
}

TEST_F(NgapUe, ReleaseRequestCrossesTheCommand) {
  const UeKey ue = make_active(0);
  amf_sends(ue, release_command(ue));
  rrc_gets<ContextReleaseCommand>();
  rrc.call([&](INgap& to) { to.request_release(ue, {NgapCause::Group::RadioNetwork, 20}, {}); });
  expect_silence();
  rrc.answer_next();
  EXPECT_EQ(next(stream_of(ue)), release_complete(ue, {}));
}

// --- UE radio capability (8.6.2.2, 8.14) ------------------------------------------------------

TEST_F(NgapUe, CapabilityInfo) {
  const UeKey ue = make_active(0);
  const auto ask = [&] {
    amf_sends(ue, about(ue, kInitiating, procedure::kDownlinkNas, kIgnore,
                        {{ie::kNasPdu, kReject, nas({0x7E})},
                         {ie::kCapabilityWanted, kIgnore, enumerated(0, 0)}}));
    rrc_gets<DownlinkNas>();
  };
  ask();
  expect_silence();  // there is none yet
  const Octets capability = {1, 2, 3};
  rrc.call([&](INgap& to) { to.radio_capability(ue, capability); });
  EXPECT_EQ(next(stream_of(ue)), capability_info(ue, capability));
  ask();
  EXPECT_EQ(next(stream_of(ue)), capability_info(ue, capability));
  const Octets newer(40'000, 7);  // several RRC segments
  rrc.call([&](INgap& to) { to.radio_capability(ue, newer); });
  EXPECT_EQ(next(stream_of(ue)), capability_info(ue, newer));
  ask();
  EXPECT_EQ(next(stream_of(ue)), capability_info(ue, newer));
}

TEST_F(NgapUe, CapabilityFromTheAmf) {
  const UeKey ue = attach(0);
  amf_sends(
      ue, about(ue, kInitiating, procedure::kDownlinkNas, kIgnore,
                {{ie::kNasPdu, kReject, nas({0x7E})}, {ie::kUeCapability, kIgnore, nas({8, 9})}}));
  rrc_gets<DownlinkNas>();
  amf_sends(ue, capability_check(ue));
  EXPECT_EQ(rrc_gets<CapabilityCheckRequest>().radio_capability, (Octets{8, 9}));
  amf_sends(ue, context_setup_request(ue));
  EXPECT_EQ(rrc_gets<ContextSetupRequest>().radio_capability, (Octets{8, 9}));
  rrc.answer_all();
  next(stream_of(ue));
  next(stream_of(ue));
  amf_sends(ue, capability_check(ue, {{ie::kUeCapability, kIgnore, nas({4})}}));
  EXPECT_EQ(rrc_gets<CapabilityCheckRequest>().radio_capability, (Octets{4}));
  // Only one of the UE itself is reported.
  amf_sends(ue, about(ue, kInitiating, procedure::kDownlinkNas, kIgnore,
                      {{ie::kNasPdu, kReject, nas({0x7E})},
                       {ie::kCapabilityWanted, kIgnore, enumerated(0, 0)}}));
  rrc_gets<DownlinkNas>();
  expect_silence();
}

// RRC has the newest one: from the AMF with the context, later from the UE.
TEST_F(NgapUe, OldCapabilityFromTheAmf) {
  const auto old_one = [&](UeKey ue) {
    amf_sends(ue, about(ue, kInitiating, procedure::kDownlinkNas, kIgnore,
                        {{ie::kNasPdu, kReject, nas({0x7E})},
                         {ie::kUeCapability, kIgnore, nas({'O', 'L', 'D'})}}));
    rrc_gets<DownlinkNas>();
  };
  const auto check = [&](UeKey ue) {
    amf_sends(ue, capability_check(ue));
    return rrc_gets<CapabilityCheckRequest>().radio_capability;
  };
  const Octets of_ue = {'N', 'E', 'W'};
  const UeKey first = attach(0);
  old_one(first);
  amf_sends(first, context_setup_request(first, {{ie::kUeCapability, kIgnore, nas({'I'})}}));
  EXPECT_EQ(rrc_gets<ContextSetupRequest>().radio_capability, (Octets{'I'}));
  EXPECT_TRUE(check(first).empty());
  rrc.answer_all();
  EXPECT_EQ(next(stream_of(first)).procedure, procedure::kInitialContextSetup);
  EXPECT_EQ(next(stream_of(first)).procedure, procedure::kCapabilityCheck);

  const UeKey second = make_active(1);
  old_one(second);
  EXPECT_EQ(check(second), (Octets{'O', 'L', 'D'}));
  rrc.call([&](INgap& to) { to.radio_capability(second, of_ue); });
  EXPECT_EQ(next(stream_of(second)), capability_info(second, of_ue));
  EXPECT_TRUE(check(second).empty());
}

TEST_F(NgapUe, CapabilityCheck) {
  const UeKey ue = attach(0);  // also without a context (8.14.2.2)
  const auto response = [&](unsigned supported) {
    return answer(ue, kSuccessful, procedure::kCapabilityCheck, kIgnore,
                  {{ie::kImsVoice, kReject, enumerated(supported, 1)}});
  };
  amf_sends(ue, capability_check(ue));
  EXPECT_TRUE(rrc_gets<CapabilityCheckRequest>().radio_capability.empty());
  rrc.answer_next();
  EXPECT_EQ(next(stream_of(ue)), response(0));
  amf_sends(ue, capability_check(ue));
  rrc_gets<CapabilityCheckRequest>();
  rrc.call([&](INgap& to) { to.capability_check_result(ue, false); });
  EXPECT_EQ(next(stream_of(ue)), response(1));
}

}  // namespace
}  // namespace gstack::ran::ngap::test
