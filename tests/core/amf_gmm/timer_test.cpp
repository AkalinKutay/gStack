#include <algorithm>

#include "tests/core/amf_gmm/toy_fixture.h"

// Retransmission: four times, and the fifth expiry ends the procedure (core-network.md 2.7).
namespace gstack::core::amf::test {
namespace {

using nas::MmType;
using nas::RegistrationKind;

class TimerTest : public ToyNetwork {
 protected:
  // Lets the next timer expire; returns the time until then in full seconds.
  std::chrono::seconds expire() {
    std::chrono::milliseconds waited{0};
    const int64_t expiry = n_.wheel.next_expiry_ns();
    while (n_.wheel.next_expiry_ns() == expiry && waited < 1min) {
      n_.advance(10ms);
      waited += 10ms;
    }
    return std::chrono::round<std::chrono::seconds>(waited);
  }
  // The UE is silent from now on. Four repetitions 6 s apart, then the end of the connection;
  // returns the plain messages.
  std::vector<Bytes> expect_five_expiries(ConnectionId id, MmType type) {
    ue_.answers = false;
    while (n_.step(id, ue_)) {
    }
    std::vector<Bytes> repeated;
    for (int i = 0; i < 4; ++i) {
      EXPECT_EQ(expire(), 6s) << i;
      EXPECT_TRUE(n_.step(id, ue_)) << i;
      EXPECT_EQ(ue_.received.back(), type);
      repeated.push_back(ue_.plain.back());
      EXPECT_FALSE(n_.step(id, ue_)) << i;
    }
    EXPECT_NE(n_.gmm.find(id), nullptr);
    EXPECT_EQ(expire(), 6s);
    EXPECT_FALSE(n_.step(id, ue_));
    EXPECT_EQ(n_.gmm.find(id), nullptr);
    EXPECT_TRUE(n_.n2.released(id));
    EXPECT_EQ(n_.ausf.running(), 0U);
    return repeated;
  }
};

TEST_F(TimerTest, T3570IdentityRequest) {
  nas::RegistrationRequest request = ue_.request(RegistrationKind::initial);
  request.mobile_identity = nas::Guti{};
  n_.initial(kFirst, ue_.initial(request));
  ASSERT_EQ(n_.state(kFirst), State::identification);
  expect_five_expiries(kFirst, MmType::identity_request);
  EXPECT_TRUE(n_.ausf.authenticate_calls.empty());
}

TEST_F(TimerTest, T3560AuthenticationRequest) {
  n_.initial(kFirst, ue_.initial());
  const Bytes first = n_.n2.downlink[kFirst.value].front();
  for (const Bytes& again : expect_five_expiries(kFirst, MmType::authentication_request)) {
    EXPECT_EQ(hex(again), hex(first));  // no new vector
  }
  ASSERT_EQ(n_.ausf.abandon_calls.size(), 1U);
  EXPECT_EQ(n_.ausf.abandon_calls[0].reason, AbandonReason::timeout);
}

// Every procedure has its own five expiries, also if one follows the other at once.
TEST_F(TimerTest, ExpiriesOfTheProcedureBefore) {
  n_.initial(kFirst, ue_.initial());
  n_.advance(25s);  // four of T3560
  for (int i = 0; i < 4; ++i) {
    n_.next(kFirst);
  }
  ASSERT_TRUE(n_.step(kFirst, ue_));
  ASSERT_EQ(n_.state(kFirst), State::security_mode);
  expect_five_expiries(kFirst, MmType::security_mode_command);
}

TEST_F(TimerTest, T3560SecurityModeCommand) {
  n_.initial(kFirst, ue_.initial());
  n_.step(kFirst, ue_);
  ASSERT_EQ(n_.state(kFirst), State::security_mode);
  expect_five_expiries(kFirst, MmType::security_mode_command);
  EXPECT_EQ(n_.gmm.find(kSupi), nullptr);
}

TEST_F(TimerTest, T3550RegistrationAccept) {
  register_and_release();
  const nas::Guti old = *ue_.guti;
  n_.initial(kSecond, ue_.initial(RegistrationKind::mobility_updating));
  for (const Bytes& again : expect_five_expiries(kSecond, MmType::registration_accept)) {
    EXPECT_EQ(hex(again), hex(ue_.plain.back()));  // the same 5G-GUTI
  }
  // 5.5.1.2.8 c: the UE is registered and both 5G-GUTIs are valid.
  EXPECT_TRUE(context().registered);
  EXPECT_EQ(n_.gmm.find(old.s_tmsi), &context());
  EXPECT_NE(context().guti, old);
  EXPECT_EQ(n_.gmm.find(context().guti->s_tmsi), &context());
  EXPECT_EQ(n_.procedures.connected, 1);  // of the first registration
}

// 4.4.3.1: every repetition has a NAS COUNT of its own, and the UE can answer each of them.
TEST_F(TimerTest, RepetitionsAreProtectedAgain) {
  n_.initial(kFirst, ue_.initial());
  n_.step(kFirst, ue_);
  n_.next(kFirst);
  n_.advance(7s);
  Bytes second = *n_.next(kFirst);
  EXPECT_EQ(second[6], 1);  // sequence number
  n_.uplink(kFirst, *ue_.receive(second));
  n_.next(kFirst);  // the ACCEPT is lost
  n_.advance(7s);
  n_.run(kFirst, ue_);
  EXPECT_EQ(n_.state(kFirst), State::registered);
  EXPECT_EQ(n_.n2.setups.size(), 1U);
}

TEST_F(TimerTest, AnAnswerStopsTheTimer) {
  register_ue();
  EXPECT_EQ(n_.wheel.next_expiry_ns(), INT64_MAX);
  n_.advance(60s);
  EXPECT_FALSE(n_.step(kFirst, ue_));
}

TEST_F(TimerTest, ValuesOfTheConfiguration) {
  GmmConfig config;
  config.timers.t3560 = 2s;
  Network network(config);
  network.udm.add(fakes::make_subscriber(kSupi.imsi));
  network.initial(kFirst, ue_.initial());
  EXPECT_NEAR(static_cast<double>(network.wheel.next_expiry_ns()), 2e9, 2e7);
}

// 5.3.7
TEST_F(TimerTest, MobileReachableThenImplicitDeregistration) {
  register_ue();
  n_.add_session(kSupi, 1);
  n_.release(kFirst, ue_);
  const nas::Guti guti = *ue_.guti;
  n_.advance(54min - 1s);
  EXPECT_TRUE(context().reachable);
  n_.advance(2s);
  EXPECT_FALSE(context().reachable);
  EXPECT_TRUE(context().registered);
  n_.advance(54min - 3s);
  EXPECT_TRUE(context().registered);
  n_.advance(4s);
  EXPECT_FALSE(context().registered);
  EXPECT_EQ(n_.smf.release_calls.at(0).cause, SmReleaseCause::implicit_deregistration);
  EXPECT_EQ(n_.procedures.deregistered, 1);
  EXPECT_EQ(n_.gmm.registered_count(), 0U);
  EXPECT_EQ(n_.wheel.next_expiry_ns(), INT64_MAX);
  // 5G-GUTI and keys stay (TS 33.501 6.8.1.1.1).
  EXPECT_EQ(n_.gmm.find(guti.s_tmsi), &context());
  n_.attach(kSecond, ue_, RegistrationKind::mobility_updating);
  EXPECT_EQ(n_.state(kSecond), State::registered);
  EXPECT_EQ(last<nas::RegistrationAccept>(ue_).pdu_session_status, nas::PduSessionSet{});
}

TEST_F(TimerTest, ANewConnectionStopsTheReachableTimer) {
  register_and_release();
  n_.advance(59min);
  EXPECT_FALSE(context().reachable);
  n_.attach(kSecond, ue_, RegistrationKind::periodic_updating);
  EXPECT_TRUE(context().reachable);
  EXPECT_EQ(n_.wheel.next_expiry_ns(), INT64_MAX);
}

// Procedures of amf/service with the timer of the state machine
TEST_F(TimerTest, FifthExpiryOfOtherProcedures) {
  register_ue();
  Connection& c = *n_.gmm.find(kFirst);
  nas::ConfigurationUpdateCommand command;
  command.indication = {.acknowledgement_requested = true, .registration_requested = false};
  EXPECT_TRUE(n_.gmm.start_procedure(c, State::configuration_update, command, 6s));
  n_.advance(29s);
  EXPECT_EQ(n_.state(kFirst), State::configuration_update);
  EXPECT_EQ(n_.n2.downlink[kFirst.value].size(), 5U);
  n_.advance(2s);
  EXPECT_EQ(n_.state(kFirst), State::registered);
  EXPECT_EQ(n_.procedures.failed, std::vector{State::configuration_update});

  EXPECT_TRUE(
      n_.gmm.start_procedure(c, State::deregistration, nas::NetworkDeregistrationRequest{}, 6s));
  EXPECT_EQ(mm_state(context()), MmState::deregistered_initiated);
  n_.advance(31s);
  EXPECT_FALSE(context().registered);
  EXPECT_EQ(n_.gmm.connection_count(), 0U);
}

}  // namespace
}  // namespace gstack::core::amf::test
