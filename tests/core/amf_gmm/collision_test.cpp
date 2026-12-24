#include <algorithm>

#include "tests/core/amf_gmm/toy_fixture.h"

// Procedures that meet on one connection. Clauses are those of TS 24.501 V17.18.1.
namespace gstack::core::amf::test {
namespace {

using nas::MmType;
using nas::RegistrationKind;

class CollisionTest : public ToyNetwork {
 protected:
  size_t sent(MmType type) const {
    return static_cast<size_t>(std::count(ue_.received.begin(), ue_.received.end(), type));
  }
  Bytes deregistration(bool switch_off) { return encode(ue_.deregistration(switch_off)); }
  // The UE begins another registration. The key set makes it differ from those before.
  void register_again(uint8_t ngksi) {
    nas::RegistrationRequest request = ue_.request(RegistrationKind::initial);
    request.ngksi = {ngksi, false};
    n_.uplink(kFirst, ue_.initial(request));
  }
};

// 5.5.1.2.8 e 2
TEST_F(CollisionTest, SameRequestDuringAuthenticationIsIgnored) {
  const Bytes request = ue_.initial();
  n_.initial(kFirst, request);
  n_.uplink(kFirst, request);
  EXPECT_EQ(n_.ausf.authenticate_calls.size(), 1U);
  EXPECT_EQ(n_.n2.downlink[kFirst.value].size(), 1U);
  n_.run(kFirst, ue_);
  EXPECT_EQ(n_.state(kFirst), State::registered);
}

// 5.5.1.2.8 e 1
TEST_F(CollisionTest, OtherRequestDuringAuthenticationStartsAgain) {
  n_.initial(kFirst, ue_.initial());
  nas::RegistrationRequest request = ue_.request(RegistrationKind::initial);
  request.registration_type.follow_on_request = false;
  n_.uplink(kFirst, ue_.initial(request));
  EXPECT_EQ(n_.ausf.authenticate_calls.size(), 2U);
  EXPECT_EQ(n_.ausf.abandon_calls.size(), 1U);
  EXPECT_EQ(n_.ausf.running(), 1U);
  EXPECT_EQ(n_.state(kFirst), State::authentication);
  n_.next(kFirst);  // the first challenge
  n_.run(kFirst, ue_);
  EXPECT_EQ(n_.state(kFirst), State::registered);
}

// The answers to the first challenges arrive when the last one is on its way. RES* is wrong for its
// vector, but the UE is the right one.
TEST_F(CollisionTest, LateAnswersToTheChallengesBefore) {
  n_.initial(kFirst, ue_.initial());
  const Bytes first = *ue_.receive(*n_.next(kFirst));
  register_again(1);
  const Bytes second = *ue_.receive(*n_.next(kFirst));
  register_again(2);
  n_.uplink(kFirst, first);
  EXPECT_EQ(n_.state(kFirst), State::authentication);
  n_.uplink(kFirst, second);
  EXPECT_EQ(n_.state(kFirst), State::authentication);
  EXPECT_EQ(n_.ausf.running(), 1U);
  EXPECT_TRUE(n_.ausf.confirm_calls.empty());
  n_.run(kFirst, ue_);
  EXPECT_EQ(n_.state(kFirst), State::registered);
  EXPECT_EQ(sent(MmType::authentication_reject), 0U);
}

// T3560 has repeated the first challenge. The UE answers both times, with the same RES*
// (5.4.1.3.3).
TEST_F(CollisionTest, LateAnswersToARepeatedChallenge) {
  n_.initial(kFirst, ue_.initial());
  n_.advance(6s + 10ms);
  const Bytes challenge = *n_.next(kFirst);
  ASSERT_EQ(hex(*n_.next(kFirst)), hex(challenge));
  const Bytes late = *ue_.receive(challenge);
  register_again(1);
  n_.uplink(kFirst, late);
  n_.uplink(kFirst, late);
  EXPECT_EQ(n_.state(kFirst), State::authentication);
  EXPECT_EQ(n_.ausf.running(), 1U);
  n_.run(kFirst, ue_);
  EXPECT_EQ(n_.state(kFirst), State::registered);
  EXPECT_EQ(sent(MmType::authentication_reject), 0U);
}

// Neither for the last challenge nor for one before
TEST_F(CollisionTest, WrongAnswerIsNoLateOne) {
  n_.initial(kFirst, ue_.initial());
  n_.next(kFirst);
  register_again(1);
  ue_.wrong_response = true;
  n_.run(kFirst, ue_);
  EXPECT_EQ(ue_.received.back(), MmType::authentication_reject);
  EXPECT_EQ(n_.gmm.connection_count(), 0U);
}

// An AUTHENTICATION FAILURE does not name its challenge.
TEST_F(CollisionTest, LateFailureOfTheChallengeBefore) {
  ue_.sqn_ms = Sqn{0x123456} << 5;
  n_.initial(kFirst, ue_.initial());
  const Bytes late = *ue_.receive(*n_.next(kFirst));
  register_again(1);
  n_.uplink(kFirst, late);
  EXPECT_EQ(n_.ausf.authenticate_calls.size(), 2U);
  EXPECT_EQ(n_.state(kFirst), State::authentication);
  n_.run(kFirst, ue_);  // #21 for the second challenge, with its own AUTS
  EXPECT_EQ(n_.ausf.authenticate_calls.size(), 3U);
  EXPECT_EQ(n_.state(kFirst), State::registered);
}

TEST_F(CollisionTest, LateFailuresOfARepeatedChallenge) {
  ue_.sqn_ms = Sqn{0x123456} << 5;
  n_.initial(kFirst, ue_.initial());
  n_.advance(6s + 10ms);
  const Bytes first = *ue_.receive(*n_.next(kFirst));
  const Bytes second = *ue_.receive(*n_.next(kFirst));
  register_again(1);
  n_.uplink(kFirst, first);
  n_.uplink(kFirst, second);
  EXPECT_EQ(n_.ausf.authenticate_calls.size(), 2U);
  EXPECT_EQ(n_.state(kFirst), State::authentication);
  n_.run(kFirst, ue_);
  EXPECT_EQ(n_.ausf.authenticate_calls.size(), 3U);
  EXPECT_EQ(n_.state(kFirst), State::registered);
}

// The UE has answered the first challenge with a RES*, so its failure is for the second one.
TEST_F(CollisionTest, FailureAfterALateAnswer) {
  n_.initial(kFirst, ue_.initial());
  const Bytes late = *ue_.receive(*n_.next(kFirst));
  register_again(1);
  n_.uplink(kFirst, late);
  ue_.refuse_challenge = nas::MmCause::mac_failure;
  n_.step(kFirst, ue_);
  EXPECT_EQ(n_.state(kFirst), State::identification);
}

// The answer to the second challenge shows that none to the first one will come.
TEST_F(CollisionTest, FailureAfterALateAnswerToTheSecondChallenge) {
  n_.initial(kFirst, ue_.initial());
  n_.next(kFirst);
  register_again(1);
  const Bytes late = *ue_.receive(*n_.next(kFirst));
  register_again(2);
  n_.uplink(kFirst, late);
  ue_.refuse_challenge = nas::MmCause::mac_failure;
  n_.step(kFirst, ue_);
  EXPECT_EQ(n_.state(kFirst), State::identification);
}

// The UE has not seen the first challenge: its answer to the second one is taken for a late one,
// and it gives it again.
TEST_F(CollisionTest, FailureOfTheChallengeThatCounts) {
  ue_.sqn_ms = Sqn{0x123456} << 5;
  n_.initial(kFirst, ue_.initial());
  n_.next(kFirst);
  register_again(1);
  n_.run(kFirst, ue_);
  EXPECT_EQ(n_.state(kFirst), State::authentication);
  EXPECT_EQ(n_.ausf.authenticate_calls.size(), 2U);
  n_.advance(6s + 10ms);  // T3560
  n_.run(kFirst, ue_);
  EXPECT_EQ(n_.ausf.authenticate_calls.size(), 3U);
  EXPECT_EQ(n_.state(kFirst), State::registered);
}

// The answer to the last challenge ends the waiting: a later failure on the connection is a new
// one.
TEST_F(CollisionTest, FailureAfterTheChallengeThatCounted) {
  n_.initial(kFirst, ue_.initial());
  n_.next(kFirst);
  register_again(1);
  n_.run(kFirst, ue_);
  ASSERT_EQ(n_.state(kFirst), State::registered);
  ue_.capability.octets[0] = 0xC0;  // other algorithms, so another 5G AKA
  n_.uplink(kFirst, ue_.secured(ue_.request(RegistrationKind::mobility_updating)));
  ASSERT_EQ(n_.state(kFirst), State::authentication);
  ue_.refuse_challenge = nas::MmCause::mac_failure;
  n_.step(kFirst, ue_);
  EXPECT_EQ(n_.state(kFirst), State::identification);
}

// Only the last challenges are kept, however often the UE begins.
TEST_F(CollisionTest, ManyRegistrationsBeforeTheAnswer) {
  n_.initial(kFirst, ue_.initial());
  for (uint8_t i = 0; i < 3 * kReplacedChallenges; ++i) {
    register_again(static_cast<uint8_t>(1 + i % 2));
  }
  EXPECT_EQ(n_.gmm.find(kFirst)->replaced_challenges.size(), kReplacedChallenges);
  EXPECT_EQ(n_.ausf.running(), 1U);
  std::vector<Bytes> answers;
  while (const std::optional<Bytes> pdu = n_.next(kFirst)) {
    answers.push_back(*ue_.receive(*pdu));
  }
  ASSERT_EQ(answers.size(), 1 + 3 * kReplacedChallenges);
  for (size_t i = answers.size() - 1 - kReplacedChallenges; i < answers.size(); ++i) {
    n_.uplink(kFirst, answers[i]);
  }
  n_.run(kFirst, ue_);
  EXPECT_EQ(n_.state(kFirst), State::registered);
}

// 5.4.2.7 c
TEST_F(CollisionTest, OtherRequestDuringSecurityMode) {
  n_.initial(kFirst, ue_.initial());
  n_.step(kFirst, ue_);
  ASSERT_EQ(n_.state(kFirst), State::security_mode);
  nas::RegistrationRequest request = ue_.request(RegistrationKind::initial);
  request.registration_type.follow_on_request = false;
  n_.uplink(kFirst, ue_.initial(request));
  EXPECT_EQ(n_.state(kFirst), State::authentication);
  n_.next(kFirst);  // the SECURITY MODE COMMAND
  n_.run(kFirst, ue_);
  EXPECT_EQ(n_.state(kFirst), State::registered);
}

// 5.4.3.6 d and e
TEST_F(CollisionTest, RequestsDuringIdentification) {
  nas::RegistrationRequest request = ue_.request(RegistrationKind::initial);
  request.mobile_identity = nas::Guti{};
  const Bytes first = ue_.initial(request);
  n_.initial(kFirst, first);
  n_.uplink(kFirst, first);
  EXPECT_EQ(n_.n2.downlink[kFirst.value].size(), 1U);
  EXPECT_EQ(n_.state(kFirst), State::identification);
  n_.uplink(kFirst, ue_.initial(RegistrationKind::mobility_updating));  // with the SUCI
  EXPECT_EQ(n_.state(kFirst), State::authentication);
  // The answer to the request before is not needed any more.
  n_.step(kFirst, ue_);
  EXPECT_EQ(n_.state(kFirst), State::authentication);
  n_.run(kFirst, ue_);
  EXPECT_EQ(n_.state(kFirst), State::registered);
}

// 5.5.1.2.8 d 2: the ACCEPT again, T3550 from the start, the retransmission counter as it was
TEST_F(CollisionTest, SameRequestAfterTheAccept) {
  register_ue();
  const Bytes plain = encode(ue_.request(RegistrationKind::mobility_updating));
  n_.uplink(kFirst, ue_.security->protect(plain, SecurityHeader::integrity_ciphered));
  n_.run_until(kFirst, ue_, MmType::registration_accept);
  const Bytes accept = ue_.plain.back();
  n_.advance(7s);
  n_.run_until(kFirst, ue_, MmType::registration_accept);
  Connection& c = *n_.gmm.find(kFirst);
  EXPECT_EQ(c.expiries, 1);
  n_.advance(4s);
  n_.uplink(kFirst, ue_.security->protect(plain, SecurityHeader::integrity_ciphered));
  EXPECT_EQ(c.expiries, 1);
  n_.run_until(kFirst, ue_, MmType::registration_accept);
  EXPECT_EQ(hex(ue_.plain.back()), hex(accept));
  n_.advance(5s);
  EXPECT_FALSE(n_.step(kFirst, ue_));
  n_.advance(2s);
  EXPECT_TRUE(n_.step(kFirst, ue_));
}

// 5.5.1.2.8 d 1 and g
TEST_F(CollisionTest, OtherRequestAfterTheAccept) {
  n_.initial(kFirst, ue_.initial());
  n_.run_until(kFirst, ue_, MmType::registration_accept);  // the COMPLETE is lost
  const nas::Guti first = *ue_.guti;
  n_.gmm.on_context_setup(kFirst, true);
  n_.uplink(kFirst, ue_.secured(ue_.request(RegistrationKind::mobility_updating)));
  EXPECT_EQ(n_.state(kFirst), State::accept_sent);
  EXPECT_EQ(context().old_guti, first);
  EXPECT_EQ(n_.n2.setups.size(), 1U);
  n_.run(kFirst, ue_);
  EXPECT_EQ(n_.state(kFirst), State::registered);
  EXPECT_NE(ue_.guti, first);
  EXPECT_EQ(n_.procedures.connected, 1);
}

// 5.5.1.2.8 h
TEST_F(CollisionTest, DeregistrationBeforeTheCompleteOfAnInitialRegistration) {
  n_.initial(kFirst, ue_.initial());
  n_.run_until(kFirst, ue_, MmType::registration_accept);
  n_.uplink(kFirst,
            ue_.security->protect(deregistration(false), SecurityHeader::integrity_ciphered));
  EXPECT_EQ(n_.procedures.deregistration_requests, 1);
  EXPECT_FALSE(context().registered);
  EXPECT_EQ(n_.gmm.connection_count(), 0U);
}

// 5.5.1.3.8 g: the update first, then the de-registration; with switch off at once
TEST_F(CollisionTest, DeregistrationBeforeTheCompleteOfAnUpdate) {
  register_and_release();
  n_.initial(kSecond, ue_.initial(RegistrationKind::mobility_updating));
  const Bytes complete = *n_.run_until(kSecond, ue_, MmType::registration_accept);
  n_.uplink(kSecond,
            ue_.security->protect(deregistration(false), SecurityHeader::integrity_ciphered));
  EXPECT_EQ(n_.procedures.deregistration_requests, 0);
  EXPECT_EQ(n_.state(kSecond), State::accept_sent);
  // `complete` has the NAS COUNT before; the UE sends another one.
  n_.uplink(kSecond, complete);
  EXPECT_EQ(n_.state(kSecond), State::accept_sent);
  n_.uplink(kSecond, ue_.secured(nas::RegistrationComplete{}));
  EXPECT_EQ(n_.procedures.deregistration_requests, 1);
  EXPECT_EQ(n_.gmm.connection_count(), 0U);
  ue_.leave();

  n_.initial({3}, ue_.initial(RegistrationKind::initial));
  n_.run({3}, ue_);
  ASSERT_EQ(n_.state({3}), State::registered);
  n_.uplink({3}, ue_.secured(ue_.request(RegistrationKind::mobility_updating)));
  n_.run_until({3}, ue_, MmType::registration_accept);
  n_.uplink({3}, ue_.security->protect(deregistration(true), SecurityHeader::integrity_ciphered));
  EXPECT_EQ(n_.procedures.deregistration_requests, 2);
  EXPECT_EQ(n_.gmm.connection_count(), 0U);
}

// 5.4.3.6 f
TEST_F(CollisionTest, DeregistrationDuringTheFirstRegistration) {
  n_.initial(kFirst, ue_.initial());
  n_.uplink(kFirst, deregistration(true));
  EXPECT_EQ(n_.procedures.deregistration_requests, 1);
  EXPECT_EQ(n_.gmm.connection_count(), 0U);
  EXPECT_EQ(n_.ausf.running(), 0U);
}

// 5.4.4.6 d
TEST_F(CollisionTest, RegistrationDuringConfigurationUpdate) {
  register_ue();
  nas::ConfigurationUpdateCommand command;
  command.indication = {.acknowledgement_requested = true, .registration_requested = true};
  n_.gmm.start_procedure(*n_.gmm.find(kFirst), State::configuration_update, command, 6s);
  n_.uplink(kFirst, ue_.secured(ue_.request(RegistrationKind::mobility_updating)));
  EXPECT_EQ(n_.procedures.aborted, std::vector{State::configuration_update});
  n_.run(kFirst, ue_);
  EXPECT_EQ(n_.state(kFirst), State::registered);
  EXPECT_EQ(n_.wheel.next_expiry_ns(), INT64_MAX);
}

// 5.5.2.3.5 d and e
TEST_F(CollisionTest, RegistrationDuringNetworkDeregistration) {
  register_ue();
  n_.add_session(kSupi, 1);
  n_.gmm.start_procedure(*n_.gmm.find(kFirst), State::deregistration,
                         nas::NetworkDeregistrationRequest{}, 6s);
  n_.uplink(kFirst, ue_.secured(ue_.request(RegistrationKind::mobility_updating)));
  EXPECT_EQ(n_.state(kFirst), State::deregistration);
  EXPECT_TRUE(n_.procedures.aborted.empty());
  n_.uplink(kFirst, ue_.secured(ue_.request(RegistrationKind::initial)));
  EXPECT_EQ(n_.procedures.aborted, std::vector{State::deregistration});
  EXPECT_EQ(n_.smf.release_calls.size(), 1U);
  n_.run(kFirst, ue_);
  EXPECT_EQ(n_.state(kFirst), State::registered);
  EXPECT_FALSE(context().sessions[1]);
}

// 5.5.2.3.5 b
TEST_F(CollisionTest, ConnectionLostDuringNetworkDeregistration) {
  register_ue();
  n_.gmm.start_procedure(*n_.gmm.find(kFirst), State::deregistration,
                         nas::NetworkDeregistrationRequest{}, 6s);
  n_.gmm.on_connection_lost(kFirst);
  EXPECT_FALSE(context().registered);
}

// ---- Lower layers

// 5.4.1.3.7 a
TEST_F(CollisionTest, ConnectionLostDuringAuthentication) {
  n_.initial(kFirst, ue_.initial());
  n_.gmm.on_connection_lost(kFirst);
  EXPECT_EQ(n_.gmm.connection_count(), 0U);
  EXPECT_TRUE(n_.n2.releases.empty());
  ASSERT_EQ(n_.ausf.abandon_calls.size(), 1U);
  EXPECT_EQ(n_.ausf.abandon_calls[0].reason, AbandonReason::connection_lost);
  EXPECT_EQ(n_.wheel.next_expiry_ns(), INT64_MAX);
  // Whatever still comes for the connection is ignored.
  n_.uplink(kFirst, *ue_.receive(*n_.next(kFirst)));
  n_.gmm.on_context_setup(kFirst, true);
  n_.gmm.on_release_request(kFirst, {}, AnReleaseCause::other);
  n_.gmm.on_radio_capability(kFirst, {}, {});
  n_.gmm.on_radio_capability_check(kFirst, true);
  n_.gmm.on_session_report(kFirst, 1, N2SetupFailure{});
  n_.gmm.on_key_update(kFirst, true);
  n_.gmm.on_nas_not_delivered(kFirst, {});
}

TEST_F(CollisionTest, ReleaseGoesToTheSmfWithItsCause) {
  register_ue();
  const SmContextRef ref = n_.add_session(kSupi, 1);
  n_.gmm.on_release_request(kFirst, {0, 21}, AnReleaseCause::other);
  EXPECT_EQ(n_.n2.releases.at(0).cause.value, 21);
  EXPECT_EQ(n_.smf.context(ref).last_deactivation, AnReleaseCause::other);
  EXPECT_EQ(context().connection, nullptr);
  EXPECT_EQ(n_.procedures.idle, 1);
  EXPECT_EQ(mm_state(context()), MmState::registered);
}

TEST_F(CollisionTest, SmfEndsASessionThatIsDeactivated) {
  register_ue();
  n_.add_session(kSupi, 1);
  n_.smf.answer_next_update({Bytes{0x2E, 1, 0, 0xD3}, std::nullopt, true});
  n_.release(kFirst, ue_);
  EXPECT_EQ(hex(n_.procedures.kept.at(1)), "2E0100D3");
  EXPECT_FALSE(context().sessions[1]);
  EXPECT_EQ(n_.procedures.ended_sessions, std::vector<uint8_t>{1});
}

TEST_F(CollisionTest, ReportsForOtherModules) {
  register_ue();
  n_.gmm.on_session_report(kFirst, 4, N2SetupFailure{});
  EXPECT_EQ(n_.procedures.session_reports, std::vector<uint8_t>{4});
}

TEST_F(CollisionTest, SecondInitialMessageOnAConnection) {
  register_ue();
  n_.initial(kFirst, ue_.initial());
  EXPECT_EQ(n_.state(kFirst), State::registered);
}

}  // namespace
}  // namespace gstack::core::amf::test
