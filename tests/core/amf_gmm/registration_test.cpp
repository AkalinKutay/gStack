#include <algorithm>
#include <variant>

#include "tests/core/amf_gmm/toy_fixture.h"

namespace gstack::core::amf::test {
namespace {

using nas::MmCause;
using nas::MmType;
using nas::RegistrationKind;

class RegistrationTest : public ToyNetwork {
 protected:
  // The REGISTRATION REJECT that `ue` got last
  void expect_reject(const TestUe& ue, MmCause cause, bool is_protected) {
    ASSERT_FALSE(ue.received.empty());
    EXPECT_EQ(ue.received.back(), MmType::registration_reject);
    EXPECT_EQ(ue.reject_cause, cause);
    EXPECT_EQ(ue.was_protected.back(), is_protected);
    EXPECT_EQ(n_.gmm.connection_count(), 0U);
  }
};

// core-network.md 1.3, first registration
TEST_F(RegistrationTest, FirstOneWithSuci) {
  n_.initial(kFirst, ue_.initial());
  ASSERT_EQ(n_.state(kFirst), State::authentication);
  EXPECT_EQ(std::get<Suci>(n_.ausf.authenticate_calls.at(0).id).output, ue_.suci.output);
  EXPECT_EQ(n_.ausf.authenticate_calls[0].snn, "5G:mnc001.mcc001.3gppnetwork.org");
  // Nothing is known about the UE until the 5G AKA is over (TS 33.501 6.1.3.2.0).
  EXPECT_EQ(n_.gmm.find(kSupi), nullptr);

  n_.step(kFirst, ue_);
  ASSERT_EQ(n_.state(kFirst), State::security_mode);
  const auto complete = n_.run_until(kFirst, ue_, MmType::security_mode_command);
  const auto command = last<nas::SecurityModeCommand>(ue_);
  EXPECT_EQ(command.algorithms, (nas::SecurityAlgorithms{2, 2}));
  EXPECT_EQ(command.replayed_ue_security_capability, ue_.capability);
  EXPECT_EQ(command.imeisv_request, nas::ImeisvRequest::requested);
  // Without a MAC the request may be from anybody (TS 24.501 5.4.2.2 a).
  ASSERT_TRUE(command.additional_information);
  EXPECT_TRUE(command.additional_information->retransmit_initial_message);
  n_.uplink(kFirst, *complete);

  ASSERT_EQ(n_.state(kFirst), State::accept_sent);
  ASSERT_EQ(n_.n2.setups.size(), 1U);
  const ContextSetup& setup = n_.n2.setups[0].setup;
  // UL NAS COUNT of the SECURITY MODE COMPLETE: 0 (TS 33.501 6.8.1.2.2)
  const NasSecurityContext reference(0, ue_.kamf, IntegrityAlg::nia2, CipherAlg::nea2);
  EXPECT_EQ(setup.kgnb, reference.derive_kgnb(0));
  EXPECT_EQ(setup.security_capability, ue_.capability);
  ASSERT_EQ(setup.allowed_nssai.size(), 1U);
  EXPECT_EQ(setup.allowed_nssai[0].snssai, SNssai{});
  EXPECT_FALSE(setup.nas.empty());
  EXPECT_TRUE(setup.radio_capability.empty());
  EXPECT_TRUE(setup.sessions.empty());

  n_.run(kFirst, ue_);
  EXPECT_EQ(n_.state(kFirst), State::registered);
  EXPECT_EQ(ue_.received,
            (std::vector{MmType::authentication_request, MmType::security_mode_command,
                         MmType::registration_accept}));
  EXPECT_EQ(ue_.was_protected, (std::vector{false, true, true}));
  EXPECT_EQ(n_.procedures.connected, 1);

  const UeContext& ue = context();
  EXPECT_TRUE(ue.registered);
  EXPECT_EQ(mm_state(ue), MmState::registered);
  EXPECT_EQ(ue.imeisv, "3534900698733190");
  EXPECT_EQ(ue.guti, ue_.guti);
  EXPECT_EQ(ue.drx, nas::DrxCycle::t64);
  EXPECT_EQ(ue.usage_setting, nas::UsageSetting::voice_centric);
  EXPECT_EQ(hex(ue.mm_capability), "010000");
  EXPECT_EQ(hex(ue.s1_network_capability), "E0E00000");
  EXPECT_EQ(n_.gmm.registered_count(), 1U);
}

// core-network.md 2.5, contents of the REGISTRATION ACCEPT
TEST_F(RegistrationTest, Accept) {
  register_ue();
  const auto accept = last<nas::RegistrationAccept>(ue_);
  EXPECT_EQ(accept.result, nas::RegistrationResult{});  // 3GPP access, nothing else
  ASSERT_TRUE(accept.guti);
  EXPECT_EQ(accept.guti->plmn, *nas::Plmn::from(kPlmn));
  EXPECT_EQ(accept.guti->amf_region_id, 1);
  EXPECT_EQ(accept.guti->s_tmsi.amf_set_id, 1);
  ASSERT_TRUE(accept.tai_list);
  ASSERT_EQ(accept.tai_list->size(), 1U);
  EXPECT_EQ((*accept.tai_list)[0], kTai);
  ASSERT_TRUE(accept.allowed_nssai);
  EXPECT_EQ((*accept.allowed_nssai)[0].snssai, SNssai{});
  EXPECT_FALSE(accept.rejected_nssai);
  EXPECT_EQ(accept.network_feature_support, nas::NetworkFeatureSupport{});
  EXPECT_EQ(accept.negotiated_drx, nas::DrxCycle::t64);
  // 50 minutes: unit 000, 10 minutes, times 5 (TS 24.008 table 10.5.163a)
  ASSERT_TRUE(accept.t3512);
  EXPECT_EQ(accept.t3512->octet, 0x05);
  EXPECT_FALSE(accept.pdu_session_status);
  EXPECT_FALSE(accept.reactivation_result);
}

TEST_F(RegistrationTest, TheAreaOfTheUeIsInTheTaiList) {
  const nas::Tai elsewhere{*nas::Plmn::from(kPlmn), 77};
  n_.initial(kFirst, ue_.initial(), elsewhere);
  n_.uplink(kFirst, *ue_.receive(*n_.next(kFirst)), elsewhere);
  n_.uplink(kFirst, *ue_.receive(*n_.next(kFirst)), elsewhere);
  n_.step(kFirst, ue_);
  const auto accept = last<nas::RegistrationAccept>(ue_);
  ASSERT_EQ(accept.tai_list->size(), 2U);
  EXPECT_EQ((*accept.tai_list)[0], elsewhere);
  EXPECT_EQ((*accept.tai_list)[1], kTai);
}

// The request with the 5G-GUTI is verified and deciphered with the known security context.
TEST_F(RegistrationTest, KnownUeNeedsNoAuthentication) {
  register_and_release();
  const nas::Guti old = *ue_.guti;
  const uint32_t count = ue_.security->ul_count;
  nas::RegistrationRequest request = ue_.request(RegistrationKind::mobility_updating);
  request.requested_drx = nas::DrxCycle::t256;  // in the container only
  n_.initial(kSecond, ue_.initial(request));
  ASSERT_EQ(n_.state(kSecond), State::accept_sent);
  EXPECT_EQ(n_.ausf.authenticate_calls.size(), 1U);
  EXPECT_EQ(context().drx, nas::DrxCycle::t256);
  const NasSecurityContext reference(0, ue_.kamf, IntegrityAlg::nia2, CipherAlg::nea2);
  EXPECT_EQ(n_.n2.setups.at(1).setup.kgnb, reference.derive_kgnb(count));
  // Both 5G-GUTIs are valid until the UE has the new one.
  EXPECT_EQ(context().old_guti, old);
  EXPECT_EQ(n_.gmm.find(old.s_tmsi), &context());

  n_.run(kSecond, ue_);
  EXPECT_EQ(n_.state(kSecond), State::registered);
  EXPECT_NE(ue_.guti, old);
  EXPECT_EQ(n_.gmm.find(old.s_tmsi), nullptr);
  EXPECT_EQ(n_.gmm.find(ue_.guti->s_tmsi), &context());
}

TEST_F(RegistrationTest, PeriodicUpdate) {
  register_and_release();
  n_.attach(kSecond, ue_, RegistrationKind::periodic_updating);
  EXPECT_EQ(n_.state(kSecond), State::registered);
  EXPECT_EQ(n_.ausf.authenticate_calls.size(), 1U);
  const auto accept = last<nas::RegistrationAccept>(ue_);
  EXPECT_TRUE(accept.guti);
  EXPECT_EQ((*accept.allowed_nssai)[0].snssai, SNssai{});
  EXPECT_FALSE(accept.negotiated_drx);
  EXPECT_EQ(context().drx, nas::DrxCycle::t64);
}

// The UE names no slices in a periodic update and keeps those it has.
TEST_F(RegistrationTest, PeriodicUpdateKeepsTheSlices) {
  const SNssai iot{3, 7};
  GmmConfig config;
  config.slices = {SNssai{}, iot};
  Network network(config);
  fakes::FakeSubscriber subscriber = fakes::make_subscriber(kSupi.imsi);
  subscriber.am.nssai.push_back({iot, false});
  network.udm.add(subscriber);
  nas::RegistrationRequest request = ue_.request(RegistrationKind::initial);
  request.requested_nssai->clear();
  request.requested_nssai->push_back({iot, {}});
  network.initial(kFirst, ue_.initial(request));
  network.run(kFirst, ue_);
  network.release(kFirst, ue_);
  network.attach(kSecond, ue_, RegistrationKind::periodic_updating);
  const auto accept = last<nas::RegistrationAccept>(ue_);
  ASSERT_EQ(accept.allowed_nssai->size(), 1U);
  EXPECT_EQ((*accept.allowed_nssai)[0].snssai, iot);
}

// TS 24.501 5.5.1.2.8 f: the UE has forgotten its registration, so the AMF does it as well.
TEST_F(RegistrationTest, InitialOneOfARegisteredUeReleasesItsSessions) {
  register_ue();
  const SmContextRef ref = n_.add_session(kSupi, 1);
  context().radio_capability = {1};
  context().ims_voice_supported = true;
  n_.release(kFirst, ue_);
  n_.attach(kSecond, ue_);
  EXPECT_EQ(n_.state(kSecond), State::registered);
  EXPECT_EQ(n_.ausf.authenticate_calls.size(), 1U);
  ASSERT_EQ(n_.smf.release_calls.size(), 1U);
  EXPECT_EQ(n_.smf.release_calls[0].ref, ref);
  EXPECT_EQ(n_.smf.release_calls[0].cause, SmReleaseCause::implicit_deregistration);
  EXPECT_FALSE(context().sessions[1]);
  EXPECT_TRUE(n_.n2.setups.at(1).setup.radio_capability.empty());
  EXPECT_FALSE(context().ims_voice_supported);
  EXPECT_EQ(n_.procedures.deregistered, 1);
  EXPECT_EQ(n_.gmm.registered_count(), 1U);
}

// TS 24.501 5.5.1.3.4
TEST_F(RegistrationTest, SessionsOnlyOneSideKnowsEnd) {
  register_ue();
  const SmContextRef gone = n_.add_session(kSupi, 1);
  n_.add_session(kSupi, 2);
  n_.release(kFirst, ue_);
  nas::RegistrationRequest request = ue_.request(RegistrationKind::mobility_updating);
  request.pdu_session_status = nas::PduSessionSet{1U << 2 | 1U << 5};
  n_.initial(kSecond, ue_.initial(request));
  n_.run(kSecond, ue_);
  ASSERT_EQ(n_.smf.release_calls.size(), 1U);
  EXPECT_EQ(n_.smf.release_calls[0].ref, gone);
  EXPECT_EQ(n_.smf.release_calls[0].cause, SmReleaseCause::not_in_ue_status);
  EXPECT_EQ(n_.procedures.ended_sessions, std::vector<uint8_t>{1});
  EXPECT_EQ(last<nas::RegistrationAccept>(ue_).pdu_session_status, nas::PduSessionSet{1U << 2});
}

TEST_F(RegistrationTest, OpensTheUserPlaneThatTheUeAsksFor) {
  register_ue();
  n_.add_session(kSupi, 1);
  n_.add_session(kSupi, 2);
  n_.release(kFirst, ue_);
  EXPECT_FALSE(n_.smf.context(context().sessions[1]->ref).dl);
  EXPECT_EQ(n_.smf.context(context().sessions[1]->ref).last_deactivation,
            AnReleaseCause::user_inactivity);

  nas::RegistrationRequest request = ue_.request(RegistrationKind::mobility_updating);
  request.uplink_data_status = nas::PduSessionSet{1U << 1 | 1U << 7};  // there is no session 7
  n_.initial(kSecond, ue_.initial(request));
  const ContextSetup& setup = n_.n2.setups.at(1).setup;
  ASSERT_EQ(setup.sessions.size(), 1U);
  EXPECT_EQ(setup.sessions[0].pdu_session_id, 1);
  EXPECT_TRUE(setup.sessions[0].nas.empty());
  EXPECT_EQ(setup.ue_ambr.dl, 1'000'000'000U);
  n_.run(kSecond, ue_);
  EXPECT_EQ(last<nas::RegistrationAccept>(ue_).reactivation_result, nas::PduSessionSet{1U << 7});
}

// core-network.md 8.2: the SMF does not open the user plane, or has released the session.
TEST_F(RegistrationTest, UserPlaneThatTheSmfDoesNotOpen) {
  register_ue();
  n_.add_session(kSupi, 1);
  n_.add_session(kSupi, 2);
  n_.release(kFirst, ue_);
  n_.smf.answer_next_update({});
  n_.smf.answer_next_update({std::nullopt, std::nullopt, true});
  nas::RegistrationRequest request = ue_.request(RegistrationKind::mobility_updating);
  request.uplink_data_status = nas::PduSessionSet{1U << 1 | 1U << 2};
  request.pdu_session_status = request.uplink_data_status;
  n_.initial(kSecond, ue_.initial(request));
  n_.run(kSecond, ue_);
  const auto accept = last<nas::RegistrationAccept>(ue_);
  EXPECT_EQ(accept.reactivation_result, request.uplink_data_status);
  EXPECT_EQ(accept.pdu_session_status, nas::PduSessionSet{1U << 1});
  EXPECT_TRUE(n_.n2.setups.at(1).setup.sessions.empty());
  EXPECT_EQ(n_.procedures.ended_sessions, std::vector<uint8_t>{2});
}

// The SMF ends the session while the gNB still has its resources.
TEST_F(RegistrationTest, SmfEndsASessionOfAConnectedUe) {
  register_ue();
  n_.add_session(kSupi, 1);
  SmResponse answer;
  answer.n1 = Bytes{0x2E, 1, 0, 0xD3};
  answer.n2 = N2ReleaseCommand{{0, 4}};
  answer.released = true;
  n_.smf.answer_next_update(answer);
  nas::RegistrationRequest request = ue_.request(RegistrationKind::mobility_updating);
  request.uplink_data_status = nas::PduSessionSet{1U << 1};
  n_.uplink(kFirst, ue_.secured(request));
  ASSERT_EQ(n_.n2.session_releases.size(), 1U);
  EXPECT_EQ(n_.n2.session_releases[0].id, kFirst);
  EXPECT_EQ(n_.n2.session_releases[0].sessions.at(0).pdu_session_id, 1);
  EXPECT_EQ(n_.n2.session_releases[0].sessions[0].command.cause.value, 4);
  EXPECT_EQ(hex(n_.procedures.kept.at(1)), "2E0100D3");
  EXPECT_FALSE(context().sessions[1]);

  // On a new connection there is nothing to release.
  n_.run(kFirst, ue_);
  n_.add_session(kSupi, 2);
  n_.release(kFirst, ue_);
  request.uplink_data_status = nas::PduSessionSet{1U << 2};
  request.mobile_identity = *ue_.guti;
  n_.smf.answer_next_update(answer);
  n_.initial(kSecond, ue_.initial(request));
  EXPECT_EQ(n_.n2.session_releases.size(), 1U);
  EXPECT_EQ(n_.procedures.kept.size(), 2U);
}

// core-network.md 8.2: the registration answers the paging as well as a service request.
TEST_F(RegistrationTest, BringsWhatWasKeptForTheIdleUe) {
  register_ue();
  n_.add_session(kSupi, 3);
  n_.release(kFirst, ue_);
  n_.procedures.wanted = nas::PduSessionSet{1U << 3};
  n_.procedures.kept[3] = {0x2E, 3, 0, 0xCB};
  n_.initial(kSecond, ue_.initial(RegistrationKind::periodic_updating));
  const ContextSetup& setup = n_.n2.setups.at(1).setup;
  ASSERT_EQ(setup.sessions.size(), 1U);
  EXPECT_FALSE(setup.sessions[0].nas.empty());
  ASSERT_TRUE(n_.step(kSecond, ue_));
  EXPECT_FALSE(last<nas::RegistrationAccept>(ue_).reactivation_result);  // the UE did not ask
  ASSERT_TRUE(n_.step(kSecond, ue_));
  EXPECT_EQ(ue_.received.back(), MmType::dl_nas_transport);
  const auto transport = last<nas::DlNasTransport>(ue_);
  EXPECT_EQ(hex(transport.payload), "2E0300CB");
  EXPECT_EQ(transport.pdu_session_id, 3);
}

// core-network.md 7.4: the core has started again and knows no 5G-GUTI.
class LostContextTest : public RegistrationTest {
 protected:
  LostContextTest() {
    Network before;
    before.udm.add(fakes::make_subscriber(kSupi.imsi));
    before.attach(kFirst, ue_);
    GSTACK_ASSERT(before.state(kFirst) == State::registered);
    n_.udm.find(kSupi)->sqn = before.udm.find(kSupi)->sqn;
    ue_.leave();
    ue_.received.clear();
    ue_.plain.clear();
    ue_.was_protected.clear();
  }
};

TEST_F(LostContextTest, InitialRegistration) {
  n_.initial(kFirst, ue_.initial());
  EXPECT_EQ(n_.state(kFirst), State::identification);
  EXPECT_TRUE(n_.ausf.authenticate_calls.empty());
  n_.run(kFirst, ue_);
  EXPECT_EQ(ue_.received,
            (std::vector{MmType::identity_request, MmType::authentication_request,
                         MmType::security_mode_command, MmType::registration_accept}));
  EXPECT_EQ(n_.state(kFirst), State::registered);
  EXPECT_EQ(context().drx, nas::DrxCycle::t64);  // out of the SECURITY MODE COMPLETE
  EXPECT_FALSE(context().old_guti);              // the 5G-GUTI of the UE was not ours
}

TEST_F(LostContextTest, SecurityModeCommandAsksForTheWholeRequest) {
  n_.initial(kFirst, ue_.initial());
  n_.run_until(kFirst, ue_, MmType::security_mode_command);
  const auto command = last<nas::SecurityModeCommand>(ue_);
  ASSERT_TRUE(command.additional_information);
  EXPECT_TRUE(command.additional_information->retransmit_initial_message);
  EXPECT_FALSE(command.additional_information->horizontal_derivation);
  EXPECT_NE(command.ngksi.value, nas::KeySetId::kNone);
}

TEST_F(LostContextTest, MobilityUpdateTellsThatAllSessionsAreGone) {
  n_.attach(kFirst, ue_, RegistrationKind::mobility_updating);
  EXPECT_EQ(n_.state(kFirst), State::registered);
  EXPECT_EQ(last<nas::RegistrationAccept>(ue_).pdu_session_status, nas::PduSessionSet{});
}

TEST_F(LostContextTest, PeriodicUpdateIsRejected) {
  n_.attach(kFirst, ue_, RegistrationKind::periodic_updating);
  expect_reject(ue_, MmCause::ue_identity_not_derived, false);
  EXPECT_TRUE(n_.ausf.authenticate_calls.empty());
}

// TS 24.501 5.5.1.3.2: a UE that comes from EPS names a mapped 5G-GUTI and adds the native one.
TEST_F(RegistrationTest, AdditionalGutiNamesTheContext) {
  register_and_release();
  nas::RegistrationRequest request = ue_.request(RegistrationKind::mobility_updating);
  request.additional_guti = *ue_.guti;
  nas::Guti mapped = *ue_.guti;
  mapped.amf_region_id = 0x80;
  mapped.s_tmsi.tmsi ^= 1;
  request.mobile_identity = mapped;
  n_.initial(kSecond, ue_.initial(request));
  EXPECT_EQ(n_.state(kSecond), State::accept_sent);
  EXPECT_EQ(context().old_guti, ue_.guti);
  EXPECT_EQ(n_.ausf.authenticate_calls.size(), 1U);
}

// TS 24.501 4.4.4.3, TS 23.502 4.2.6: somebody uses the 5G-GUTI of a connected UE.
TEST_F(RegistrationTest, WrongMacStartsAuthenticationAndLeavesTheContextAlone) {
  register_ue();
  n_.add_session(kSupi, 1);
  const nas::Guti guti = *ue_.guti;
  TestUe other = ue_;
  other.leave();
  Bytes pdu = other.initial(RegistrationKind::mobility_updating);
  pdu.at(3) ^= 1;  // MAC
  n_.initial(kSecond, pdu);
  EXPECT_EQ(n_.state(kSecond), State::authentication);
  EXPECT_EQ(std::get<Supi>(n_.ausf.authenticate_calls.at(1).id), kSupi);
  EXPECT_EQ(n_.state(kFirst), State::registered);
  EXPECT_EQ(context().connection, n_.gmm.find(kFirst));
  EXPECT_EQ(context().guti, guti);

  // The answer proves nothing before the MAC of the SECURITY MODE COMPLETE does.
  const auto complete = n_.run_until(kSecond, other, MmType::security_mode_command);
  EXPECT_TRUE(
      last<nas::SecurityModeCommand>(other).additional_information->retransmit_initial_message);
  EXPECT_EQ(context().connection, n_.gmm.find(kFirst));
  n_.uplink(kSecond, *complete);
  EXPECT_EQ(n_.gmm.find(kFirst), nullptr);
  EXPECT_EQ(context().connection, n_.gmm.find(kSecond));
  EXPECT_EQ(n_.n2.releases.at(0).id, kFirst);
  EXPECT_EQ(n_.smf.context(context().sessions[1]->ref).last_deactivation,
            AnReleaseCause::new_nas_connection);
  n_.run(kSecond, other);
  EXPECT_EQ(n_.state(kSecond), State::registered);
}

// A new connection of a verified UE replaces the old one at once.
TEST_F(RegistrationTest, SecondConnectionReplacesTheFirst) {
  register_ue();
  ue_.leave();
  n_.attach(kSecond, ue_, RegistrationKind::mobility_updating);
  EXPECT_EQ(n_.gmm.find(kFirst), nullptr);
  EXPECT_EQ(n_.state(kSecond), State::registered);
  EXPECT_EQ(n_.gmm.registered_count(), 1U);
}

// A SUCI is no secret and can be repeated. Each connection has its own 5G AKA, and only the one
// that completes the security mode control takes the UE over.
class SameIdentityTest : public RegistrationTest {
 protected:
  SameIdentityTest() {
    register_ue();
    phone_.sqn_ms = ue_.sqn_ms;
    const Bytes request = phone_.initial();
    n_.initial(kSecond, request);
    n_.initial(kThird, request);
  }
  void expect_independent(ConnectionId phone, ConnectionId other) {
    ASSERT_EQ(n_.state(phone), State::authentication);
    ASSERT_EQ(n_.state(other), State::authentication);
    EXPECT_EQ(n_.ausf.running(), 2U);
    EXPECT_TRUE(n_.ausf.abandon_calls.empty());

    const Bytes complete = *n_.run_until(phone, phone_, MmType::security_mode_command);
    EXPECT_EQ(n_.state(phone), State::security_mode);
    EXPECT_EQ(context().connection, n_.gmm.find(kFirst));  // not yet
    EXPECT_EQ(n_.state(kFirst), State::registered);
    n_.uplink(phone, complete);
    EXPECT_EQ(n_.gmm.find(kFirst), nullptr);
    EXPECT_TRUE(n_.n2.released(kFirst));
    EXPECT_EQ(context().connection, n_.gmm.find(phone));
    n_.run(phone, phone_);
    EXPECT_EQ(n_.state(phone), State::registered);

    EXPECT_EQ(n_.state(other), State::authentication);
    EXPECT_EQ(n_.ausf.running(), 1U);
    nas::AuthenticationResponse wrong;
    wrong.res_star = Key128{};
    n_.uplink(other, encode(wrong));
    EXPECT_EQ(n_.gmm.find(other), nullptr);
    EXPECT_EQ(n_.ausf.running(), 0U);
    EXPECT_EQ(n_.state(phone), State::registered);
    EXPECT_EQ(n_.gmm.registered_count(), 1U);
  }
  static constexpr ConnectionId kThird{3};
  TestUe phone_{fakes::make_subscriber(kSupi.imsi)};  // the same one, switched off and on
};

TEST_F(SameIdentityTest, TheFirstOneIsThePhone) { expect_independent(kSecond, kThird); }
TEST_F(SameIdentityTest, TheSecondOneIsThePhone) { expect_independent(kThird, kSecond); }

// ---- Not accepted: core-network.md 2.5

TEST_F(RegistrationTest, UnknownSubscriber) {
  TestUe stranger(fakes::make_subscriber("001019999999999"));
  n_.attach(kFirst, stranger);
  expect_reject(stranger, MmCause::ue_identity_not_derived, false);
  EXPECT_EQ(n_.n2.releases.at(0).id, kFirst);
}

TEST_F(RegistrationTest, SuciThatCannotBeDeconcealed) {
  uint64_t id = 1;
  for (const Errc code : {Errc::not_found, Errc::permission_denied, Errc::parse_error}) {
    fakes::fake_security().deconceal.fail(code);
    ue_.reject_cause.reset();
    n_.attach({id++}, ue_);
    expect_reject(ue_, MmCause::ue_identity_not_derived, false);
  }
}

TEST_F(RegistrationTest, SuciWithProfileA) {
  HomeNetworkKey key;
  key.key_id = 7;
  key.scheme = 1;
  n_.udm.home_keys = {key};
  ue_.suci = fakes::conceal(kSupi, kPlmn, key);
  n_.attach(kFirst, ue_);
  EXPECT_EQ(n_.state(kFirst), State::registered);
}

// core-network.md 2.5: #22 without a MAC would keep the UE away for 15 to 30 minutes.
TEST_F(RegistrationTest, DatabaseErrorBeforeTheUeHasKeys) {
  n_.udm.auth_vector_faults.fail(Errc::io_error);
  n_.attach(kFirst, ue_);
  EXPECT_TRUE(ue_.received.empty());
  EXPECT_EQ(n_.gmm.connection_count(), 0U);
  ASSERT_EQ(n_.n2.releases.size(), 1U);
  EXPECT_EQ(n_.n2.releases[0].cause.group, 2);  // NAS, unspecified
  EXPECT_EQ(n_.n2.releases[0].cause.value, 3);
  n_.attach(kSecond, ue_);
  EXPECT_EQ(n_.state(kSecond), State::registered);
}

TEST_F(RegistrationTest, ConfirmationErrorBeforeTheUeHasKeys) {
  n_.ausf.confirm_faults.fail(Errc::internal);
  n_.attach(kFirst, ue_);
  EXPECT_EQ(ue_.received, std::vector{MmType::authentication_request});
  EXPECT_EQ(n_.gmm.connection_count(), 0U);
  EXPECT_TRUE(n_.n2.released(kFirst));
}

// TS 24.501 5.3.9; TS 24.008 V17.9.0 table 10.5.172: steps of 2 s up to 62 s
TEST_F(RegistrationTest, BackOffTimesAreSpread) {
  static uint32_t next = 0;
  Network network({}, [] { return next++; });
  network.udm.add(fakes::make_subscriber(kSupi.imsi));
  network.attach({1}, ue_);
  network.release({1}, ue_);
  std::vector<std::chrono::seconds> times;
  for (uint64_t id = 2; id < 2 + 11; ++id) {
    network.udm.am_data_faults.fail(Errc::io_error);
    network.attach({id}, ue_, RegistrationKind::mobility_updating);
    ASSERT_EQ(ue_.reject_cause, MmCause::congestion);
    EXPECT_TRUE(ue_.was_protected.back());
    times.push_back(*last<nas::RegistrationReject>(ue_).t3346->duration());
  }
  std::sort(times.begin(), times.end());
  EXPECT_EQ(times, (std::vector<std::chrono::seconds>{40s, 42s, 44s, 46s, 48s, 50s, 52s, 54s, 56s,
                                                      58s, 60s}));
}

TEST_F(RegistrationTest, SubscriptionErrorIsCongestion) {
  n_.udm.am_data_faults.fail(Errc::io_error);
  n_.attach(kFirst, ue_);
  expect_reject(ue_, MmCause::congestion, true);
  // The keys are good, the next attempt needs no 5G AKA. The UE has no 5G-GUTI yet, though.
  EXPECT_TRUE(context().security);
  EXPECT_EQ(n_.gmm.registered_count(), 0U);
}

TEST_F(RegistrationTest, SubscriberIsGone) {
  register_and_release();
  n_.udm.am_data_faults.fail(Errc::not_found);
  n_.attach(kSecond, ue_, RegistrationKind::mobility_updating);
  expect_reject(ue_, MmCause::ue_identity_not_derived, true);
  EXPECT_EQ(n_.gmm.find(kSupi), nullptr);
}

// #3 makes the USIM invalid, so it goes out with a MAC only.
TEST_F(RegistrationTest, BlockedSubscriber) {
  n_.udm.find(kSupi)->am.blocked = true;
  n_.attach(kFirst, ue_);
  expect_reject(ue_, MmCause::illegal_ue, true);
  EXPECT_EQ(n_.gmm.find(kSupi), nullptr);
}

TEST_F(RegistrationTest, BlockedWhileRegistered) {
  register_ue();
  const nas::Guti guti = *ue_.guti;
  n_.add_session(kSupi, 1);
  n_.release(kFirst, ue_);
  n_.udm.find(kSupi)->am.blocked = true;
  n_.attach(kSecond, ue_, RegistrationKind::mobility_updating);
  expect_reject(ue_, MmCause::illegal_ue, true);
  EXPECT_EQ(n_.gmm.find(kSupi), nullptr);
  EXPECT_EQ(n_.gmm.find(guti.s_tmsi), nullptr);
  EXPECT_EQ(n_.smf.release_calls.size(), 1U);
  EXPECT_EQ(n_.gmm.registered_count(), 0U);
}

TEST_F(RegistrationTest, NoSlice) {
  n_.udm.find(kSupi)->am.nssai = {{SNssai{9}, true}};
  n_.attach(kFirst, ue_);
  expect_reject(ue_, MmCause::no_network_slices_available, true);
  const auto reject = last<nas::RegistrationReject>(ue_);
  ASSERT_TRUE(reject.rejected_nssai);
  EXPECT_EQ((*reject.rejected_nssai)[0].snssai, SNssai{});
  EXPECT_FALSE(reject.extended_rejected_nssai);
}

// TS 24.501 5.5.1.2.4: with the ER-NSSAI bit the slices go into the extended element.
TEST_F(RegistrationTest, ExtendedRejectedNssai) {
  static constexpr std::array<uint8_t, 3> kWithErNssai{0x01, 0x00, 0x10};
  nas::RegistrationRequest request = ue_.request(RegistrationKind::initial);
  request.mm_capability = BytesView(kWithErNssai);
  request.requested_nssai->push_back({SNssai{2}, {}});
  n_.initial(kFirst, ue_.initial(request));
  n_.run(kFirst, ue_);
  const auto accept = last<nas::RegistrationAccept>(ue_);
  EXPECT_FALSE(accept.rejected_nssai);
  ASSERT_TRUE(accept.extended_rejected_nssai);
  EXPECT_EQ(hex(*accept.extended_rejected_nssai), "001002");
}

TEST_F(RegistrationTest, ServicesThatAreNotOffered) {
  uint64_t id = 1;
  for (const RegistrationKind kind :
       {RegistrationKind::emergency, RegistrationKind::snpn_onboarding,
        RegistrationKind::disaster_roaming_initial,
        RegistrationKind::disaster_roaming_mobility_updating}) {
    ue_.reject_cause.reset();
    n_.attach({id++}, ue_, kind);
    expect_reject(ue_, MmCause::ue_identity_not_derived, false);
  }
  EXPECT_TRUE(n_.ausf.authenticate_calls.empty());
}

// TS 24.501 5.5.1.2.8 i
TEST_F(RegistrationTest, UeSecurityCapabilityIsUnusable) {
  ue_.capability = {{0x80, 0x80}, 2};  // null algorithms only
  n_.attach(kFirst, ue_);
  expect_reject(ue_, MmCause::ue_identity_not_derived, false);
  nas::RegistrationRequest request = ue_.request(RegistrationKind::initial);
  request.ue_security_capability.reset();
  ue_.reject_cause.reset();
  n_.initial(kSecond, ue_.initial(request));
  n_.run(kSecond, ue_);
  expect_reject(ue_, MmCause::ue_identity_not_derived, false);
}

// TS 24.501 5.5.1.2.8 b
TEST_F(RegistrationTest, UndecodableRequest) {
  n_.initial(kFirst, {0x7E, 0x00, 0x41, 0x79});  // no mobile identity
  n_.run(kFirst, ue_);
  expect_reject(ue_, MmCause::invalid_mandatory_information, false);
}

TEST_F(RegistrationTest, InitialMessageThatStartsNothing) {
  n_.initial(kFirst, {0x7E, 0x00, 0x43});           // REGISTRATION COMPLETE
  n_.initial(kSecond, {0x7E});                      // too short
  n_.initial({3}, {0x7E, 0x05, 0x41, 0x00, 0x00});  // reserved security header
  EXPECT_EQ(n_.gmm.connection_count(), 0U);
  EXPECT_EQ(n_.n2.releases.size(), 3U);
  EXPECT_TRUE(n_.n2.downlink.empty());
}

TEST_F(RegistrationTest, IdentityWithoutImsi) {
  static constexpr std::array<uint8_t, 3> kNai{'a', '@', 'b'};
  nas::RegistrationRequest request = ue_.request(RegistrationKind::initial);
  request.mobile_identity = nas::NaiIdentity{1, BytesView(kNai)};
  n_.initial(kFirst, ue_.initial(request));
  n_.run(kFirst, ue_);
  expect_reject(ue_, MmCause::ue_identity_not_derived, false);
}

TEST_F(RegistrationTest, UeWithoutUsim) {
  nas::RegistrationRequest request = ue_.request(RegistrationKind::initial);
  request.mobile_identity = nas::Guti{};
  n_.initial(kFirst, ue_.initial(request));
  ASSERT_EQ(n_.state(kFirst), State::identification);
  n_.uplink(kFirst, encode(nas::IdentityResponse{}));  // TS 24.501 5.4.3.5 b
  n_.next(kFirst);                                     // the IDENTITY REQUEST
  n_.run(kFirst, ue_);
  expect_reject(ue_, MmCause::ue_identity_not_derived, false);
}

class LimitTest : public RegistrationTest {
 protected:
  LimitTest()
      : LimitTest([] {
          GmmConfig config;
          config.max_ues = 1;
          return config;
        }()) {}
  explicit LimitTest(const GmmConfig& config) : config_(config), small_(config) {
    small_.udm.add(fakes::make_subscriber(kSupi.imsi));
    small_.udm.add(fakes::make_subscriber("001010000000002"));
  }
  GmmConfig config_;
  Network small_;
};

TEST_F(LimitTest, TooManyConnections) {
  small_.initial(kFirst, ue_.initial());
  TestUe second(fakes::make_subscriber("001010000000002"));
  small_.attach(kSecond, second);
  EXPECT_TRUE(second.received.empty());
  EXPECT_EQ(small_.n2.releases.at(0).id, kSecond);
  EXPECT_EQ(small_.n2.releases[0].cause.group, 4);  // control-processing-overload
  EXPECT_EQ(small_.gmm.connection_count(), 1U);
  small_.run(kFirst, ue_);
  EXPECT_EQ(small_.state(kFirst), State::registered);
}

TEST_F(LimitTest, TooManyRegisteredUes) {
  small_.attach(kFirst, ue_);
  small_.release(kFirst, ue_);
  TestUe second(fakes::make_subscriber("001010000000002"));
  small_.attach(kSecond, second);
  EXPECT_EQ(second.reject_cause, MmCause::congestion);
  EXPECT_TRUE(second.was_protected.back());
  // The registered one is not affected.
  small_.attach({3}, ue_, RegistrationKind::mobility_updating);
  EXPECT_EQ(small_.state({3}), State::registered);
}

// The place of a UE is taken when it is checked, not when its ACCEPT goes out after the voice
// check.
class PlaceTest : public LimitTest {
 protected:
  PlaceTest()
      : LimitTest([] {
          GmmConfig config;
          config.max_ues = 2;
          return config;
        }()) {
    small_.udm.add(fakes::make_subscriber("001010000000003"));
    small_.attach(kFirst, ue_);
    small_.release(kFirst, ue_);
    small_.voice.checks = true;
    small_.initial(kSecond, second_.initial());
    small_.uplink(kSecond, *small_.run_until(kSecond, second_, MmType::security_mode_command));
  }
  TestUe second_{fakes::make_subscriber("001010000000002")};
  TestUe third_{fakes::make_subscriber("001010000000003")};
};

TEST_F(PlaceTest, TwoUesForTheLastPlace) {
  ASSERT_EQ(small_.state(kSecond), State::voice_check);
  small_.attach({3}, third_);
  EXPECT_EQ(third_.reject_cause, MmCause::congestion);
  EXPECT_TRUE(third_.was_protected.back());
  small_.gmm.on_context_setup(kSecond, true);
  small_.gmm.on_radio_capability_check(kSecond, true);
  small_.run(kSecond, second_);
  EXPECT_EQ(small_.state(kSecond), State::registered);
  EXPECT_EQ(small_.gmm.registered_count(), 2U);
  // Every registered UE has its timer, also when all of them are idle.
  small_.release(kSecond, second_);
  EXPECT_EQ(small_.gmm.registered_count(), 2U);
}

TEST_F(PlaceTest, AUeCountsOnceWhileItsAcceptIsOnTheWay) {
  small_.gmm.deregister(*small_.gmm.find(kSupi), SmReleaseCause::implicit_deregistration);
  small_.gmm.on_context_setup(kSecond, true);
  small_.gmm.on_radio_capability_check(kSecond, true);
  ASSERT_EQ(small_.state(kSecond), State::accept_sent);
  small_.voice.checks = false;
  small_.attach({3}, third_);
  EXPECT_EQ(small_.state({3}), State::registered);
}

TEST_F(PlaceTest, ThePlaceIsFreeAgain) {
  ASSERT_EQ(small_.state(kSecond), State::voice_check);
  small_.gmm.on_connection_lost(kSecond);
  small_.voice.checks = false;
  small_.attach({3}, third_);
  EXPECT_EQ(small_.state({3}), State::registered);
  // A registered UE has its place already.
  small_.attach({4}, ue_, RegistrationKind::mobility_updating);
  EXPECT_EQ(small_.state({4}), State::registered);
}

TEST_F(RegistrationTest, Shutdown) {
  register_ue();
  n_.gmm.stop_accepting();
  TestUe second(fakes::make_subscriber("001010000000002"));
  n_.attach(kSecond, second);
  EXPECT_TRUE(second.received.empty());
  EXPECT_TRUE(n_.n2.released(kSecond));
  EXPECT_EQ(n_.state(kFirst), State::registered);
}

// ---- On a connection that is up

TEST_F(RegistrationTest, UpdateWhileConnected) {
  register_ue();
  n_.add_session(kSupi, 1);
  nas::RegistrationRequest request = ue_.request(RegistrationKind::mobility_updating);
  request.uplink_data_status = nas::PduSessionSet{1U << 1};
  n_.uplink(kFirst, ue_.secured(request));
  EXPECT_EQ(n_.state(kFirst), State::accept_sent);
  EXPECT_EQ(n_.n2.setups.size(), 1U);  // AS security stays as it is
  ASSERT_EQ(n_.n2.session_setups.size(), 1U);
  EXPECT_EQ(n_.n2.session_setups[0].sessions.at(0).pdu_session_id, 1);
  n_.run(kFirst, ue_);
  EXPECT_EQ(n_.state(kFirst), State::registered);
  EXPECT_EQ(n_.ausf.authenticate_calls.size(), 1U);
}

// New algorithms need new keys: with the same K_AMF the NAS COUNTs could not start again
// (TS 33.501 6.4.5). The gNB gets the new key as well (6.9.4.4).
TEST_F(RegistrationTest, OtherAlgorithmsWhileConnected) {
  register_ue();
  ue_.capability.octets[0] = 0xC0;  // no NEA2 any more
  n_.uplink(kFirst, ue_.secured(ue_.request(RegistrationKind::mobility_updating)));
  EXPECT_EQ(n_.state(kFirst), State::authentication);
  n_.run(kFirst, ue_);
  EXPECT_EQ(n_.state(kFirst), State::registered);
  EXPECT_EQ(context().security->ciphering(), CipherAlg::nea1);
  EXPECT_EQ(context().security_capability, ue_.capability);
  ASSERT_EQ(n_.n2.key_updates.size(), 1U);
  EXPECT_EQ(n_.n2.key_updates[0].kgnb, context().security->derive_kgnb(0));
  EXPECT_EQ(n_.n2.key_updates[0].capability, ue_.capability);
  EXPECT_TRUE(std::find(ue_.was_protected.begin() + 1, ue_.was_protected.end(), false) ==
              ue_.was_protected.end());
}

// ---- 5G-GUTI after an ACCEPT that was not confirmed: TS 24.501 5.5.1.3.8 a

TEST_F(RegistrationTest, BothGutisAreValidUntilTheUeUsesOne) {
  register_and_release();
  const nas::Guti old = *ue_.guti;
  n_.initial(kSecond, ue_.initial(RegistrationKind::mobility_updating));
  n_.gmm.on_connection_lost(kSecond);  // before the COMPLETE
  const nas::Guti fresh = *context().guti;
  EXPECT_NE(fresh, old);
  EXPECT_TRUE(context().registered);
  EXPECT_EQ(n_.gmm.find(old.s_tmsi), &context());
  EXPECT_EQ(n_.gmm.find(fresh.s_tmsi), &context());

  // The UE has not got the ACCEPT and uses the old one: the new one is given up.
  n_.initial({3}, ue_.initial(RegistrationKind::mobility_updating));
  EXPECT_EQ(n_.state({3}), State::accept_sent);
  EXPECT_EQ(n_.gmm.find(old.s_tmsi), &context());
  EXPECT_EQ(n_.gmm.find(fresh.s_tmsi), nullptr);

  // Now it gets the ACCEPT, but its COMPLETE is lost.
  n_.run_until({3}, ue_, MmType::registration_accept);
  n_.gmm.on_connection_lost({3});
  ue_.leave();
  n_.initial({4}, ue_.initial(RegistrationKind::mobility_updating));
  EXPECT_EQ(n_.gmm.find(old.s_tmsi), nullptr);
  EXPECT_EQ(context().old_guti, ue_.guti);
}

// ---- IMS voice: core-network.md 1.3, steps 7a to 7e

class VoiceTest : public RegistrationTest {
 protected:
  VoiceTest() { n_.voice.checks = true; }
};

TEST_F(VoiceTest, TheAcceptWaitsForTheCheck) {
  n_.initial(kFirst, ue_.initial());
  n_.uplink(kFirst, *n_.run_until(kFirst, ue_, MmType::security_mode_command));
  ASSERT_EQ(n_.state(kFirst), State::voice_check);
  EXPECT_EQ(mm_state(context()), MmState::common_procedure_initiated);
  ASSERT_EQ(n_.n2.setups.size(), 1U);
  EXPECT_TRUE(n_.n2.setups[0].setup.nas.empty());
  EXPECT_EQ(n_.n2.setups[0].setup.kgnb, context().security->derive_kgnb(0));
  EXPECT_EQ(n_.voice.started, 0);

  n_.gmm.on_context_setup(kFirst, true);
  EXPECT_EQ(n_.voice.started, 1);
  EXPECT_FALSE(n_.step(kFirst, ue_));
  n_.gmm.on_radio_capability(kFirst, Bytes{1, 2, 3}, Bytes{4});
  n_.gmm.on_radio_capability_check(kFirst, true);
  EXPECT_EQ(n_.state(kFirst), State::accept_sent);
  n_.run(kFirst, ue_);
  EXPECT_EQ(n_.n2.setups.size(), 1U);
  EXPECT_TRUE(last<nas::RegistrationAccept>(ue_).network_feature_support->ims_voice_3gpp);
  EXPECT_TRUE(context().ims_voice_granted);
  EXPECT_EQ(hex(context().radio_capability), "010203");
  EXPECT_EQ(hex(context().radio_capability_for_paging), "04");

  // The indicator is known now: the ACCEPT goes with the context setup, together with the radio
  // capability.
  n_.release(kFirst, ue_);
  n_.attach(kSecond, ue_, RegistrationKind::mobility_updating);
  EXPECT_FALSE(n_.n2.setups.at(1).setup.nas.empty());
  EXPECT_EQ(hex(n_.n2.setups[1].setup.radio_capability), "010203");
  EXPECT_EQ(n_.voice.started, 1);
}

// The UE has seen no protected message yet, so it does not cipher its own (TS 24.501 4.4.5).
TEST_F(VoiceTest, OtherRequestBeforeTheExchangeIsSecure) {
  n_.voice.checks = false;
  register_and_release();
  n_.voice.checks = true;
  const uint32_t count = ue_.security->ul_count;
  n_.initial(kSecond, ue_.initial(RegistrationKind::mobility_updating));
  ASSERT_EQ(n_.state(kSecond), State::voice_check);
  n_.uplink(kSecond, ue_.security->protect(encode(nas::MmStatus{}), SecurityHeader::integrity));
  EXPECT_EQ(n_.state(kSecond), State::voice_check);
  nas::RegistrationRequest request = ue_.request(RegistrationKind::mobility_updating);
  request.requested_drx = nas::DrxCycle::t256;
  n_.uplink(kSecond, ue_.initial(request));
  EXPECT_EQ(n_.state(kSecond), State::voice_check);
  EXPECT_EQ(n_.voice.cancelled, 1);
  EXPECT_EQ(context().drx, nas::DrxCycle::t256);
  EXPECT_EQ(n_.n2.setups.size(), 2U);
  EXPECT_EQ(n_.n2.setups[1].setup.kgnb, context().security->derive_kgnb(count));
}

// TS 24.501 4.4.4.3: the UE of the connection is known, but it has got no protected message yet, so
// others without a MAC are not discarded at once. None of them may touch its context.
class ForeignMessageTest : public VoiceTest {
 protected:
  ForeignMessageTest() {
    n_.voice.checks = false;
    register_and_release();
    n_.voice.checks = true;
    n_.add_session(kSupi, 1);
    n_.initial(kSecond, ue_.initial(RegistrationKind::mobility_updating));
  }
  void expect_untouched() {
    ASSERT_NE(n_.gmm.find(kSupi), nullptr);
    EXPECT_TRUE(context().registered);
    EXPECT_TRUE(context().sessions[1]);
    EXPECT_TRUE(context().security);
    EXPECT_EQ(context().guti, ue_.guti);
    EXPECT_TRUE(n_.smf.release_calls.empty());
  }
};

TEST_F(ForeignMessageTest, DeregistrationAndServiceRequest) {
  ASSERT_EQ(n_.state(kSecond), State::voice_check);
  for (const Bytes& plain : {encode(ue_.deregistration()), encode(ue_.deregistration(true)),
                             encode(ue_.service_request())}) {
    n_.uplink(kSecond, plain);
    NasEnd copy = *ue_.security;  // the UE does not count this message
    Bytes wrong_mac = copy.protect(plain, SecurityHeader::integrity);
    wrong_mac.at(3) ^= 1;
    n_.uplink(kSecond, wrong_mac);
  }
  EXPECT_EQ(n_.procedures.deregistration_requests, 0);
  EXPECT_EQ(n_.procedures.service_requests, 0);
  EXPECT_EQ(n_.state(kSecond), State::voice_check);
  expect_untouched();
  // Those of the UE itself are served.
  n_.uplink(kSecond,
            ue_.security->protect(encode(ue_.deregistration()), SecurityHeader::integrity));
  EXPECT_EQ(n_.procedures.deregistration_requests, 1);
  EXPECT_FALSE(context().registered);
}

TEST_F(ForeignMessageTest, UndecodableRequest) {
  n_.uplink(kSecond, {0x7E, 0x00, 0x41, 0x79});
  EXPECT_EQ(n_.state(kSecond), State::voice_check);
  expect_untouched();
}

// #9 would have a MAC and cost the UE its 5G-GUTI and keys (5.5.1.3.5).
TEST_F(ForeignMessageTest, RequestThatWouldBeRejected) {
  n_.uplink(kSecond, encode(ue_.request(RegistrationKind::emergency)));
  nas::RegistrationRequest request = ue_.request(RegistrationKind::initial);
  request.ue_security_capability = {{0x80, 0x80}, 2};  // null algorithms only
  n_.uplink(kSecond, encode(request));
  EXPECT_EQ(n_.state(kSecond), State::voice_check);
  EXPECT_EQ(n_.voice.cancelled, 0);
  EXPECT_FALSE(n_.next(kSecond));
  expect_untouched();
  // The registration of the UE goes on.
  n_.voice.answer_at_once = true;
  n_.run(kSecond, ue_);
  EXPECT_EQ(n_.state(kSecond), State::registered);
  EXPECT_EQ(n_.ausf.authenticate_calls.size(), 1U);
}

TEST_F(ForeignMessageTest, InitialRequestWhileTheDatabaseIsDown) {
  n_.udm.auth_vector_faults.fail(Errc::io_error);
  n_.uplink(kSecond, encode(ue_.request(RegistrationKind::initial)));
  EXPECT_EQ(n_.gmm.connection_count(), 0U);
  EXPECT_FALSE(n_.next(kSecond));
  expect_untouched();
}

// 4.4.4.3: 5G AKA first; it is the UE that has to prove itself.
TEST_F(ForeignMessageTest, InitialRequest) {
  n_.uplink(kSecond, encode(ue_.request(RegistrationKind::initial)));
  EXPECT_EQ(n_.state(kSecond), State::authentication);
  EXPECT_EQ(n_.ausf.authenticate_calls.size(), 2U);
  expect_untouched();
}

// 5.4.2.2 a, 5.4.2.4: what counts then is the request of the UE, a mobility update.
TEST_F(ForeignMessageTest, TheUeRepeatsItsOwnRequest) {
  n_.gmm.on_context_setup(kSecond, true);
  n_.voice.answer_at_once = true;
  n_.uplink(kSecond, encode(ue_.request(RegistrationKind::initial)));
  n_.run(kSecond, ue_);
  EXPECT_EQ(n_.state(kSecond), State::registered);
  EXPECT_EQ(n_.ausf.authenticate_calls.size(), 2U);
  EXPECT_EQ(n_.procedures.deregistered, 0);
  expect_untouched();
}

TEST_F(ForeignMessageTest, TheUeDoesNotRepeatItsRequest) {
  n_.gmm.on_context_setup(kSecond, true);
  ue_.change_complete = [](nas::SecurityModeComplete& m) { m.nas_message_container.reset(); };
  n_.uplink(kSecond, encode(ue_.request(RegistrationKind::initial)));
  n_.run(kSecond, ue_);
  EXPECT_EQ(ue_.received.back(), MmType::security_mode_command);
  EXPECT_EQ(n_.gmm.connection_count(), 0U);
  expect_untouched();
}

TEST_F(ForeignMessageTest, RequestWithTheNewGuti) {
  n_.gmm.on_connection_lost(kSecond);
  n_.voice.checks = false;
  n_.initial({3}, ue_.initial(RegistrationKind::mobility_updating));
  n_.gmm.on_connection_lost({3});  // the ACCEPT is lost
  n_.voice.checks = true;
  const nas::Guti old = *ue_.guti;
  const nas::Guti fresh = *context().guti;
  ASSERT_NE(old, fresh);
  n_.initial({4}, ue_.initial(RegistrationKind::mobility_updating));
  ASSERT_EQ(n_.state({4}), State::voice_check);
  nas::RegistrationRequest request = ue_.request(RegistrationKind::mobility_updating);
  request.mobile_identity = fresh;
  n_.uplink({4}, encode(request));
  EXPECT_EQ(n_.gmm.find(old.s_tmsi), &context());
  EXPECT_EQ(n_.gmm.find(fresh.s_tmsi), &context());
}

TEST_F(VoiceTest, CheckOnAConnectionThatIsUp) {
  n_.voice.checks = false;
  register_ue();
  n_.voice.checks = true;
  n_.voice.answer_at_once = true;
  n_.uplink(kFirst, ue_.secured(ue_.request(RegistrationKind::mobility_updating)));
  EXPECT_EQ(n_.state(kFirst), State::accept_sent);
  n_.run(kFirst, ue_);
  EXPECT_TRUE(last<nas::RegistrationAccept>(ue_).network_feature_support->ims_voice_3gpp);
}

TEST_F(VoiceTest, TheGnbDoesNotSetTheContextUp) {
  n_.initial(kFirst, ue_.initial());
  n_.uplink(kFirst, *n_.run_until(kFirst, ue_, MmType::security_mode_command));
  n_.gmm.on_context_setup(kFirst, false);
  EXPECT_EQ(n_.gmm.connection_count(), 0U);
  EXPECT_EQ(n_.voice.cancelled, 1);
  EXPECT_FALSE(context().registered);
}

TEST_F(VoiceTest, TheUeHasGivenUp) {
  n_.initial(kFirst, ue_.initial());
  n_.uplink(kFirst, *n_.run_until(kFirst, ue_, MmType::security_mode_command));
  n_.advance(14s);
  EXPECT_EQ(n_.state(kFirst), State::voice_check);
  n_.advance(2s);  // T3510 of the UE is over
  EXPECT_EQ(n_.gmm.connection_count(), 0U);
  EXPECT_EQ(n_.voice.cancelled, 1);
}

// core-network.md 1.3: RM-DEREGISTERED ends what the AMF knows of the radio.
TEST_F(VoiceTest, DeregistrationForgetsTheRadioCapability) {
  n_.voice.checks = false;
  register_ue();
  n_.gmm.on_radio_capability(kFirst, Bytes{1, 2, 3}, Bytes{4});
  context().ims_voice_supported = true;
  n_.uplink(kFirst, ue_.secured(ue_.deregistration()));
  ASSERT_FALSE(context().registered);
  EXPECT_FALSE(context().ims_voice_supported);
  EXPECT_TRUE(context().radio_capability.empty());
  EXPECT_TRUE(context().radio_capability_for_paging.empty());
}

// core-network.md 1.3, table of the radio capability
TEST_F(VoiceTest, RadioCapabilityAndVoiceIndicator) {
  n_.voice.checks = false;
  register_ue();
  context().ims_voice_supported = true;
  n_.gmm.on_radio_capability(kFirst, Bytes{1}, {});  // the first one after the check
  EXPECT_EQ(context().ims_voice_supported, true);
  n_.gmm.on_radio_capability(kFirst, Bytes{1}, {});  // the same again
  EXPECT_EQ(context().ims_voice_supported, true);
  n_.gmm.on_radio_capability(kFirst, Bytes{2}, {});
  EXPECT_FALSE(context().ims_voice_supported);
  EXPECT_EQ(hex(context().radio_capability), "02");

  context().ims_voice_supported = true;
  nas::RegistrationRequest request = ue_.request(RegistrationKind::mobility_updating);
  request.update_type.emplace().radio_capability_update = true;
  n_.uplink(kFirst, ue_.secured(request));
  EXPECT_TRUE(context().radio_capability.empty());
  EXPECT_FALSE(context().ims_voice_supported);
}

}  // namespace
}  // namespace gstack::core::amf::test
