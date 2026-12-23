#include <gtest/gtest.h>

#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "tests/core/fakes/fake_amf.h"
#include "tests/core/fakes/fake_smf.h"

namespace gstack::core::fakes {
namespace {

const PduSessionKey kInternet{{"001010000000001"}, 1};
const PduSessionKey kIms{{"001010000000001"}, 2};
const GtpTunnel kGnb{{0x7F000002}, 77};

// TS 24.501 table 9.7.2
Bytes n1(uint8_t pdu_session_id, uint8_t type) { return {0x2E, pdu_session_id, 9, type}; }

QosFlow voice_flow() {
  QosFlow flow{2, 1, {2, true, false}, std::nullopt};
  flow.gbr = GbrRates{{56'000, 56'000}, {56'000, 56'000}};
  return flow;
}

class FakeSessionTest : public testing::Test {
 protected:
  // A session whose resources the gNB has not set up yet.
  SmContextRef create(const PduSessionKey& key, const std::string& dnn) {
    const Bytes request = n1(key.pdu_session_id, 0xC1);
    CreateSmContext create;
    create.key = key;
    create.dnn = dnn;
    create.n1 = request;
    const CreateSmResponse created = smf_.create_sm_context(create);
    EXPECT_TRUE(created.ref);
    amf_.attach(key, *created.ref);
    return *created.ref;
  }
  // An active session, as after PDU SESSION RESOURCE SETUP RESPONSE.
  SmContextRef open(const PduSessionKey& key, const std::string& dnn) {
    const SmContextRef ref = create(key, dnn);
    report(ref, N2SetupResponse{kGnb, {}, {}});
    return ref;
  }
  N1N2Status transfer(const PduSessionKey& key, std::optional<Bytes> message,
                      std::optional<N2SmRequest> n2, OnIdle on_idle = OnIdle::page) {
    return amf_.n1n2_transfer({key, std::move(message), std::move(n2), on_idle});
  }
  SmResponse report(SmContextRef ref, const N2SmReport& n2) {
    UpdateSmContext update;
    update.n2 = n2;
    return smf_.update_sm_context(ref, update);
  }
  SmResponse uplink(SmContextRef ref, const Bytes& message) {
    UpdateSmContext update;
    update.n1 = message;
    return smf_.update_sm_context(ref, update);
  }
  SmResponse switch_up(SmContextRef ref, UpAction up,
                       AnReleaseCause cause = AnReleaseCause::other) {
    UpdateSmContext update;
    update.up = up;
    update.release_cause = cause;
    return smf_.update_sm_context(ref, update);
  }

  FakeCore core_;
  FakeSmf smf_{core_};
  FakeAmfN1N2 amf_{core_};
};

TEST_F(FakeSessionTest, CreationIsAnsweredWithAcceptAndSetupRequest) {
  smf_.default_flows.push_back(voice_flow());
  const Bytes request = n1(1, 0xC1);
  const CreateSmContext create{kInternet, {2, 5}, "", RequestType::initial, request};
  const CreateSmResponse created = smf_.create_sm_context(create);
  ASSERT_TRUE(created.ref);
  EXPECT_EQ(created.response.n1, n1(1, 0xC2));
  ASSERT_TRUE(created.response.n2);
  const auto& setup = std::get<N2SetupRequest>(*created.response.n2);
  EXPECT_EQ(setup.snssai, (SNssai{2, 5}));
  EXPECT_NE(setup.ul.teid, 0U);
  EXPECT_EQ(setup.flows.size(), 2U);
  EXPECT_EQ(smf_.find(kInternet), created.ref);
  EXPECT_FALSE(smf_.context(*created.ref).dl);
  EXPECT_EQ(smf_.context(*created.ref).dnn, "internet");

  FailedList failed;
  failed.push_back({2, {}});
  report(*created.ref, N2SetupResponse{kGnb, {}, failed});
  EXPECT_EQ(smf_.context(*created.ref).dl->teid, 77U);
  EXPECT_EQ(smf_.context(*created.ref).flows.size(), 1U);
  EXPECT_EQ(smf_.create_calls.at(0).n1, request);
}

TEST_F(FakeSessionTest, RejectionHasNoContext) {
  smf_.reject_next();
  const Bytes request = n1(1, 0xC1);
  CreateSmContext create;
  create.key = kInternet;
  create.n1 = request;
  const CreateSmResponse rejected = smf_.create_sm_context(create);
  EXPECT_FALSE(rejected.ref);
  EXPECT_EQ(rejected.response.n1, n1(1, 0xC3));
  EXPECT_FALSE(rejected.response.n2);
  EXPECT_EQ(smf_.context_count(), 0U);
  EXPECT_TRUE(smf_.create_sm_context(create).ref);
}

TEST_F(FakeSessionTest, TheReleaseCauseDecidesOnGbrFlows) {
  // core-network.md 7.4
  smf_.default_flows.push_back(voice_flow());
  for (const auto& [cause, flows] :
       {std::pair{AnReleaseCause::user_inactivity, 2U}, std::pair{AnReleaseCause::redirection, 2U},
        std::pair{AnReleaseCause::new_nas_connection, 2U}, std::pair{AnReleaseCause::other, 1U}}) {
    const SmContextRef ref = open(kIms, "ims");
    switch_up(ref, UpAction::deactivate, cause);
    EXPECT_FALSE(smf_.context(ref).dl);
    EXPECT_EQ(smf_.context(ref).last_deactivation, cause);
    const SmResponse again = switch_up(ref, UpAction::activate);
    EXPECT_EQ(std::get<N2SetupRequest>(again.n2.value()).flows.size(), flows);
    smf_.release_sm_context(ref, SmReleaseCause::replaced);
  }
}

TEST_F(FakeSessionTest, ReportsOfTheGnbChangeTheContext) {
  smf_.default_flows.push_back(voice_flow());
  const SmContextRef ref = open(kIms, "ims");
  FailedList released;
  released.push_back({2, {}});
  report(ref, N2Notify{released});
  EXPECT_EQ(smf_.context(ref).flows.size(), 1U);
  report(ref, N2ModifyResponse{GtpTunnel{{1}, 2}, {}, {}});
  EXPECT_EQ(smf_.context(ref).dl->teid, 2U);
  report(ref, N2ModifyFailure{});
  EXPECT_TRUE(smf_.context(ref).dl);
  report(ref, N2NotifyReleased{});
  EXPECT_FALSE(smf_.context(ref).dl);
  EXPECT_FALSE(report(ref, N2ReleaseResponse{}).released);
  EXPECT_EQ(smf_.context_count(), 1U);
}

TEST_F(FakeSessionTest, AFailedSetupRejectsOnlyANewSession) {
  // TS 24.501 6.4.1.7 e: the ACCEPT did not reach the UE.
  const SmContextRef fresh = create(kIms, "ims");
  const SmResponse rejected = report(fresh, N2SetupFailure{});
  EXPECT_EQ(rejected.n1, n1(2, 0xC3));
  EXPECT_TRUE(rejected.released);
  EXPECT_EQ(smf_.context_count(), 0U);

  const SmContextRef ref = open(kIms, "ims");
  switch_up(ref, UpAction::deactivate, AnReleaseCause::user_inactivity);
  switch_up(ref, UpAction::activate);
  const SmResponse kept = report(ref, N2SetupFailure{});
  EXPECT_FALSE(kept.n1);
  EXPECT_FALSE(kept.released);
  EXPECT_FALSE(smf_.context(ref).dl);
}

TEST_F(FakeSessionTest, AResourceReleaseAloneDoesNotCountForALaterRelease) {
  // The gNB also answers so when only the user plane was closed (TS 23.502 4.3.7).
  const SmContextRef ref = open(kInternet, "");
  EXPECT_FALSE(report(ref, N2ReleaseResponse{}).released);
  EXPECT_FALSE(smf_.context(ref).an_released);
  EXPECT_FALSE(uplink(ref, n1(1, 0xD4)).released);
  EXPECT_FALSE(smf_.context(ref).ue_released);
  report(ref, N2SetupResponse{kGnb, {}, {}});
  uplink(ref, n1(1, 0xD1));
  EXPECT_FALSE(uplink(ref, n1(1, 0xD4)).released);
  EXPECT_TRUE(report(ref, N2ReleaseResponse{}).released);
}

TEST_F(FakeSessionTest, ReleaseEndsWhenUeAndGnbHaveAnswered) {
  for (const bool gnb_first : {true, false}) {
    const SmContextRef ref = open(kInternet, "");
    const SmResponse command = uplink(ref, n1(1, 0xD1));
    EXPECT_EQ(command.n1, n1(1, 0xD3));
    ASSERT_TRUE(command.n2);
    EXPECT_TRUE(std::holds_alternative<N2ReleaseCommand>(*command.n2));
    const auto from_gnb = [&] { return report(ref, N2ReleaseResponse{}).released; };
    const auto from_ue = [&] { return uplink(ref, n1(1, 0xD4)).released; };
    EXPECT_FALSE(gnb_first ? from_gnb() : from_ue());
    EXPECT_TRUE(gnb_first ? from_ue() : from_gnb());
    EXPECT_FALSE(smf_.find(kInternet));
  }
  // Without user plane the gNB has nothing to release.
  const SmContextRef idle = open(kInternet, "");
  switch_up(idle, UpAction::deactivate);
  EXPECT_FALSE(uplink(idle, n1(1, 0xD1)).n2);
  EXPECT_TRUE(uplink(idle, n1(1, 0xD4)).released);
}

TEST_F(FakeSessionTest, ScriptedAnswersReplaceTheDefault) {
  const SmContextRef ref = open(kInternet, "");
  SmResponse gone;
  gone.released = true;
  smf_.answer_next_update({Bytes{1}, std::nullopt, false});
  smf_.answer_next_update(gone);
  EXPECT_EQ(switch_up(ref, UpAction::activate).n1, Bytes{1});
  EXPECT_TRUE(switch_up(ref, UpAction::activate).released);
  EXPECT_EQ(smf_.context_count(), 0U);
}

TEST_F(FakeSessionTest, AReleaseByTheSmfCrossesCallsOfTheAmf) {
  const SmContextRef ref = open(kInternet, "");
  smf_.release_session(ref, amf_);
  EXPECT_FALSE(smf_.find(kInternet));
  EXPECT_TRUE(switch_up(ref, UpAction::activate).released);  // the AMF does not know yet
  EXPECT_TRUE(amf_.released_calls.empty());
  core_.run_events();
  EXPECT_EQ(amf_.released_calls, std::vector{ref});
  EXPECT_DEATH(switch_up(ref, UpAction::activate), "not valid any more");
}

TEST_F(FakeSessionTest, ALateReleaseDoesNotHitTheNewSession) {
  const SmContextRef old = open(kIms, "ims");
  smf_.release_session(old, amf_);
  // Before the event arrives the UE establishes PDU session 2 again.
  smf_.release_sm_context(old, SmReleaseCause::replaced);
  EXPECT_DEATH(switch_up(old, UpAction::activate), "not valid any more");
  const SmContextRef fresh = open(kIms, "ims");
  core_.run_events();
  EXPECT_EQ(smf_.find(kIms), fresh);
  EXPECT_EQ(smf_.context_count(), 1U);
  EXPECT_EQ(transfer(kIms, n1(2, 0xCB), std::nullopt), N1N2Status::sent);
}

TEST_F(FakeSessionTest, MisuseOfTheSmfAborts) {
  const Bytes wrong = n1(1, 0xD1);
  const Bytes request = n1(1, 0xC1);
  CreateSmContext create;
  create.key = kInternet;
  create.n1 = wrong;
  EXPECT_DEATH(smf_.create_sm_context(create), "ESTABLISHMENT REQUEST");
  create.n1 = request;
  create.key.pdu_session_id = 16;
  EXPECT_DEATH(smf_.create_sm_context(create), "PDU session ID");
  EXPECT_DEATH(smf_.release_sm_context({5}, SmReleaseCause::replaced), "not valid any more");
  const SmContextRef ref = open(kInternet, "");
  EXPECT_DEATH(open(kInternet, ""), "release the old context");
  EXPECT_DEATH(smf_.n1n2_failed(ref, N1N2Failure::paging_no_response), "was not posted");
}

TEST_F(FakeSessionTest, ConnectedUesGetTheMessageAtOnce) {
  const SmContextRef ref = open(kIms, "ims");
  EXPECT_EQ(transfer(kIms, n1(2, 0xCB), N2ModifyRequest{}), N1N2Status::sent);
  EXPECT_EQ(transfer(kIms, n1(2, 0xCB), std::nullopt, OnIdle::defer), N1N2Status::sent);
  amf_.set_ue(kIms.supi, FakeAmfN1N2::Ue::unreachable);
  EXPECT_EQ(transfer(kIms, n1(2, 0xCB), std::nullopt), N1N2Status::not_reachable);
  ASSERT_EQ(amf_.transfer_calls.size(), 3U);
  EXPECT_EQ(amf_.transfer_calls[0].message.n1, n1(2, 0xCB));
  EXPECT_EQ(amf_.transfer_calls[2].status, N1N2Status::not_reachable);
  EXPECT_TRUE(amf_.connect_ue(kIms.supi, smf_).empty());  // nothing was kept
  amf_.fail_nas_delivery(kIms, smf_);
  EXPECT_TRUE(smf_.failed_calls.empty());
  core_.run_events();
  ASSERT_EQ(smf_.failed_calls.size(), 1U);
  EXPECT_EQ(smf_.failed_calls[0].ref, ref);
  EXPECT_EQ(smf_.failed_calls[0].failure, N1N2Failure::nas_not_delivered);
}

TEST_F(FakeSessionTest, AnIdleUeGetsEveryN1InOrderAndN2FromTheSmf) {
  // TS 23.502 4.2.3.3 step 3b
  open(kInternet, "");
  const SmContextRef ims = open(kIms, "ims");
  amf_.set_ue(kIms.supi, FakeAmfN1N2::Ue::idle);
  const Bytes first = {0x2E, 2, 0, 0xCB, 1};
  const Bytes second = {0x2E, 2, 0, 0xCB, 2};
  EXPECT_EQ(transfer(kIms, first, N2SetupRequest{}), N1N2Status::paging);         // a voice rule
  EXPECT_EQ(transfer(kIms, std::nullopt, N2SetupRequest{}), N1N2Status::paging);  // buffered SIP
  EXPECT_EQ(transfer(kIms, second, std::nullopt), N1N2Status::paging);
  smf_.update_calls.clear();

  const std::vector<FakeAmfN1N2::Delivery> delivered = amf_.connect_ue(kIms.supi, smf_);
  ASSERT_EQ(delivered.size(), 1U);
  EXPECT_EQ(delivered[0].key, kIms);
  EXPECT_EQ(delivered[0].n1, (std::vector<Bytes>{first, second}));
  ASSERT_TRUE(delivered[0].response);
  EXPECT_TRUE(std::holds_alternative<N2SetupRequest>(delivered[0].response->n2.value()));
  ASSERT_EQ(smf_.update_calls.size(), 1U);
  EXPECT_EQ(smf_.update_calls[0].ref, ims);
  EXPECT_EQ(smf_.update_calls[0].up, UpAction::activate);
  EXPECT_EQ(transfer(kInternet, n1(1, 0xCB), std::nullopt), N1N2Status::sent);
}

TEST_F(FakeSessionTest, N1AloneDoesNotOpenTheUserPlane) {
  const SmContextRef ref = open(kIms, "ims");
  switch_up(ref, UpAction::deactivate, AnReleaseCause::user_inactivity);
  amf_.set_ue(kIms.supi, FakeAmfN1N2::Ue::idle);
  smf_.update_calls.clear();
  EXPECT_EQ(transfer(kIms, n1(2, 0xD3), std::nullopt), N1N2Status::paging);
  const std::vector<FakeAmfN1N2::Delivery> delivered = amf_.connect_ue(kIms.supi, smf_);
  ASSERT_EQ(delivered.size(), 1U);
  EXPECT_EQ(delivered[0].n1, std::vector<Bytes>{n1(2, 0xD3)});
  EXPECT_FALSE(delivered[0].response);
  EXPECT_TRUE(smf_.update_calls.empty());
}

TEST_F(FakeSessionTest, DeferredMessagesWaitWithoutPaging) {
  // TS 23.502 4.3.3.2 step 3b
  const SmContextRef ref = open(kIms, "ims");
  amf_.set_ue(kIms.supi, FakeAmfN1N2::Ue::idle);
  const Bytes remove_voice = {0x2E, 2, 0, 0xCB, 1};
  EXPECT_EQ(transfer(kIms, remove_voice, std::nullopt, OnIdle::defer), N1N2Status::deferred);
  amf_.fail_paging(kIms.supi, smf_);
  EXPECT_EQ(core_.run_events(), 0U);  // nobody was paged

  // Paging for another message fails; the deferred one stays.
  EXPECT_EQ(transfer(kIms, n1(2, 0xCB), N2SetupRequest{}), N1N2Status::paging);
  amf_.fail_paging(kIms.supi, smf_);
  amf_.fail_paging(kIms.supi, smf_);
  EXPECT_TRUE(smf_.failed_calls.empty());
  core_.run_events();
  ASSERT_EQ(smf_.failed_calls.size(), 1U);
  EXPECT_EQ(smf_.failed_calls[0].ref, ref);
  EXPECT_EQ(smf_.failed_calls[0].failure, N1N2Failure::paging_no_response);

  smf_.update_calls.clear();
  const std::vector<FakeAmfN1N2::Delivery> delivered = amf_.connect_ue(kIms.supi, smf_);
  ASSERT_EQ(delivered.size(), 1U);
  EXPECT_EQ(delivered[0].n1, std::vector<Bytes>{remove_voice});
  EXPECT_FALSE(delivered[0].response);
  EXPECT_TRUE(smf_.update_calls.empty());
}

TEST_F(FakeSessionTest, MessagesOfAnEndedSessionAreDropped) {
  const SmContextRef ref = open(kIms, "ims");
  amf_.set_ue(kIms.supi, FakeAmfN1N2::Ue::idle);
  transfer(kIms, n1(2, 0xCB), N2SetupRequest{});
  smf_.release_session(ref, amf_);  // the AMF asks before it hears of the release
  const std::vector<FakeAmfN1N2::Delivery> delivered = amf_.connect_ue(kIms.supi, smf_);
  ASSERT_EQ(delivered.size(), 1U);
  EXPECT_TRUE(delivered[0].response->released);
  EXPECT_TRUE(delivered[0].n1.empty());
  EXPECT_DEATH(transfer(kIms, n1(2, 0xCB), std::nullopt), "attach");
}

TEST_F(FakeSessionTest, MisuseOfTheAmfAborts) {
  EXPECT_DEATH(transfer(kIms, Bytes{1}, std::nullopt), "attach");
  const SmContextRef ref = open(kIms, "ims");
  EXPECT_DEATH(transfer(kIms, std::nullopt, std::nullopt), "nothing to transfer");
  EXPECT_DEATH(transfer(kIms, std::nullopt, N2SetupRequest{}, OnIdle::defer), "only N1");
  EXPECT_DEATH(amf_.connect_ue(kIms.supi, smf_), "connected already");
  EXPECT_DEATH(amf_.sm_context_released(ref), "was not posted");
}

}  // namespace
}  // namespace gstack::core::fakes
