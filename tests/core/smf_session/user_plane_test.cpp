// Opening and closing the user plane: core-network.md 6.4 and 7.4, TS 23.502 V17.15.0 4.2.3, 4.2.6

#include <gtest/gtest.h>

#include <vector>

#include "tests/core/smf_session/support.h"

namespace gstack::core::smf::test {
namespace {

using Ue = FakeAmfN1N2::Ue;
using Verdict = fakes::FakeUserPlane::Verdict;
using enum UpChange;

const fakes::FakeUserPlane::Packet kInvite{kPcscf};

class UserPlaneTest : public SmfTest {
 protected:
  Verdict downlink(SmContextRef ref) { return upf_.downlink(session(ref).up_id, kInvite); }
  // An `ims` session with a voice flow that UE and gNB have accepted
  SmContextRef call() {
    const SmContextRef ref = open(kIms);
    EXPECT_TRUE(smf_.modify(ref, add_voice()));
    N2ModifyResponse response;
    response.accepted.push_back(2);
    report(ref, response);
    uplink(ref, modification_complete(2));
    run_events();
    EXPECT_EQ(session(ref).flows.size(), 2U);
    observer_.user_plane.clear();
    amf_.transfer_calls.clear();
    return ref;
  }
  void packet(SmContextRef ref) {
    downlink(ref);
    run_events();
  }
  // An `ims` session of a connected UE; the gNB has refused to open it for a packet.
  SmContextRef refused() {
    const SmContextRef ref = open(kIms);
    deactivate(ref);
    packet(ref);
    refuse(ref);
    amf_.transfer_calls.clear();
    return ref;
  }
  void refuse(SmContextRef ref) {
    EXPECT_EQ(tunnel(ref), TunnelState::opening);
    const SmResponse response = report(ref, N2SetupFailure{});
    EXPECT_FALSE(response.n1 || response.n2 || response.released);
    EXPECT_EQ(tunnel(ref), TunnelState::refused);
  }
  size_t transfers() const { return amf_.transfer_calls.size(); }
  static const N2SetupRequest& setup(const std::optional<N2SmRequest>& n2) {
    static const N2SetupRequest kNone;
    const auto* const request = n2 ? std::get_if<N2SetupRequest>(&*n2) : nullptr;
    EXPECT_NE(request, nullptr);
    return request != nullptr ? *request : kNone;
  }
};

TEST_F(UserPlaneTest, ClosingBuffersAndOpeningDeliversInOrder) {
  const SmContextRef ref = open(kIms);
  EXPECT_EQ(downlink(ref), Verdict::passed);
  const SmResponse response = deactivate(ref, AnReleaseCause::user_inactivity);
  EXPECT_FALSE(response.n1 || response.n2 || response.released);
  EXPECT_EQ(tunnel(ref), TunnelState::closed);
  EXPECT_EQ(rules(ref).dl.action, DlAction::buffer);

  const uint32_t teid = session(ref).cn.teid;
  const SmResponse offered = activate(ref);
  EXPECT_EQ(setup(offered.n2).ul.teid, teid);
  EXPECT_FALSE(offered.n1);
  EXPECT_EQ(downlink(ref), Verdict::buffered);
  EXPECT_EQ(downlink(ref), Verdict::buffered);
  accept_setup(ref, {5}, {}, kGnb2);
  ASSERT_EQ(upf_.delivered.size(), 3U);
  EXPECT_EQ(upf_.delivered[2].gnb.teid, kGnb2.teid);
  run_events();
  EXPECT_EQ(observer_.user_plane, (std::vector{opened, closed, opened}));
}

TEST_F(UserPlaneTest, DownlinkDataPagesAnIdleUe) {
  // core-network.md 6.4, "Boştaki UE'ye gelen arama"
  const SmContextRef ref = idle(kIms);
  EXPECT_EQ(downlink(ref), Verdict::buffered);
  run_events();
  ASSERT_EQ(amf_.transfer_calls.size(), 1U);
  EXPECT_EQ(amf_.transfer_calls[0].status, N1N2Status::paging);
  EXPECT_FALSE(last_transfer().n1);
  EXPECT_EQ(setup(last_transfer().n2).flows.size(), 1U);
  EXPECT_EQ(tunnel(ref), TunnelState::paging);
  downlink(ref);
  run_events();
  EXPECT_EQ(amf_.transfer_calls.size(), 1U);

  const auto deliveries = amf_.connect_ue(kSupi, smf_);
  ASSERT_EQ(deliveries.size(), 1U);
  setup(deliveries[0].response->n2);
  EXPECT_EQ(tunnel(ref), TunnelState::opening);
  accept_setup(ref, {5});
  EXPECT_EQ(upf_.delivered.size(), 2U);
}

TEST_F(UserPlaneTest, DownlinkDataForAConnectedUe) {
  const SmContextRef ref = open(kIms);
  deactivate(ref);
  downlink(ref);
  run_events();
  EXPECT_EQ(amf_.transfer_calls.at(0).status, N1N2Status::sent);
  EXPECT_EQ(tunnel(ref), TunnelState::opening);
  accept_setup(ref, {5});
  EXPECT_EQ(upf_.delivered.size(), 1U);
}

TEST_F(UserPlaneTest, AFailedPagingEmptiesTheBuffer) {
  const SmContextRef ref = idle(kIms);
  for (size_t round = 1; round <= 2; ++round) {
    downlink(ref);
    run_events();
    EXPECT_EQ(amf_.transfer_calls.size(), round);  // the next packet pages again
    amf_.fail_paging(kSupi, smf_);
    run_events();
    EXPECT_EQ(upf_.buffered(session(ref).up_id), 0U);
    EXPECT_EQ(tunnel(ref), TunnelState::closed);
    EXPECT_EQ(state(ref), SmState::active);
  }
}

TEST_F(UserPlaneTest, AnUnreachableUeEmptiesTheBufferToo) {
  const SmContextRef ref = idle(kIms);
  amf_.set_ue(kSupi, Ue::unreachable);
  downlink(ref);
  run_events();
  EXPECT_EQ(upf_.buffered(session(ref).up_id), 0U);
  EXPECT_EQ(tunnel(ref), TunnelState::closed);
}

TEST_F(UserPlaneTest, TheGnbRefusesToOpenItAgain) {
  // core-network.md 7.4: the session stays, unlike during the establishment.
  const SmContextRef ref = open(kIms);
  deactivate(ref);
  activate(ref);
  packet(ref);
  refuse(ref);
  EXPECT_EQ(state(ref), SmState::active);
  EXPECT_EQ(upf_.buffered(session(ref).up_id), 0U);
}

TEST_F(UserPlaneTest, DownlinkDataWaitsAfterARefusal) {
  // core-network.md 7.4: twice as long after each refusal, 32 s at most
  const SmContextRef ref = refused();
  size_t requests = 0;
  for (const int wait : {2, 4, 8, 16, 32, 32}) {
    packet(ref);
    pass_seconds(wait - 1);
    packet(ref);
    EXPECT_EQ(transfers(), requests) << wait;
    EXPECT_EQ(upf_.buffered(session(ref).up_id), 2U);
    pass_seconds(1);
    ASSERT_EQ(transfers(), ++requests) << wait;
    setup(last_transfer().n2);
    refuse(ref);
  }
  // The other answer without a tunnel counts the same.
  packet(ref);
  pass_seconds(32);
  EXPECT_EQ(release_cause(accept_setup(ref, {}).n2), std::pair(3, 4));
  packet(ref);
  pass_seconds(31);
  EXPECT_EQ(tunnel(ref), TunnelState::refused);
  pass_seconds(1);
  accept_setup(ref, {5});
  EXPECT_EQ(upf_.delivered.size(), 1U);
  // A success is a new start.
  deactivate(ref);
  packet(ref);
  refuse(ref);
  packet(ref);
  requests = transfers();
  pass_seconds(1);
  EXPECT_EQ(transfers(), requests);
  pass_seconds(1);
  EXPECT_EQ(transfers(), requests + 1);
}

TEST_F(UserPlaneTest, WithoutDataTheWaitEndsQuietly) {
  const SmContextRef ref = refused();
  pass_seconds(2);
  EXPECT_EQ(tunnel(ref), TunnelState::closed);
  EXPECT_EQ(transfers(), 0U);
  packet(ref);
  EXPECT_EQ(transfers(), 1U);  // at once
}

TEST_F(UserPlaneTest, OnlyDownlinkDataWaits) {
  const SmContextRef ref = refused();
  packet(ref);
  setup(activate(ref).n2);  // the UE asks
  EXPECT_EQ(timers_.next_expiry_ns(), INT64_MAX);
  refuse(ref);
  ASSERT_TRUE(smf_.modify(ref, add_voice()));  // a call
  EXPECT_EQ(setup(last_transfer().n2).flows.size(), 2U);
  accept_setup(ref, {5, 2});
  EXPECT_EQ(tunnel(ref), TunnelState::open);
  uplink(ref, modification_complete(2));
  EXPECT_EQ(timers_.next_expiry_ns(), INT64_MAX);
}

TEST_F(UserPlaneTest, TheConnectionEndsDuringTheWait) {
  const SmContextRef ref = refused();
  packet(ref);
  deactivate(ref);
  amf_.set_ue(kSupi, Ue::idle);
  run_events();
  EXPECT_EQ(transfers(), 0U);
  EXPECT_EQ(upf_.buffered(session(ref).up_id), 1U);
  pass_seconds(2);
  ASSERT_EQ(transfers(), 1U);
  EXPECT_EQ(amf_.transfer_calls[0].status, N1N2Status::paging);
}

TEST_F(UserPlaneTest, TheEndOfAWaitInTheQueueDoesNotEndTheNextOne) {
  const SmContextRef ref = refused();
  timers_.advance(now_ns_ += 2'000'000'000);  // the event waits
  activate(ref);
  refuse(ref);
  packet(ref);
  EXPECT_EQ(tunnel(ref), TunnelState::refused);
  EXPECT_EQ(transfers(), 0U);
  pass_seconds(4);
  EXPECT_EQ(transfers(), 1U);
}

TEST_F(UserPlaneTest, TheSessionEndsDuringTheWait) {
  const SmContextRef ref = refused();
  packet(ref);
  timers_.advance(now_ns_ += 2'000'000'000);
  uplink(ref, release_request(2));
  run_events();
  EXPECT_EQ(state(ref), SmState::inactive_pending);
  EXPECT_EQ(transfers(), 0U);
  EXPECT_TRUE(uplink(ref, release_complete(2)).released);
  expect_gone(ref, kIms);
}

TEST_F(UserPlaneTest, WithoutATimerNobodyWaits) {
  use_up_timers();
  const SmContextRef ref = refused();
  run_events();
  EXPECT_EQ(tunnel(ref), TunnelState::closed);
}

TEST_F(UserPlaneTest, ANewConnectionReplacesTheTunnel) {
  // Not every AMF closes first; packets must not go to the old tunnel.
  const SmContextRef ref = open(kIms);
  setup(activate(ref).n2);
  EXPECT_EQ(downlink(ref), Verdict::buffered);
  setup(activate(ref).n2);  // the first setup was lost with its connection
  accept_setup(ref, {5}, {}, kGnb2);
  EXPECT_EQ(upf_.delivered.back().gnb.teid, kGnb2.teid);
}

TEST_F(UserPlaneTest, TheConnectionEndsBeforeTheFirstSetupIsAnswered) {
  const SmContextRef ref = establishing(kIms);
  EXPECT_FALSE(deactivate(ref).released);
  EXPECT_EQ(state(ref), SmState::active);
  run_events();
  EXPECT_EQ(transfers(), 0U);
  // From now on a failure does not end the session.
  activate(ref);
  EXPECT_FALSE(report(ref, N2SetupFailure{}).released);
}

TEST_F(UserPlaneTest, TheConnectionEndsWhileDataWaitsForTheSetup) {
  // core-network.md 7.4. The UPF has reported the packet and does not do it again.
  for (const bool first_setup : {false, true}) {
    for (const bool reported : {true, false}) {
      const SmContextRef ref = first_setup ? establishing(kIms) : open(kIms);
      if (!first_setup) {
        deactivate(ref);
        activate(ref);
      }
      EXPECT_EQ(tunnel(ref), TunnelState::opening);
      downlink(ref);
      if (reported) {
        run_events();
      }
      amf_.transfer_calls.clear();
      upf_.delivered.clear();
      deactivate(ref, AnReleaseCause::other);
      amf_.set_ue(kSupi, Ue::idle);
      EXPECT_EQ(transfers(), 0U);  // not while the AMF is in the middle of its call
      run_events();
      ASSERT_EQ(transfers(), 1U);
      EXPECT_EQ(amf_.transfer_calls[0].status, N1N2Status::paging);
      setup(amf_.connect_ue(kSupi, smf_).at(0).response->n2);
      accept_setup(ref, {5});
      EXPECT_EQ(upf_.delivered.size(), 1U);
      // Nothing waits any more.
      deactivate(ref);
      run_events();
      EXPECT_EQ(transfers(), 1U);
      smf_.release_sm_context(ref, SmReleaseCause::replaced);
    }
  }
}

TEST_F(UserPlaneTest, TheUeIsNotCalledForAPacketThatIsGone) {
  const SmContextRef ref = open(kIms);
  deactivate(ref);
  activate(ref);
  packet(ref);
  deactivate(ref);
  activate(ref);  // the UE is back before the event
  accept_setup(ref, {5});
  run_events();
  EXPECT_EQ(transfers(), 0U);
  EXPECT_EQ(upf_.delivered.size(), 1U);
  deactivate(ref);
  packet(ref);
  deactivate(ref);
  smf_.release_sm_context(ref, SmReleaseCause::ue_deregistered);
  run_events();
  EXPECT_EQ(transfers(), 1U);
}

// ---- GBR flows: core-network.md 7.4 ----

TEST_F(UserPlaneTest, TheReasonDecidesOnGbrFlows) {
  using enum AnReleaseCause;
  for (const AnReleaseCause cause : {user_inactivity, redirection, new_nas_connection, other}) {
    const SmContextRef ref = call();
    observer_.lost.clear();
    deactivate(ref, cause);
    run_events();
    const bool keeps = cause != other;
    const UpChange change = keeps ? closed : closed_gbr_lost;
    EXPECT_EQ(observer_.user_plane, (std::vector{change}));
    EXPECT_EQ(observer_.lost,
              keeps ? std::vector<std::vector<Qfi>>{} : std::vector<std::vector<Qfi>>{{2}});
    const N2SetupRequest request = setup(activate(ref).n2);
    ASSERT_EQ(request.flows.size(), keeps ? 2U : 1U);
    EXPECT_EQ(request.flows[0].qfi, 5);
    if (keeps) {
      EXPECT_EQ(request.flows[1].qfi, 2);
      EXPECT_EQ(request.flows[1].gbr->gfbr.ul, 56'000U);
    }
    smf_.release_sm_context(ref, SmReleaseCause::replaced);
  }
}

TEST_F(UserPlaneTest, AFlowThatTheGnbDoesNotSetUpAgainIsLost) {
  const SmContextRef ref = call();
  deactivate(ref, AnReleaseCause::user_inactivity);
  activate(ref);
  accept_setup(ref, {5}, {2});
  run_events();
  EXPECT_EQ(observer_.lost, (std::vector<std::vector<Qfi>>{{2}}));
  EXPECT_EQ(session(ref).flows.size(), 1U);
  EXPECT_EQ(tunnel(ref), TunnelState::open);
}

TEST_F(UserPlaneTest, TheGnbReleasesTheFlow) {
  const SmContextRef ref = call();
  N2Notify notify;
  notify.released.push_back({2, {0, 22}});
  notify.released.push_back({9, {0, 22}});  // no flow of the session
  const SmResponse response = report(ref, notify);
  EXPECT_FALSE(response.n1 || response.n2 || response.released);
  run_events();
  EXPECT_EQ(observer_.lost, (std::vector<std::vector<Qfi>>{{2}}));
  EXPECT_EQ(session(ref).flows.size(), 1U);
  EXPECT_EQ(tunnel(ref), TunnelState::open);
  report(ref, notify);
  run_events();
  EXPECT_EQ(observer_.lost.size(), 1U);
}

TEST_F(UserPlaneTest, TheGnbReleasesTheDefaultFlow) {
  const SmContextRef ref = call();
  N2Notify notify;
  notify.released.push_back({5, {0, 22}});
  EXPECT_EQ(release_cause(report(ref, notify).n2), std::pair(3, 4));
  run_events();
  EXPECT_EQ(tunnel(ref), TunnelState::closed);  // it has worked: no wait
  EXPECT_EQ(observer_.lost, (std::vector<std::vector<Qfi>>{{2}}));
  EXPECT_EQ(observer_.user_plane, (std::vector{closed_gbr_lost}));
  EXPECT_EQ(downlink(ref), Verdict::buffered);
}

TEST_F(UserPlaneTest, TheGnbReleasesAllResources) {
  const SmContextRef ref = call();
  const GtpTunnel old = session(ref).cn;
  const SmResponse response = report(ref, N2NotifyReleased{{0, 22}});
  EXPECT_FALSE(response.n1 || response.n2 || response.released);
  EXPECT_EQ(state(ref), SmState::active);
  EXPECT_NE(session(ref).cn.teid, old.teid);
  EXPECT_EQ(rules(ref).dl.action, DlAction::buffer);
  run_events();
  EXPECT_EQ(observer_.lost, (std::vector<std::vector<Qfi>>{{2}}));
  EXPECT_EQ(observer_.user_plane, (std::vector{closed_gbr_lost}));
  // The next setup gives the new TEID to the gNB.
  downlink(ref);
  run_events();
  EXPECT_EQ(setup(last_transfer().n2).ul.teid, session(ref).cn.teid);
  EXPECT_EQ(setup(last_transfer().n2).flows.size(), 1U);
}

// ---- GTP-U Error Indication: TS 23.527 V17.6.0 5.3.2.1 ----

TEST_F(UserPlaneTest, AnUnknownTunnelIsReleasedAndOpenedAgain) {
  const SmContextRef ref = call();
  upf_.receive_error_indication(session(ref).up_id);
  run_events();
  EXPECT_EQ(rules(ref).dl.action, DlAction::buffer);  // step 4
  ASSERT_EQ(amf_.transfer_calls.size(), 1U);
  EXPECT_FALSE(last_transfer().n1);
  EXPECT_EQ(release_cause(last_transfer().n2), std::pair(1, 1));  // step 5; transport: unspecified
  downlink(ref);
  upf_.receive_error_indication(session(ref).up_id);  // of a packet that was on its way
  run_events();
  EXPECT_EQ(amf_.transfer_calls.size(), 1U);
  // Steps 7 and 8. The call goes on.
  const SmResponse response = report(ref, N2ReleaseResponse{});
  EXPECT_EQ(setup(response.n2).flows.size(), 2U);
  accept_setup(ref, {5, 2}, {}, kGnb2);
  ASSERT_EQ(upf_.delivered.size(), 1U);
  EXPECT_EQ(upf_.delivered[0].gnb.teid, kGnb2.teid);
  run_events();
  EXPECT_TRUE(observer_.lost.empty());
}

TEST_F(UserPlaneTest, AnUnknownTunnelOfAnIdleUe) {
  // Step 6: the AMF does not send the release; the UE is paged and the tunnel is set up again.
  const SmContextRef ref = open(kIms);
  amf_.set_ue(kSupi, Ue::idle);
  upf_.receive_error_indication(session(ref).up_id);
  run_events();
  EXPECT_EQ(tunnel(ref), TunnelState::paging);
  const auto deliveries = amf_.connect_ue(kSupi, smf_);
  setup(deliveries.at(0).response->n2);

  accept_setup(ref, {5});
  amf_.set_ue(kSupi, Ue::unreachable);
  upf_.receive_error_indication(session(ref).up_id);
  run_events();
  EXPECT_EQ(tunnel(ref), TunnelState::closed);
}

TEST_F(UserPlaneTest, ReleaseWhileTheTunnelIsReplaced) {
  const SmContextRef ref = open(kIms);
  upf_.receive_error_indication(session(ref).up_id);
  run_events();
  EXPECT_FALSE(uplink(ref, release_request(2)).n2);  // the gNB is releasing it already
  EXPECT_FALSE(uplink(ref, release_complete(2)).released);
  const SmResponse last = report(ref, N2ReleaseResponse{});
  EXPECT_TRUE(last.released);
  EXPECT_FALSE(last.n2);
}

// ---- Several parts in one update ----

TEST_F(UserPlaneTest, TheAnswerOfTheGnbCountsBeforeTheMessageOfTheUe) {
  const SmContextRef ref = establishing(kIms);
  const Bytes n1 = release_request(2);
  UpdateSmContext update;
  update.n1 = n1;
  update.n2 = N2SetupFailure{};
  update.up = UpAction::activate;
  const SmResponse response = smf_.update_sm_context(ref, update);
  EXPECT_TRUE(response.released);
  expect_message<nas::EstablishmentReject>(response.n1);
  EXPECT_FALSE(response.n2);
}

// ---- A user plane that refuses ----

TEST_F(UserPlaneTest, RulesThatTheUpfRefusesEndTheSession) {
  const SmContextRef ref = open(kIms);
  upf_.modify_faults.fail(Errc::no_resource);
  EXPECT_FALSE(deactivate(ref).released);  // the call itself is answered
  run_events();
  EXPECT_EQ(state(ref), SmState::inactive_pending);
  const auto command = expect_message<nas::ReleaseCommand>(last_transfer().n1);
  EXPECT_EQ(command.cause, nas::SmCause::network_failure);
  EXPECT_EQ(command.header.pti, 0);

  const SmContextRef other = open(kInternet);
  upf_.modify_faults.fail(Errc::no_resource);
  EXPECT_FALSE(smf_.update_rules(other, {}));
  EXPECT_EQ(state(other), SmState::active);
  run_events();
  EXPECT_EQ(state(other), SmState::inactive_pending);
}

TEST_F(UserPlaneTest, RulesOfTheOwnerOfTheFlows) {
  const SmContextRef ref = open(kIms);
  RuleUpdate update;
  update.put_qers = {{2, false, BitRates{56'000, 56'000}, std::nullopt, true, true}};
  update.put_pdrs = {{3, 10, Direction::ul, 2, {{0x0A2E0009}, 17, 50000, 0}, 2}};
  ASSERT_TRUE(smf_.update_rules(ref, update));
  EXPECT_EQ(upf_.uplink(session(ref).up_id, 2, {{0x0A2E0009}, 17, 50000}), Verdict::passed);
  EXPECT_EQ(rules(ref).dl.action, DlAction::forward);
}

TEST_F(UserPlaneTest, ReportsOfUnknownSessionsAreIgnored) {
  const SmContextRef ref = open(kIms);
  const UpSessionId id = session(ref).up_id;
  upf_.receive_error_indication(id);
  smf_.release_sm_context(ref, SmReleaseCause::ue_deregistered);
  run_events();
  core_.run_event([&] { smf_.on_downlink_data(id, 5); });
  EXPECT_TRUE(amf_.transfer_calls.empty());
}

}  // namespace
}  // namespace gstack::core::smf::test
