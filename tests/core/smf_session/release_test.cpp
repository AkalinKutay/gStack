// PDU session release: TS 24.501 V17.18.1 6.3.3, 6.4.3, TS 23.502 V17.15.0 4.3.4.2

#include <gtest/gtest.h>

#include <chrono>
#include <string>
#include <vector>

#include "tests/core/smf_session/support.h"

namespace gstack::core::smf::test {
namespace {

using Ue = FakeAmfN1N2::Ue;

class ReleaseTest : public SmfTest {
 protected:
  size_t transfers() const { return amf_.transfer_calls.size(); }
};

TEST_F(ReleaseTest, OfTheUeWithAnOpenTunnel) {
  const SmContextRef ref = open();
  core_.calls.clear();
  const SmResponse response = uplink(ref, release_request());
  EXPECT_EQ(to_hex(*response.n1), "2e0107d324");  // RELEASE COMMAND with the PTI of the UE, #36
  EXPECT_EQ(release_cause(response.n2), std::pair(2, 0));  // nas: normal-release
  EXPECT_FALSE(response.released);
  EXPECT_EQ(state(ref), SmState::inactive_pending);
  // Step 2: the resources are free at once. The PCF hears it before the address can be reused.
  EXPECT_EQ(core_.calls,
            (std::vector<std::string>{"UserPlane.release", "SmPolicyControl.session_released"}));

  EXPECT_FALSE(report(ref, N2ReleaseResponse{}).released);
  const SmResponse last = uplink(ref, release_complete());
  EXPECT_TRUE(last.released);
  EXPECT_FALSE(last.n1 || last.n2);
  run_events();
  expect_gone(ref);
  EXPECT_TRUE(amf_.released_calls.empty() && amf_.transfer_calls.empty());
}

TEST_F(ReleaseTest, TheAnswersComeInAnyOrder) {
  // Steps 8 to 10 may happen before steps 6 and 7.
  const SmContextRef ref = open();
  uplink(ref, release_request());
  EXPECT_FALSE(uplink(ref, release_complete()).released);
  EXPECT_TRUE(report(ref, N2ReleaseResponse{}).released);
  expect_gone(ref);
}

TEST_F(ReleaseTest, WithoutATunnelOnlyTheUeAnswers) {
  const SmContextRef ref = open();
  deactivate(ref);
  const SmResponse response = uplink(ref, release_request());
  EXPECT_TRUE(response.n1);
  EXPECT_FALSE(response.n2);
  EXPECT_TRUE(uplink(ref, release_complete()).released);
}

TEST_F(ReleaseTest, BeforeTheGnbHasSetTheSessionUp) {
  const SmContextRef ref = establishing();
  EXPECT_TRUE(uplink(ref, release_request()).n2);
  EXPECT_FALSE(accept_setup(ref, {1}).n2);  // the setup is answered first
  EXPECT_EQ(state(ref), SmState::inactive_pending);
  report(ref, N2ReleaseResponse{});
  EXPECT_TRUE(uplink(ref, release_complete()).released);
}

TEST_F(ReleaseTest, AnotherReleaseRequestIsIgnored) {
  // 6.3.3.5 c; T3582 of the UE repeats it with the same PTI.
  const SmContextRef ref = open();
  uplink(ref, release_request());
  const SmResponse response = uplink(ref, release_request());
  EXPECT_FALSE(response.n1 || response.n2 || response.released);
}

TEST_F(ReleaseTest, AModificationRequestIsIgnored) {
  // 6.3.3.5 b
  const SmContextRef ref = open();
  ASSERT_TRUE(smf_.release(ref, nas::SmCause::reactivation_requested));
  EXPECT_FALSE(uplink(ref, modification_request()).n1);
  EXPECT_EQ(state(ref), SmState::inactive_pending);
}

TEST_F(ReleaseTest, ALateAnswerToADeferredCommandIsIgnored) {
  const SmContextRef ref = idle();
  Modification command;
  command.pco = from_hex("80 000d 04 08080808");
  command.on_idle = OnIdle::defer;
  ASSERT_TRUE(smf_.modify(ref, command));
  uplink(ref, release_request());
  EXPECT_FALSE(uplink(ref, modification_complete()).n1);
  EXPECT_EQ(state(ref), SmState::inactive_pending);
}

TEST_F(ReleaseTest, OfTheNetwork) {
  const SmContextRef ref = open();
  ASSERT_TRUE(smf_.release(ref, nas::SmCause::reactivation_requested));
  ASSERT_EQ(transfers(), 1U);
  EXPECT_EQ(to_hex(*last_transfer().n1), "2e0100d327");  // PTI 0, #39
  // radioNetwork: release-due-to-5gc-generated-reason
  EXPECT_EQ(release_cause(last_transfer().n2), std::pair(0, 4));
  EXPECT_EQ(last_transfer().key, kInternet);
  report(ref, N2ReleaseResponse{});
  EXPECT_TRUE(uplink(ref, release_complete(1, 0)).released);
  run_events();
  expect_gone(ref);
  EXPECT_FALSE(smf_.release(ref, nas::SmCause::reactivation_requested));
}

TEST_F(ReleaseTest, OfTheNetworkWithAnIdleUe) {
  const SmContextRef ref = idle();
  ASSERT_TRUE(smf_.release(ref, nas::SmCause::reactivation_requested));
  EXPECT_EQ(amf_.transfer_calls.at(0).status, N1N2Status::paging);
  EXPECT_FALSE(last_transfer().n2);
  // The UE answers the paging. It gets the command, but no user plane (6.3.3.5 d).
  const auto deliveries = amf_.connect_ue(kSupi, smf_);
  ASSERT_EQ(deliveries.size(), 1U);
  EXPECT_EQ(deliveries[0].n1.size(), 1U);
  EXPECT_FALSE(activate(ref).n2);
  EXPECT_TRUE(uplink(ref, release_complete(1, 0)).released);
}

TEST_F(ReleaseTest, OfTheNetworkWithoutAnAnswerToThePaging) {
  const SmContextRef ref = idle();
  ASSERT_TRUE(smf_.release(ref, nas::SmCause::reactivation_requested));
  amf_.fail_paging(kSupi, smf_);
  run_events();
  expect_gone(ref);
  EXPECT_EQ(amf_.released_calls, std::vector{ref});
}

TEST_F(ReleaseTest, OfTheNetworkWithAnUnreachableUe) {
  // Step 3: the AMF is told that the session is gone.
  const SmContextRef ref = idle();
  amf_.set_ue(kSupi, Ue::unreachable);
  ASSERT_TRUE(smf_.release(ref, nas::SmCause::reactivation_requested));
  EXPECT_TRUE(amf_.released_calls.empty());  // not on the stack of the caller
  run_events();
  expect_gone(ref);
  EXPECT_EQ(amf_.released_calls, std::vector{ref});
}

TEST_F(ReleaseTest, T3592RepeatsTheSameCommandFourTimes) {
  const SmContextRef ref = open();
  const Bytes command = uplink(ref, release_request()).n1.value();
  report(ref, N2ReleaseResponse{});
  for (size_t repetition = 1; repetition <= 4; ++repetition) {
    pass_seconds(15);
    EXPECT_EQ(transfers(), repetition - 1);
    pass_seconds(1);
    ASSERT_EQ(transfers(), repetition);
    EXPECT_EQ(last_transfer().n1, command);
    EXPECT_FALSE(last_transfer().n2);
  }
  EXPECT_EQ(state(ref), SmState::inactive_pending);
  pass_seconds(16);
  EXPECT_EQ(transfers(), 4U);
  expect_gone(ref);
  EXPECT_EQ(amf_.released_calls, std::vector{ref});
}

TEST_F(ReleaseTest, TheAnswerStopsTheRepetition) {
  const SmContextRef ref = open();
  uplink(ref, release_request());
  pass_seconds(20);
  EXPECT_EQ(transfers(), 1U);
  EXPECT_FALSE(uplink(ref, release_complete()).released);
  // Only the gNB has not answered: nothing is sent, and the session does not stay for ever.
  pass_seconds(59);
  EXPECT_EQ(state(ref), SmState::inactive_pending);
  pass_seconds(16);
  EXPECT_EQ(transfers(), 1U);
  expect_gone(ref);
}

TEST_F(ReleaseTest, AConnectionThatEndsAnswersForTheGnb) {
  const SmContextRef ref = open();
  uplink(ref, release_request());
  EXPECT_FALSE(deactivate(ref).released);
  EXPECT_TRUE(uplink(ref, release_complete()).released);

  const SmContextRef other = open();
  uplink(other, release_request());
  uplink(other, release_complete());
  EXPECT_TRUE(deactivate(other).released);

  const SmContextRef third = open();
  uplink(third, release_request());
  uplink(third, release_complete());
  EXPECT_TRUE(report(third, N2NotifyReleased{}).released);
}

TEST_F(ReleaseTest, TheAcceptDoesNotReachTheUe) {
  // 6.4.1.7 e: the gNB may have set the session up.
  const SmContextRef ref = establishing();
  amf_.fail_nas_delivery(kInternet, smf_);
  run_events();
  EXPECT_EQ(expect_message<nas::EstablishmentReject>(last_transfer().n1).cause,
            nas::SmCause::insufficient_resources);
  EXPECT_EQ(release_cause(last_transfer().n2), std::pair(0, 4));
  expect_gone(ref);
  EXPECT_EQ(amf_.released_calls, std::vector{ref});
}

TEST_F(ReleaseTest, OfTheAmf) {
  // Step 1c: without a message to the UE, in every state
  for (const bool answered : {false, true}) {
    const SmContextRef ref = answered ? open() : establishing();
    smf_.release_sm_context(ref, SmReleaseCause::ue_deregistered);
    run_events();
    expect_gone(ref);
    smf_.release_sm_context(ref, SmReleaseCause::ue_deregistered);  // not known any more
    EXPECT_EQ(observer_.released.back().cause, SmReleaseCause::ue_deregistered);
  }
  EXPECT_TRUE(amf_.transfer_calls.empty() && amf_.released_calls.empty());
}

TEST_F(ReleaseTest, TheAmfReleasesWhatTheSmfHasJustReleased) {
  const SmContextRef ref = idle();
  amf_.set_ue(kSupi, Ue::unreachable);
  ASSERT_TRUE(smf_.release(ref, nas::SmCause::reactivation_requested));
  // The notification is in the queue.
  EXPECT_TRUE(activate(ref).released);
  EXPECT_EQ(to_hex(uplink(ref, release_request()).n1.value()), "2e0107d22b");  // #43
  smf_.release_sm_context(ref, SmReleaseCause::replaced);
  smf_.n1n2_failed(ref, N1N2Failure::paging_no_response);
  amf_.set_ue(kSupi, Ue::connected);
  const SmContextRef next = open();
  EXPECT_NE(next, ref);
  EXPECT_EQ(state(next), SmState::active);
}

TEST_F(ReleaseTest, TheObserverHearsItWhenTheResourcesAreGone) {
  const SmContextRef ref = open(kIms);
  uplink(ref, release_request(2));
  run_events();
  ASSERT_EQ(observer_.released.size(), 1U);
  EXPECT_EQ(observer_.released[0].ref, ref);
  EXPECT_EQ(observer_.released[0].key, kIms);
  EXPECT_TRUE(observer_.released[0].ims);
  EXPECT_FALSE(observer_.released[0].cause);
  report(ref, N2ReleaseResponse{});
  uplink(ref, release_complete(2));
  run_events();
  EXPECT_EQ(observer_.released.size(), 1U);
  EXPECT_FALSE(smf_.update_rules(ref, {}));
}

TEST_F(ReleaseTest, TheUeDoesNotKnowTheSession) {
  // 6.5.3: #43 ends it, #47 only if it answers the ACCEPT.
  const SmContextRef ref = open();
  uplink(ref, modification_request(1, kPti));  // the UE uses the PTI of the ACCEPT again
  EXPECT_FALSE(uplink(ref, status(nas::SmCause::pti_mismatch, kPti)).released);
  EXPECT_EQ(state(ref), SmState::active);
  const SmResponse response = uplink(ref, status(nas::SmCause::invalid_pdu_session_identity, 0));
  EXPECT_TRUE(response.released);
  EXPECT_EQ(release_cause(response.n2), std::pair(0, 4));
  EXPECT_FALSE(response.n1);
}

TEST_F(ReleaseTest, WithoutATimerTheSessionEndsAtOnce) {
  use_up_timers();
  const SmContextRef ref = open();
  EXPECT_TRUE(uplink(ref, release_request()).n1);
  EXPECT_EQ(state(ref), SmState::inactive_pending);
  run_events();
  EXPECT_EQ(smf_.find(ref), nullptr);
  EXPECT_EQ(amf_.released_calls, std::vector{ref});
}

TEST_F(ReleaseTest, ATimerThatExpiresWithTheAnswerDoesNothing) {
  const SmContextRef ref = open();
  uplink(ref, release_request());
  report(ref, N2ReleaseResponse{});
  timers_.advance(17'000'000'000);  // the event is in the queue
  EXPECT_TRUE(uplink(ref, release_complete()).released);
  const SmContextRef next = establishing();
  uplink(next, release_request());
  run_events();
  EXPECT_EQ(transfers(), 0U);
}

class OtherTimersTest : public SmfTest {
 protected:
  static SmfConfig config() {
    SmfConfig config = default_config();
    config.t3591 = std::chrono::seconds(5);
    config.t3592 = std::chrono::seconds(9);
    return config;
  }
  OtherTimersTest() : SmfTest(config()) {}
};
TEST_F(OtherTimersTest, TheirValuesComeFromTheConfiguration) {
  const SmContextRef ref = open(kIms);
  ASSERT_TRUE(smf_.modify(ref, add_voice()));
  pass_seconds(4);
  EXPECT_EQ(amf_.transfer_calls.size(), 1U);
  pass_seconds(1);
  EXPECT_EQ(amf_.transfer_calls.size(), 2U);
  uplink(ref, release_request(2));
  pass_seconds(8);
  EXPECT_EQ(amf_.transfer_calls.size(), 2U);
  pass_seconds(1);
  EXPECT_EQ(amf_.transfer_calls.size(), 3U);
}

TEST(SessionManagerLifetime, RunningTimersDieWithIt) {
  fakes::FakeCore core;
  TimerWheel timers(8, 10'000'000, 0);
  fakes::FakeUdm udm(core);
  udm.add(fakes::make_subscriber(kSupi.imsi));
  fakes::FakeSmPolicyControl pcf(core);
  fakes::FakeUserPlane upf(core);
  {
    SessionManager smf(default_config(), {core, timers, udm, pcf, upf});
    const Bytes request = from_hex("2e0107c1ffff");
    const CreateSmResponse created =
        smf.create_sm_context({kInternet, {}, "", RequestType::initial, request});
    const Bytes release = from_hex("2e0107d1");
    UpdateSmContext update;
    update.n1 = release;
    smf.update_sm_context(created.ref.value(), update);
    EXPECT_NE(timers.next_expiry_ns(), INT64_MAX);
  }
  EXPECT_EQ(timers.next_expiry_ns(), INT64_MAX);
}

}  // namespace
}  // namespace gstack::core::smf::test
