#include <algorithm>
#include <variant>

#include "tests/core/amf_gmm/toy_fixture.h"

// Identification 5.4.3, 5G AKA 5.4.1.3, security mode control 5.4.2 and the acceptance of
// uplink messages 4.4.4.3, all of TS 24.501 V17.18.1
namespace gstack::core::amf::test {
namespace {

using nas::MmCause;
using nas::MmType;
using nas::RegistrationKind;

class SecurityTest : public ToyNetwork {
 protected:
  using ToyNetwork::ToyNetwork;
  std::vector<AbandonReason> abandoned() const {
    std::vector<AbandonReason> reasons;
    for (const auto& call : n_.ausf.abandon_calls) {
      reasons.push_back(call.reason);
    }
    return reasons;
  }
  void expect_authentication_reject() {
    ASSERT_FALSE(ue_.received.empty());
    EXPECT_EQ(ue_.received.back(), MmType::authentication_reject);
    EXPECT_EQ(n_.gmm.connection_count(), 0U);
    EXPECT_EQ(n_.n2.releases.back().cause.group, 2);  // NAS, authentication-failure
    EXPECT_EQ(n_.n2.releases.back().cause.value, 1);
    EXPECT_EQ(n_.ausf.running(), 0U);
  }
};

// Written by hand from tables 8.2.1.1.1, 8.2.21.1.1 and 8.2.25.1.1
TEST_F(SecurityTest, MessagesOnTheWire) {
  n_.initial(kFirst, ue_.initial());
  const Bytes challenge = *n_.next(kFirst);
  const fakes::FakeSecurity::Generate& vector = fakes::fake_security().generated.at(0);
  const std::string text = hex(challenge);
  EXPECT_EQ(text.substr(0, 14), "7E005600020000");
  EXPECT_EQ(text.substr(14, 2 + 32 + 4), "21" + hex(vector.rand.v) + "2010");
  EXPECT_EQ(challenge.size(), 7U + 17 + 18);
  n_.uplink(kFirst, *ue_.receive(challenge));
  ue_.receive(*n_.next(kFirst));
  EXPECT_EQ(hex(ue_.plain.back()), "7E005D220004E0E0E0E0E1360102");  // with RINMR, 9.11.3.12
}

TEST_F(SecurityTest, SecurityModeCommandWithRinmrOnTheWire) {
  register_ue();
  ue_.leave();
  Bytes pdu = ue_.initial();
  pdu.at(3) ^= 1;
  n_.initial(kSecond, pdu);
  n_.run_until(kSecond, ue_, MmType::security_mode_command);
  EXPECT_EQ(hex(ue_.plain.back()), "7E005D220104E0E0E0E0E1360102");
}

TEST_F(SecurityTest, IdentityRequestOnTheWire) {
  nas::RegistrationRequest request = ue_.request(RegistrationKind::initial);
  request.mobile_identity = nas::Guti{};
  n_.initial(kFirst, ue_.initial(request));
  EXPECT_EQ(hex(*n_.next(kFirst)), "7E005B01");
}

// ---- 5G AKA

TEST_F(SecurityTest, WrongResponseAfterSuci) {
  ue_.wrong_response = true;
  n_.attach(kFirst, ue_);
  expect_authentication_reject();
  EXPECT_FALSE(ue_.was_protected.back());
  EXPECT_EQ(abandoned(), std::vector{AbandonReason::wrong_response});
  EXPECT_TRUE(n_.ausf.confirm_calls.empty());  // the SEAF has seen it before the AUSF
  EXPECT_EQ(n_.gmm.find(kSupi), nullptr);
}

// 5.4.1.3.5: with a 5G-GUTI the AMF asks for the SUCI and tries again.
TEST_F(SecurityTest, WrongResponseAfterGuti) {
  register_and_release();
  Bytes pdu = ue_.initial();
  pdu.at(3) ^= 1;
  ue_.wrong_response = true;
  ue_.received.clear();
  n_.initial(kSecond, pdu);
  n_.step(kSecond, ue_);
  EXPECT_EQ(n_.state(kSecond), State::identification);
  ue_.wrong_response = false;
  n_.run(kSecond, ue_);
  EXPECT_EQ(ue_.received,
            (std::vector{MmType::authentication_request, MmType::identity_request,
                         MmType::authentication_request, MmType::security_mode_command,
                         MmType::registration_accept}));
  EXPECT_TRUE(std::holds_alternative<Supi>(n_.ausf.authenticate_calls.at(1).id));
  EXPECT_TRUE(std::holds_alternative<Suci>(n_.ausf.authenticate_calls.at(2).id));
  EXPECT_EQ(n_.state(kSecond), State::registered);
}

TEST_F(SecurityTest, HomeNetworkFindsTheWrongResponse) {
  n_.ausf.confirm_faults.fail(Errc::permission_denied);
  n_.attach(kFirst, ue_);
  EXPECT_EQ(ue_.received.back(), MmType::authentication_reject);
}

TEST_F(SecurityTest, ResponseWithoutRes) {
  n_.initial(kFirst, ue_.initial());
  n_.next(kFirst);
  n_.uplink(kFirst, encode(nas::AuthenticationResponse{}));
  n_.run(kFirst, ue_);
  expect_authentication_reject();
}

// core-network.md 2.4: K or OPc of the USIM and the database differ.
TEST_F(SecurityTest, MacFailureTwice) {
  ue_.keys = fakes::make_subscriber("001010000000002").keys;
  n_.attach(kFirst, ue_);
  EXPECT_EQ(ue_.received,
            (std::vector{MmType::authentication_request, MmType::identity_request,
                         MmType::authentication_request, MmType::authentication_reject}));
  expect_authentication_reject();
  EXPECT_EQ(abandoned(), (std::vector{AbandonReason::mac_failure, AbandonReason::mac_failure}));
}

TEST_F(SecurityTest, SeparationBitIsNotSet) {
  n_.udm.find(kSupi)->amf_field = 0;
  n_.attach(kFirst, ue_);
  expect_authentication_reject();
  EXPECT_EQ(abandoned(), (std::vector{AbandonReason::non_5g_authentication,
                                      AbandonReason::non_5g_authentication}));
}

TEST_F(SecurityTest, SynchFailure) {
  ue_.sqn_ms = Sqn{0x123456} << 5;
  n_.initial(kFirst, ue_.initial());
  const Bytes challenge = *n_.next(kFirst);
  const Bytes failure = *ue_.receive(challenge);
  n_.uplink(kFirst, failure);
  ASSERT_EQ(n_.ausf.authenticate_calls.size(), 2U);
  EXPECT_EQ(abandoned(), std::vector{AbandonReason::synch_failure});
  const auto& resync = n_.ausf.authenticate_calls[1].resync;
  ASSERT_TRUE(resync);
  EXPECT_EQ(resync->rand.v, fakes::fake_security().generated.at(0).rand.v);
  EXPECT_EQ(resync->auts.v, fakes::FakeAka(ue_.keys).make_auts(resync->rand, Sqn{0x123456} << 5).v);
  EXPECT_EQ(std::get<Suci>(n_.ausf.authenticate_calls[1].id).output, ue_.suci.output);
  // The answer to a retransmission of the first challenge comes late.
  n_.uplink(kFirst, failure);
  EXPECT_EQ(n_.ausf.authenticate_calls.size(), 2U);
  EXPECT_EQ(n_.state(kFirst), State::authentication);
  n_.run(kFirst, ue_);
  EXPECT_EQ(n_.state(kFirst), State::registered);
}

TEST_F(SecurityTest, SynchFailureTwice) {
  ue_.refuse_challenge = MmCause::synch_failure;
  n_.initial(kFirst, ue_.initial());
  n_.step(kFirst, ue_);
  ue_.sqn_ms += 32;  // another AUTS
  n_.run(kFirst, ue_);
  EXPECT_EQ(ue_.received,
            (std::vector{MmType::authentication_request, MmType::authentication_request,
                         MmType::registration_reject}));
  EXPECT_EQ(ue_.reject_cause, MmCause::ue_identity_not_derived);
  EXPECT_EQ(n_.gmm.connection_count(), 0U);
  EXPECT_EQ(n_.ausf.running(), 0U);
}

TEST_F(SecurityTest, SynchFailureWhileTheDatabaseIsDown) {
  ue_.sqn_ms = Sqn{100} << 5;
  n_.udm.auth_vector_faults.fail(Errc::io_error, 1, 1);
  n_.attach(kFirst, ue_);
  EXPECT_EQ(ue_.received, std::vector{MmType::authentication_request});
  EXPECT_TRUE(n_.n2.released(kFirst));
}

// 5.4.1.3.7 e: the same challenge with another ngKSI
TEST_F(SecurityTest, NgksiInUse) {
  n_.initial(kFirst, ue_.initial());
  const Bytes first = *n_.next(kFirst);
  ue_.ngksi = 0;
  n_.uplink(kFirst, *ue_.receive(first));
  const Bytes second = *n_.next(kFirst);
  EXPECT_EQ(first[3], 0);
  EXPECT_EQ(second[3], 1);
  EXPECT_TRUE(std::equal(first.begin() + 4, first.end(), second.begin() + 4, second.end()));
  EXPECT_EQ(n_.ausf.authenticate_calls.size(), 1U);
  n_.uplink(kFirst, *ue_.receive(second));
  n_.run(kFirst, ue_);
  EXPECT_EQ(n_.state(kFirst), State::registered);
  EXPECT_EQ(context().security->ngksi(), 1);
}

// The UE bars the cell after three failures in a row, so the third one ends it (5.4.1.3.7).
TEST_F(SecurityTest, NoMoreThanThreeFailures) {
  ue_.refuse_challenge = MmCause::ngksi_already_in_use;
  n_.attach(kFirst, ue_);
  EXPECT_EQ(std::count(ue_.received.begin(), ue_.received.end(), MmType::authentication_request),
            3);
  EXPECT_EQ(ue_.reject_cause, MmCause::ue_identity_not_derived);
  EXPECT_EQ(n_.ausf.running(), 0U);
}

// 5.4.1.3.2: not the value that the UE has reported
TEST_F(SecurityTest, NewNgksiDiffersFromTheReportedOne) {
  nas::RegistrationRequest request = ue_.request(RegistrationKind::initial);
  request.ngksi = {0, false};
  request.non_current_ngksi = nas::KeySetId{1, false};
  n_.initial(kFirst, encode(request));
  EXPECT_EQ((*n_.next(kFirst)).at(3), 2);
}

// ---- Security mode control

// The octets come back as they were received, also those that gStack does not know (5.4.2.2).
TEST_F(SecurityTest, ReplaysTheWholeUeSecurityCapability) {
  ue_.capability = {{0xF0, 0x70, 0xE0, 0x60, 0x12, 0x34, 0x56, 0x78}, 8};
  n_.attach(kFirst, ue_);
  EXPECT_EQ(n_.state(kFirst), State::registered);
  EXPECT_EQ(context().security_capability, ue_.capability);
}

// Bidding down (TS 33.501 6.7.2): somebody removes the strong algorithms from the first message.
TEST_F(SecurityTest, UeSecurityCapabilityChangedOnTheWay) {
  nas::RegistrationRequest request = ue_.request(RegistrationKind::initial);
  request.ue_security_capability->octets[0] = 0x80;
  n_.initial(kFirst, encode(request));
  n_.run(kFirst, ue_);
  EXPECT_EQ(ue_.received.back(), MmType::security_mode_command);
  EXPECT_EQ(n_.gmm.connection_count(), 0U);
  EXPECT_EQ(n_.gmm.registered_count(), 0U);
  EXPECT_TRUE(n_.n2.setups.empty());
  EXPECT_EQ(n_.gmm.find(kSupi), nullptr);
}

TEST_F(SecurityTest, UeThatDoesNotCompareItsCapability) {
  ue_.ignores_replayed_capability = true;
  ue_.initial();  // the whole message for the SECURITY MODE COMPLETE
  nas::RegistrationRequest request = ue_.request(RegistrationKind::initial);
  request.ue_security_capability->octets[0] = 0x80;
  n_.initial(kFirst, encode(request));
  n_.run(kFirst, ue_);
  EXPECT_EQ(ue_.reject_cause, MmCause::ue_security_capabilities_mismatch);
  EXPECT_TRUE(ue_.was_protected.back());
  EXPECT_EQ(n_.gmm.registered_count(), 0U);
  EXPECT_EQ(n_.gmm.connection_count(), 0U);
}

TEST_F(SecurityTest, CompleteWithoutTheRequest) {
  ue_.change_complete = [](nas::SecurityModeComplete& m) { m.nas_message_container.reset(); };
  n_.attach(kFirst, ue_);
  EXPECT_EQ(n_.state(kFirst), State::registered);  // with the cleartext elements
  EXPECT_EQ(context().drx, nas::DrxCycle::not_specified);
  EXPECT_FALSE(last<nas::RegistrationAccept>(ue_).negotiated_drx);
}

TEST_F(SecurityTest, CompleteWithSomethingElse) {
  static constexpr std::array<uint8_t, 3> kComplete{0x7E, 0x00, 0x43};
  ue_.change_complete = [](nas::SecurityModeComplete& m) {
    m.nas_message_container = BytesView(kComplete);
  };
  n_.attach(kFirst, ue_);
  EXPECT_EQ(n_.state(kFirst), State::registered);
}

TEST_F(SecurityTest, CompleteWithAnUndecodableRequest) {
  static constexpr std::array<uint8_t, 3> kBroken{0x7E, 0x00, 0x41};
  ue_.change_complete = [](nas::SecurityModeComplete& m) {
    m.nas_message_container = BytesView(kBroken);
  };
  n_.attach(kFirst, ue_);
  EXPECT_EQ(ue_.reject_cause, MmCause::invalid_mandatory_information);
  EXPECT_EQ(n_.gmm.connection_count(), 0U);
}

// The MAC is right, but the container is not (5.4.2.2 b).
TEST_F(SecurityTest, ContainerThatCannotBeDeciphered) {
  register_and_release();
  nas::RegistrationRequest outer;
  outer.registration_type = {RegistrationKind::mobility_updating, false};
  outer.ngksi = {ue_.ngksi, false};
  outer.mobile_identity = *ue_.guti;
  outer.ue_security_capability = ue_.capability;
  static constexpr std::array<uint8_t, 4> kNoise{1, 2, 3, 4};
  ue_.initial(RegistrationKind::mobility_updating);
  outer.nas_message_container = BytesView(kNoise);
  n_.initial(kSecond, ue_.security->protect(encode(outer), SecurityHeader::integrity));
  EXPECT_EQ(n_.state(kSecond), State::authentication);
  n_.run_until(kSecond, ue_, MmType::security_mode_command);
  EXPECT_TRUE(
      last<nas::SecurityModeCommand>(ue_).additional_information->retransmit_initial_message);
}

// 5.4.2.4 with table 9.3.1
TEST_F(SecurityTest, SecurityModeCompleteNeedsTheNewContext) {
  n_.initial(kFirst, ue_.initial());
  Bytes complete = *n_.run_until(kFirst, ue_, MmType::security_mode_command);
  Bytes wrong = complete;
  wrong.at(3) ^= 1;
  n_.uplink(kFirst, wrong);
  n_.uplink(kFirst, encode(nas::SecurityModeComplete{}));
  EXPECT_EQ(n_.state(kFirst), State::security_mode);
  // The header of the SECURITY MODE COMPLETE with another message
  NasEnd copy = *ue_.security;
  n_.uplink(kFirst, copy.protect(encode(nas::RegistrationComplete{}),
                                 SecurityHeader::integrity_ciphered_new_context));
  EXPECT_EQ(n_.state(kFirst), State::security_mode);
  EXPECT_EQ(n_.gmm.registered_count(), 0U);
}

// ---- What is accepted: 4.4.4.3, 4.4.5

TEST_F(SecurityTest, OnlyProtectedAndCipheredMessagesAfterTheExchangeIsSecure) {
  register_ue();
  nas::UlNasTransport message;
  static constexpr std::array<uint8_t, 4> kPayload{0x2E, 1, 1, 0xC1};
  message.payload = BytesView(kPayload);
  message.pdu_session_id = 1;

  n_.uplink(kFirst, encode(message));
  n_.uplink(kFirst, encode(ue_.request(RegistrationKind::initial)));
  n_.uplink(kFirst, ue_.security->protect(encode(message), SecurityHeader::integrity));
  n_.uplink(kFirst, ue_.security->protect(encode(message), SecurityHeader::integrity_new_context));
  n_.uplink(kFirst,
            ue_.security->protect(encode(message), SecurityHeader::integrity_ciphered_new_context));
  EXPECT_EQ(n_.procedures.transports, 0);

  Bytes good = ue_.secured(message);
  Bytes wrong = good;
  wrong.at(2) ^= 1;
  n_.uplink(kFirst, wrong);
  EXPECT_EQ(n_.procedures.transports, 0);
  n_.uplink(kFirst, good);
  EXPECT_EQ(n_.procedures.transports, 1);
  n_.uplink(kFirst, good);  // replay, 4.4.3.2
  EXPECT_EQ(n_.procedures.transports, 1);
  EXPECT_EQ(n_.state(kFirst), State::registered);
}

TEST_F(SecurityTest, InitialMessageCannotBeReplayed) {
  register_and_release();
  const Bytes pdu = ue_.initial(RegistrationKind::mobility_updating);
  n_.initial(kSecond, pdu);
  EXPECT_EQ(n_.state(kSecond), State::accept_sent);
  n_.initial({3}, pdu);
  EXPECT_EQ(n_.state({3}), State::authentication);
  EXPECT_EQ(n_.state(kSecond), State::accept_sent);
}

// 4.4.2.5: the ngKSI has to name the security context that the AMF has.
TEST_F(SecurityTest, OtherNgksiMeansOtherKeys) {
  register_and_release();
  nas::RegistrationRequest request = ue_.request(RegistrationKind::mobility_updating);
  request.ngksi.value = 5;
  n_.initial(kSecond, ue_.initial(request));
  EXPECT_EQ(n_.state(kSecond), State::authentication);
  request.ngksi = {ue_.ngksi, true};  // mapped from EPS
  n_.initial({3}, ue_.initial(request));
  EXPECT_EQ(n_.state({3}), State::authentication);
}

TEST_F(SecurityTest, ServiceRequestWithoutContext) {
  nas::ServiceRequest request;
  request.ngksi = {0, false};
  request.s_tmsi = {1, 0, 0x12345678};
  n_.initial(kFirst, encode(request));
  EXPECT_EQ(n_.procedures.service_requests, 1);
  EXPECT_EQ(hex(*n_.next(kFirst)), "7E004D09");
  EXPECT_EQ(n_.gmm.connection_count(), 0U);
}

TEST_F(SecurityTest, VerifiedServiceRequest) {
  register_and_release();
  nas::ServiceRequest inner;
  inner.ngksi = {ue_.ngksi, false};
  inner.service_type = nas::ServiceType::data;
  inner.s_tmsi = ue_.guti->s_tmsi;
  nas::ServiceRequest outer = inner;
  inner.uplink_data_status = nas::PduSessionSet{2};
  const Bytes container = ue_.security->cipher(encode(inner));
  outer.nas_message_container = BytesView(container);
  const uint32_t count = ue_.security->ul_count;
  n_.initial(kSecond, ue_.security->protect(encode(outer), SecurityHeader::integrity));
  EXPECT_EQ(n_.procedures.service_requests, 1);
  EXPECT_EQ(n_.state(kSecond), State::registered);
  EXPECT_EQ(n_.n2.setups.at(1).setup.kgnb, context().security->derive_kgnb(count));
  n_.run(kSecond, ue_);
  EXPECT_EQ(ue_.received.back(), MmType::service_accept);
}

// 5.5.1.3.8 a 1: whoever uses the new 5G-GUTI has got it.
TEST_F(SecurityTest, ServiceRequestConfirmsTheNewGuti) {
  register_and_release();
  const nas::Guti old = *ue_.guti;
  n_.initial(kSecond, ue_.initial(RegistrationKind::mobility_updating));
  n_.run_until(kSecond, ue_, MmType::registration_accept);
  n_.gmm.on_connection_lost(kSecond);  // with the COMPLETE
  ue_.leave();
  EXPECT_EQ(context().old_guti, old);
  nas::ServiceRequest request;
  request.ngksi = {ue_.ngksi, false};
  request.s_tmsi = ue_.guti->s_tmsi;
  n_.initial({3}, ue_.security->protect(encode(request), SecurityHeader::integrity));
  EXPECT_EQ(n_.state({3}), State::registered);
  EXPECT_FALSE(context().old_guti);
  EXPECT_EQ(n_.gmm.find(old.s_tmsi), nullptr);
}

// TS 33.501 V17.16.0 6.8.1.2.2: K_gNB comes from the message that started the connection, whatever
// the UE sends before the gNB gets the key.
TEST_F(SecurityTest, KgnbBelongsToTheMessageThatStartedTheConnection) {
  register_and_release();
  n_.procedures.answers_service_requests = false;
  nas::ServiceRequest request;
  request.ngksi = {ue_.ngksi, false};
  request.s_tmsi = ue_.guti->s_tmsi;
  const uint32_t count = ue_.security->ul_count;
  n_.initial(kSecond, ue_.security->protect(encode(request), SecurityHeader::integrity));
  ASSERT_EQ(n_.state(kSecond), State::registered);
  Connection& c = *n_.gmm.find(kSecond);
  EXPECT_TRUE(n_.gmm.send(c, nas::MmStatus{}));
  n_.step(kSecond, ue_);
  n_.uplink(kSecond, ue_.secured(nas::MmStatus{}));
  n_.uplink(kSecond, ue_.secured(nas::MmStatus{}));
  ASSERT_EQ(context().security->last_ul_count(), count + 2);

  EXPECT_TRUE(n_.gmm.send_with_resources(c, nas::ServiceAccept{}, {}));
  EXPECT_EQ(n_.n2.setups.at(1).setup.kgnb, context().security->derive_kgnb(count));
}

// 4.4.4.3, note 2: the UE stops before the exchange is secure.
TEST_F(SecurityTest, UnverifiedDeregistrationTouchesNoContext) {
  register_ue();
  nas::UeDeregistrationRequest request;
  request.mobile_identity = *ue_.guti;
  n_.initial(kSecond, encode(request));
  EXPECT_EQ(n_.procedures.deregistration_requests, 1);
  EXPECT_EQ(n_.gmm.find(kSecond), nullptr);
  EXPECT_EQ(n_.state(kFirst), State::registered);
  EXPECT_TRUE(context().registered);
}

TEST_F(SecurityTest, UnknownMessageGetsAStatus) {
  register_ue();
  n_.uplink(kFirst,
            ue_.security->protect(Bytes{0x7E, 0x00, 0x7F}, SecurityHeader::integrity_ciphered));
  n_.run(kFirst, ue_);
  EXPECT_EQ(ue_.received.back(), MmType::mm_status);
  EXPECT_EQ(last<nas::MmStatus>(ue_).cause, MmCause::message_type_not_implemented);
  EXPECT_EQ(n_.state(kFirst), State::registered);
}

// 7.3.2 c
TEST_F(SecurityTest, TransportWithAnInvalidPduSessionId) {
  register_ue();
  static constexpr std::array<uint8_t, 4> kPayload{0x2E, 0, 1, 0xC1};
  nas::UlNasTransport message;
  message.payload = BytesView(kPayload);
  message.request_type = nas::RequestKind::initial;
  for (const uint8_t id : {uint8_t{0}, uint8_t{16}, uint8_t{255}}) {
    message.pdu_session_id = id;
    n_.uplink(kFirst, ue_.secured(message));
    ASSERT_TRUE(n_.step(kFirst, ue_));
    const auto answer = last<nas::DlNasTransport>(ue_);
    EXPECT_EQ(answer.cause, MmCause::payload_not_forwarded);
    EXPECT_EQ(answer.pdu_session_id, id);
    EXPECT_EQ(hex(answer.payload), "2E0001C1");
  }
  EXPECT_EQ(n_.procedures.transports, 0);
  message.pdu_session_id = uint8_t{15};
  n_.uplink(kFirst, ue_.secured(message));
  message.payload_type = nas::PayloadType::sms;  // has no PDU session
  message.pdu_session_id.reset();
  message.request_type.reset();
  n_.uplink(kFirst, ue_.secured(message));
  EXPECT_EQ(n_.procedures.transports, 2);
  EXPECT_FALSE(n_.step(kFirst, ue_));
}

// Causes that the standard does not define arrive as #111; the challenge was refused anyway.
TEST_F(SecurityTest, FailureWithAnotherCause) {
  ue_.refuse_challenge = MmCause::protocol_error;
  n_.attach(kFirst, ue_);
  expect_authentication_reject();
  EXPECT_EQ(std::count(ue_.received.begin(), ue_.received.end(), MmType::identity_request), 1);
}

TEST_F(SecurityTest, ContextStaysForTheNextRegistration) {
  register_ue();
  nas::UeDeregistrationRequest request;
  request.ngksi = {ue_.ngksi, false};
  request.mobile_identity = *ue_.guti;
  n_.uplink(kFirst, ue_.secured(request));
  EXPECT_FALSE(context().registered);
  ue_.leave();
  n_.attach(kSecond, ue_);
  EXPECT_EQ(n_.state(kSecond), State::registered);
  EXPECT_EQ(n_.ausf.authenticate_calls.size(), 1U);  // TS 33.501 6.8.1.1.1
}

// ---- NAS COUNT near its end: 4.4.3.5

constexpr uint32_t kNearTheEnd = 0xFFFFFF - 0x20;

class RekeyTest : public SecurityTest {
 protected:
  RekeyTest() : SecurityTest({}, kNearTheEnd) {
    n_.initial(kFirst, ue_.initial());
    complete_ = *n_.run_until(kFirst, ue_, MmType::registration_accept);
    fakes::fake_security().first_nas_count = 0;
    ue_.first_count = 0;
  }
  Bytes complete_;
};

TEST_F(RekeyTest, NewKeysWithoutANewRegistration) {
  n_.uplink(kFirst, complete_);
  EXPECT_EQ(n_.state(kFirst), State::registered);  // not while the gNB sets the first key up
  n_.gmm.on_context_setup(kFirst, true);
  n_.uplink(kFirst, ue_.secured(nas::MmStatus{}));
  ASSERT_EQ(n_.state(kFirst), State::authentication);
  EXPECT_EQ(std::get<Supi>(n_.ausf.authenticate_calls.at(1).id), kSupi);

  // Both sides use the old keys until the SECURITY MODE COMMAND (4.4.2.6).
  const Bytes response = *n_.run_until(kFirst, ue_, MmType::authentication_request);
  EXPECT_TRUE(ue_.was_protected.back());
  nas::UlNasTransport message;
  static constexpr std::array<uint8_t, 4> kPayload{0x2E, 1, 1, 0xC1};
  message.payload = BytesView(kPayload);
  message.pdu_session_id = 1;
  n_.uplink(kFirst, response);
  const Bytes late = ue_.secured(message);
  ASSERT_EQ(n_.state(kFirst), State::security_mode);
  n_.uplink(kFirst, late);
  EXPECT_EQ(n_.procedures.transports, 1);
  // Only the new keys can complete the procedure that brings them.
  n_.uplink(kFirst, ue_.secured(nas::SecurityModeComplete{}));
  EXPECT_EQ(n_.state(kFirst), State::security_mode);

  n_.run(kFirst, ue_);
  EXPECT_EQ(n_.state(kFirst), State::registered);
  EXPECT_EQ(context().security->ngksi(), 1);
  EXPECT_FALSE(context().security->needs_rekey());
  ASSERT_EQ(n_.n2.key_updates.size(), 1U);
  EXPECT_EQ(n_.n2.key_updates[0].kgnb, context().security->derive_kgnb(0));
  EXPECT_EQ(n_.procedures.connected, 1);
  n_.uplink(kFirst, ue_.secured(message));
  EXPECT_EQ(n_.procedures.transports, 2);
}

// TS 33.501 V17.16.0 6.8.1.2.2: after a security mode control procedure the last SECURITY MODE
// COMPLETE counts, not the message that started the connection and not a later one.
TEST_F(RekeyTest, KgnbBelongsToTheSecurityModeComplete) {
  n_.uplink(kFirst, complete_);
  n_.release(kFirst, ue_);
  n_.procedures.answers_service_requests = false;
  nas::ServiceRequest request;
  request.ngksi = {ue_.ngksi, false};
  request.s_tmsi = ue_.guti->s_tmsi;
  n_.initial(kSecond, ue_.security->protect(encode(request), SecurityHeader::integrity));
  ASSERT_EQ(n_.state(kSecond), State::authentication);
  n_.run(kSecond, ue_);
  ASSERT_EQ(n_.state(kSecond), State::registered);
  EXPECT_TRUE(n_.n2.key_updates.empty());  // the gNB has no key yet
  n_.uplink(kSecond, ue_.secured(nas::MmStatus{}));
  n_.uplink(kSecond, ue_.secured(nas::MmStatus{}));
  ASSERT_EQ(context().security->last_ul_count(), 2U);

  EXPECT_TRUE(n_.gmm.send_with_resources(*n_.gmm.find(kSecond), nas::ServiceAccept{}, {}));
  const NasSecurityContext reference(1, ue_.kamf, IntegrityAlg::nia2, CipherAlg::nea2);
  EXPECT_EQ(n_.n2.setups.at(1).setup.kgnb, reference.derive_kgnb(0));
}

TEST_F(RekeyTest, RejectedCommandKeepsTheOldKeys) {
  n_.gmm.on_context_setup(kFirst, true);
  n_.uplink(kFirst, complete_);
  ASSERT_EQ(n_.state(kFirst), State::authentication);
  n_.step(kFirst, ue_);
  ASSERT_EQ(n_.state(kFirst), State::security_mode);
  n_.uplink(kFirst, ue_.secured(nas::SecurityModeReject{MmCause::security_mode_rejected}));
  EXPECT_EQ(n_.state(kFirst), State::registered);
  n_.uplink(kFirst, ue_.secured(nas::MmStatus{}));
  EXPECT_EQ(n_.state(kFirst), State::registered);  // no second attempt on this connection
  EXPECT_EQ(n_.ausf.authenticate_calls.size(), 2U);
  EXPECT_EQ(context().security->ngksi(), 0);
  EXPECT_TRUE(n_.n2.key_updates.empty());
}

TEST_F(RekeyTest, DatabaseIsDown) {
  n_.gmm.on_context_setup(kFirst, true);
  n_.udm.auth_vector_faults.fail(Errc::io_error);
  n_.uplink(kFirst, complete_);
  EXPECT_EQ(n_.state(kFirst), State::registered);
  EXPECT_FALSE(n_.step(kFirst, ue_));
}

// The UE waits for another challenge after its failure (T3520), or for the end of the connection.
TEST_F(RekeyTest, FailureEndsTheConnectionOnly) {
  n_.gmm.on_context_setup(kFirst, true);
  ue_.sqn_ms += Sqn{100} << 5;
  n_.udm.auth_vector_faults.fail(Errc::io_error, 1, 1);
  n_.uplink(kFirst, complete_);
  n_.run(kFirst, ue_);
  EXPECT_EQ(n_.gmm.connection_count(), 0U);
  EXPECT_TRUE(context().registered);
}

// The UE proves with the SUCI that it is somebody else. One connection has one UE.
TEST_F(RekeyTest, OtherSubscriberOnTheSameConnection) {
  const fakes::FakeSubscriber other = fakes::make_subscriber("001010123456780");
  n_.udm.add(other);
  n_.gmm.on_context_setup(kFirst, true);
  ue_.refuse_challenge = MmCause::mac_failure;
  n_.uplink(kFirst, complete_);
  n_.step(kFirst, ue_);
  ASSERT_EQ(n_.state(kFirst), State::identification);
  ue_.refuse_challenge.reset();
  ue_.suci = null_suci(other.supi, kPlmn);
  ue_.keys = other.keys;
  ue_.sqn_ms = 0;
  n_.run(kFirst, ue_);
  EXPECT_EQ(n_.ausf.confirm_calls.size(), 2U);  // the answer was right
  EXPECT_EQ(ue_.received.back(), MmType::authentication_request);
  EXPECT_EQ(n_.gmm.connection_count(), 0U);
  EXPECT_EQ(n_.gmm.find(other.supi), nullptr);
  EXPECT_TRUE(context().registered);
  EXPECT_EQ(context().security->ngksi(), 0);
}

TEST_F(RekeyTest, FalseUeLosesItsRegistration) {
  n_.gmm.on_context_setup(kFirst, true);
  ue_.wrong_response = true;
  n_.uplink(kFirst, complete_);
  n_.run(kFirst, ue_);
  EXPECT_EQ(ue_.received.back(), MmType::authentication_reject);
  EXPECT_TRUE(ue_.was_protected.back());
  EXPECT_EQ(n_.gmm.find(kSupi), nullptr);
  EXPECT_EQ(n_.gmm.registered_count(), 0U);
}

TEST_F(SecurityTest, NoCountIsLeft) {
  register_ue();
  fakes::fake_security().protect.fail(Errc::out_of_range);
  EXPECT_FALSE(n_.gmm.send(*n_.gmm.find(kFirst), nas::MmStatus{}));
  EXPECT_EQ(n_.gmm.connection_count(), 0U);
  EXPECT_TRUE(context().registered);
  // The keys are used up: the UE gets new ones, whatever it still protects with the old ones.
  EXPECT_FALSE(context().security);
  n_.attach(kSecond, ue_, RegistrationKind::mobility_updating);
  EXPECT_EQ(n_.state(kSecond), State::registered);
  EXPECT_EQ(n_.ausf.authenticate_calls.size(), 2U);
  EXPECT_EQ(context().security->ngksi(), 1);
}

TEST_F(SecurityTest, NoCountIsLeftForTheAccept) {
  n_.initial(kFirst, ue_.initial());
  const Bytes complete = *n_.run_until(kFirst, ue_, MmType::security_mode_command);
  fakes::fake_security().protect.fail(Errc::out_of_range);
  n_.uplink(kFirst, complete);
  EXPECT_EQ(n_.gmm.connection_count(), 0U);
  EXPECT_TRUE(n_.n2.setups.empty());
  EXPECT_FALSE(context().security);
}

}  // namespace
}  // namespace gstack::core::amf::test
