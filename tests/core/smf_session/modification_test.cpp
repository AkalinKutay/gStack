// Network-requested modification as the owner of the dynamic flows uses it: TS 24.501 V17.18.1
// 6.3.2, TS 23.502 V17.15.0 4.3.3.2, core-network.md 1.3

#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "tests/core/smf_session/support.h"

namespace gstack::core::smf::test {
namespace {

using Ue = FakeAmfN1N2::Ue;
using enum ModificationOutcome;

class ModificationTest : public SmfTest {
 protected:
  ModificationTest() : ref_(open(kIms)) { observer_.user_plane.clear(); }

  ModificationId modify(Modification modification = add_voice()) {
    const Result<ModificationId> id = smf_.modify(ref_, std::move(modification));
    EXPECT_TRUE(id) << (id ? "" : id.error().message);
    return id ? id.value() : ModificationId{};
  }
  Errc refused(Modification modification) {
    const Result<ModificationId> id = smf_.modify(ref_, std::move(modification));
    EXPECT_FALSE(id);
    return id ? Errc::internal : id.error().code;
  }
  SmResponse modified(std::initializer_list<Qfi> accepted, std::initializer_list<Qfi> failed = {}) {
    N2ModifyResponse response;
    for (const Qfi qfi : accepted) {
      response.accepted.push_back(qfi);
    }
    for (const Qfi qfi : failed) {
      response.failed.push_back({qfi, {0, 22}});
    }
    return report(ref_, response);
  }
  // The outcomes since the last call
  std::vector<ModificationOutcome> outcomes() {
    run_events();
    std::vector<ModificationOutcome> out;
    for (const auto& finished : observer_.finished) {
      out.push_back(finished.outcome);
    }
    observer_.finished.clear();
    return out;
  }
  std::vector<Qfi> flows() const {
    std::vector<Qfi> out;
    for (const QosFlow& flow : session(ref_).flows) {
      out.push_back(flow.qfi);
    }
    return out;
  }
  static Modification new_pcscf() {
    Modification out;
    out.pco = from_hex("80 000c 04 0a2e0001");
    return out;
  }
  const N2SetupRequest& offered(const SmResponse& response) {
    EXPECT_TRUE(response.n2);
    return std::get<N2SetupRequest>(response.n2.value());
  }

  // A call: UE and gNB have the flow.
  void call() {
    modify();
    modified({2});
    uplink(ref_, modification_complete(2));
    EXPECT_EQ(outcomes(), Outcomes{completed});
    EXPECT_EQ(flows(), (Flows{5, 2}));
    observer_.answered.clear();
  }
  // The rules and flows of the last command: "-2" removes, "+2" creates.
  std::string operations() const {
    const auto command = expect_message<nas::ModificationCommand>(last_transfer().n1);
    std::string out;
    nas::QosRuleReader rule_list(command.authorized_qos_rules.value_or(nas::Octets{}),
                                 Direction::dl);
    for (nas::QosRule rule; rule_list.next(rule) == nas::QosParse::ok;) {
      out += rule.operation == nas::QosRuleOperation::remove ? '-' : '+';
      out += std::to_string(rule.id);
    }
    out += " ";
    nas::QosFlowReader flow_list(command.authorized_qos_flow_descriptions.value_or(nas::Octets{}),
                                 Direction::dl);
    for (nas::QosFlowDescription flow; flow_list.next(flow) == nas::QosParse::ok;) {
      out += flow.operation == nas::QosFlowOperation::remove ? '-' : '+';
      out += std::to_string(flow.qfi);
    }
    return out;
  }
  // The identifiers and outcomes since the last call
  std::vector<std::pair<uint32_t, ModificationOutcome>> ended() {
    run_events();
    std::vector<std::pair<uint32_t, ModificationOutcome>> out;
    for (const auto& finished : observer_.finished) {
      out.emplace_back(finished.id.value, finished.outcome);
    }
    observer_.finished.clear();
    return out;
  }

  const SmContextRef ref_;
  using Ended = std::vector<std::pair<uint32_t, ModificationOutcome>>;
  using Outcomes = std::vector<ModificationOutcome>;
  using Flows = std::vector<Qfi>;
};

TEST_F(ModificationTest, CommandByteByByte) {
  modify();
  // TS 24.501 V17.18.1 table 8.3.9.1.1, 9.11.4.13, 9.11.4.12
  EXPECT_EQ(to_hex(*last_transfer().n1),
            to_hex(from_hex("2e 02 00 cb"
                            // Create rule 2, one uplink filter: remote address and mask, UDP,
                            // remote port 50000; precedence 10, QFI 2
                            "7a 00 16  02 00 13 21  21 0e 10 0a2e0009 ffffffff 30 11 50 c350  0a 02"
                            // Create flow 2: 5QI 1, four rates of 56 kbit/s
                            "79 00 1a  02 20 45  01 01 01  02 03 010038  03 03 010038"
                            "04 03 010038  05 03 010038")));
  const auto& n2 = std::get<N2ModifyRequest>(*last_transfer().n2);
  ASSERT_EQ(n2.add_or_modify.size(), 1U);
  EXPECT_EQ(n2.add_or_modify[0].qfi, 2);
  EXPECT_EQ(n2.add_or_modify[0].gbr->gfbr.dl, 56'000U);
  EXPECT_TRUE(n2.release.empty());
  EXPECT_FALSE(n2.session_ambr);
}

TEST_F(ModificationTest, UeAndGnbAccept) {
  const ModificationId id = modify();
  EXPECT_EQ(state(ref_), SmState::modification_pending);
  modified({2});
  run_events();
  ASSERT_EQ(observer_.answered.size(), 1U);
  EXPECT_EQ(observer_.answered[0].id, id);
  EXPECT_EQ(observer_.answered[0].accepted, Flows{2});
  EXPECT_TRUE(observer_.finished.empty());
  EXPECT_EQ(flows(), Flows{5});  // not before the UE has it
  uplink(ref_, modification_complete(2));
  EXPECT_EQ(state(ref_), SmState::active);
  run_events();
  EXPECT_EQ(observer_.finished.at(0).id, id);
  EXPECT_EQ(outcomes(), Outcomes{completed});
  EXPECT_EQ(flows(), (Flows{5, 2}));
  pass_seconds(100);
  EXPECT_EQ(amf_.transfer_calls.size(), 1U);

  modify(add_voice(80'000));               // the same flow with another rate
  uplink(ref_, modification_complete(2));  // the UE is first
  EXPECT_EQ(state(ref_), SmState::modification_pending);
  modified({2});
  EXPECT_EQ(outcomes(), Outcomes{completed});
  EXPECT_EQ(flows(), (Flows{5, 2}));
  EXPECT_EQ(session(ref_).flows[1].gbr->gfbr.ul, 80'000U);

  modify(remove_voice());
  EXPECT_EQ(std::get<N2ModifyRequest>(*last_transfer().n2).release.size(), 1U);
  modified({});  // only releases: nothing to accept
  uplink(ref_, modification_complete(2));
  EXPECT_EQ(outcomes(), Outcomes{completed});
  EXPECT_EQ(flows(), Flows{5});
}

TEST_F(ModificationTest, ANewTunnelInTheAnswer) {
  modify();
  N2ModifyResponse response;
  response.dl = kGnb2;
  response.accepted.push_back(2);
  report(ref_, response);
  EXPECT_EQ(rules(ref_).dl.gnb.teid, kGnb2.teid);
  EXPECT_EQ(rules(ref_).dl.action, DlAction::forward);
}

TEST_F(ModificationTest, TheUeRefuses) {
  // 6.3.2.4
  modify();
  modified({2});
  const SmResponse response = uplink(ref_, command_reject(2));
  EXPECT_FALSE(response.n1 || response.n2 || response.released);
  EXPECT_EQ(state(ref_), SmState::active);
  EXPECT_EQ(outcomes(), Outcomes{refused_by_ue});
  EXPECT_EQ(flows(), Flows{5});
  // The owner takes the flow away from the gNB again, without a message to the UE.
  Modification undo;
  undo.release.push_back({2, {2, 0}});
  modify(undo);
  EXPECT_FALSE(last_transfer().n1);
  modified({});
  EXPECT_EQ(outcomes(), Outcomes{completed});
  EXPECT_EQ(state(ref_), SmState::active);
}

TEST_F(ModificationTest, TheGnbRefuses) {
  // 6.3.2.5 e, TS 38.413 V17.15.0 8.2.3.2: the UE has not got the command.
  modify();
  modified({}, {2});
  EXPECT_EQ(state(ref_), SmState::active);
  EXPECT_EQ(outcomes(), Outcomes{refused_by_gnb});
  modify();
  report(ref_, N2ModifyFailure{});
  EXPECT_EQ(outcomes(), Outcomes{refused_by_gnb});
  EXPECT_EQ(flows(), Flows{5});
  EXPECT_TRUE(observer_.answered.empty());
  pass_seconds(100);
  EXPECT_EQ(amf_.transfer_calls.size(), 2U);
}

TEST_F(ModificationTest, AFlowThatTheGnbHasReleasedIsGone) {
  // core-network.md 7.4: whatever the UE answers
  for (const bool ue_refuses : {true, false}) {
    call();
    modify(remove_voice());
    EXPECT_EQ(flows(), (Flows{5, 2}));  // not before the gNB has done it
    modified({});
    EXPECT_EQ(state(ref_), SmState::modification_pending);
    EXPECT_EQ(flows(), Flows{5});
    if (ue_refuses) {
      uplink(ref_, command_reject(2));
      EXPECT_EQ(outcomes(), Outcomes{refused_by_ue});
    } else {
      pass_seconds(79);
      EXPECT_TRUE(outcomes().empty());
      pass_seconds(1);
      EXPECT_EQ(outcomes(), Outcomes{timeout});
    }
    EXPECT_EQ(state(ref_), SmState::active);
    EXPECT_EQ(flows(), Flows{5});
    EXPECT_EQ(offered(activate(ref_)).flows.size(), 1U);
    accept_setup(ref_, {5});
  }
}

TEST_F(ModificationTest, AFlowThatTheGnbKeepsStays) {
  call();
  modify(remove_voice());
  report(ref_, N2ModifyFailure{});
  EXPECT_EQ(outcomes(), Outcomes{refused_by_gnb});
  EXPECT_EQ(flows(), (Flows{5, 2}));
}

TEST_F(ModificationTest, ALateAnswerOfTheGnbIsNotThatOfTheNextCommand) {
  // Each round ends a modification before the gNB has answered it.
  for (const bool delivered : {true, false}) {
    for (const bool accepts : {true, false}) {
      modify();
      if (delivered) {
        uplink(ref_, command_reject(2));
        EXPECT_EQ(outcomes(), Outcomes{refused_by_ue});
      } else {
        amf_.fail_nas_delivery(kIms, smf_);
        EXPECT_EQ(outcomes(), Outcomes{not_delivered});
      }
      modify(add_voice(80'000));
      if (accepts) {
        modified({2});
      } else {
        report(ref_, N2ModifyFailure{});
      }
      uplink(ref_, modification_complete(2));
      run_events();
      EXPECT_TRUE(observer_.answered.empty());
      EXPECT_EQ(state(ref_), SmState::modification_pending);
      modified({}, {2});
      EXPECT_EQ(outcomes(), Outcomes{refused_by_gnb});
    }
  }
}

TEST_F(ModificationTest, ALateAnswerStillReleasesTheFlow) {
  call();
  modify(remove_voice());
  uplink(ref_, command_reject(2));
  EXPECT_EQ(outcomes(), Outcomes{refused_by_ue});
  EXPECT_EQ(flows(), (Flows{5, 2}));
  modify(new_pcscf());
  N2ModifyResponse response;
  response.dl = kGnb2;
  report(ref_, response);
  EXPECT_EQ(flows(), Flows{5});
  EXPECT_EQ(rules(ref_).dl.gnb.teid, kGnb2.teid);
  EXPECT_EQ(state(ref_), SmState::modification_pending);
}

TEST_F(ModificationTest, NoLateAnswerAfterTheTunnelHasEnded) {
  modify();
  uplink(ref_, command_reject(2));
  deactivate(ref_);
  activate(ref_);
  accept_setup(ref_, {5});
  EXPECT_EQ(outcomes(), Outcomes{refused_by_ue});
  call();
  // Nor from a gNB that has not answered for 80 s.
  modify(add_voice(80'000));
  pass_seconds(80);
  EXPECT_EQ(outcomes(), Outcomes{timeout});
  call();
}

TEST_F(ModificationTest, TheGnbAcceptsAPart) {
  Modification two = add_voice();
  QosFlow video = voice_flow();
  video.qfi = 3;
  video.five_qi = 2;
  two.add_or_modify.push_back(video);
  modify(two);
  modified({2}, {3, 9});  // 9 was not asked for
  uplink(ref_, modification_complete(2));
  EXPECT_EQ(outcomes(), Outcomes{completed});
  EXPECT_EQ(observer_.answered.at(0).accepted, Flows{2});
  EXPECT_EQ(observer_.answered.at(0).failed, Flows{3});
  EXPECT_EQ(flows(), (Flows{5, 2}));
}

TEST_F(ModificationTest, T3591RepeatsTheCommandFourTimes) {
  // 6.3.2.5 a; NGAP is reliable, so the gNB is not asked again.
  modify();
  const std::optional<Bytes> command = last_transfer().n1;
  modified({2});
  for (size_t repetition = 1; repetition <= 4; ++repetition) {
    pass_seconds(15);
    EXPECT_EQ(amf_.transfer_calls.size(), repetition);
    pass_seconds(1);
    ASSERT_EQ(amf_.transfer_calls.size(), repetition + 1);
    EXPECT_EQ(last_transfer().n1, command);
    EXPECT_FALSE(last_transfer().n2);
  }
  EXPECT_TRUE(outcomes().empty());
  pass_seconds(16);
  EXPECT_EQ(amf_.transfer_calls.size(), 5U);
  EXPECT_EQ(outcomes(), Outcomes{timeout});
  EXPECT_EQ(state(ref_), SmState::active);
  EXPECT_EQ(flows(), Flows{5});  // the previous configuration
  EXPECT_EQ(to_hex(uplink(ref_, modification_complete(2)).n1.value()), "2e0200d62f");  // #47
}

TEST_F(ModificationTest, AnExpiryInTheQueueDoesNotCountForTheNextCommand) {
  modify();
  modified({2});
  timers_.advance(17'000'000'000);  // the event waits
  uplink(ref_, modification_complete(2));
  modify(add_voice(80'000));
  EXPECT_EQ(outcomes(), Outcomes{completed});
  EXPECT_EQ(state(ref_), SmState::modification_pending);
  EXPECT_EQ(amf_.transfer_calls.size(), 2U);  // no repetition
}

// ---- Collisions ----

TEST_F(ModificationTest, TheUeReleasesTheSessionMeanwhile) {
  // 6.3.2.5 c
  modify();
  const SmResponse response = uplink(ref_, release_request(2));
  EXPECT_EQ(expect_message<nas::ReleaseCommand>(response.n1).header.pti, kPti);
  modified({2});  // too late
  uplink(ref_, modification_complete(2, 0));
  EXPECT_EQ(state(ref_), SmState::inactive_pending);
  pass_seconds(17);
  expect_message<nas::ReleaseCommand>(last_transfer().n1);  // T3592, not T3591
  EXPECT_TRUE(outcomes().empty());                          // on_session_released() says it
  EXPECT_EQ(observer_.released.size(), 1U);
  EXPECT_EQ(refused(add_voice()), Errc::invalid_state);
}

TEST_F(ModificationTest, TheUeAsksForAModificationMeanwhile) {
  // 6.3.2.5 d
  modify();
  EXPECT_FALSE(uplink(ref_, modification_request(2)).n1);
  modified({2});
  uplink(ref_, modification_complete(2));
  EXPECT_EQ(outcomes(), Outcomes{completed});
}

TEST_F(ModificationTest, TheRefusalOfARequestNamesItsErrors) {
  // 6.4.2.4.1: #84 for an error in an operation, #45 for one in a packet filter. By hand from
  // tables 8.3.7.1.1, 9.11.4.13.1 and 9.11.4.12.1.
  const std::string good_rule = "00 0006 21 30 01 01 0a 00";   // create, one filter: match-all
  const std::string bad_filter = "00 0006 21 30 01 ee 0a 00";  // reserved component type
  const std::string bad_rule = "00 0001 e0";                   // reserved operation
  const std::string good_flow = "00 20 41 01 01 01";           // create, 5QI 1
  const std::string bad_flow = "00 20 40";                     // create without a parameter
  const auto cause = [&](const std::string& rules, const std::string& flows) {
    const auto element = [](const char* iei, const std::string& contents) {
      if (contents.empty()) {
        return Bytes{};
      }
      Bytes out = from_hex(iei);
      const Bytes value = from_hex(contents);
      out.push_back(0);
      out.push_back(static_cast<uint8_t>(value.size()));
      out.insert(out.end(), value.begin(), value.end());
      return out;
    };
    Bytes request = modification_request(2);
    for (const Bytes& part : {element("7a", rules), element("79", flows)}) {
      request.insert(request.end(), part.begin(), part.end());
    }
    const SmResponse response = uplink(ref_, request);
    EXPECT_EQ(state(ref_), SmState::active);
    return expect_message<nas::ModificationReject>(response.n1).cause;
  };
  using enum nas::SmCause;
  EXPECT_EQ(cause("", ""), service_option_not_supported);
  EXPECT_EQ(cause(good_rule, good_flow), service_option_not_supported);
  EXPECT_EQ(cause(bad_filter, ""), syntactical_error_in_packet_filter);
  EXPECT_EQ(cause(good_rule + bad_filter, good_flow), syntactical_error_in_packet_filter);
  EXPECT_EQ(cause(bad_rule, ""), syntactical_error_in_qos_operation);
  EXPECT_EQ(cause("", bad_flow), syntactical_error_in_qos_operation);
  EXPECT_EQ(cause(bad_filter + bad_rule, ""), syntactical_error_in_qos_operation);
  EXPECT_EQ(cause(bad_filter, bad_flow), syntactical_error_in_qos_operation);
}

TEST_F(ModificationTest, TheUeComesBackWithANewConnection) {
  // 6.3.2.5 g: the tunnel is set up with the flows before the modification, also if the gNB has
  // accepted the new one already.
  modify();
  modified({2});
  EXPECT_EQ(offered(activate(ref_)).flows.size(), 1U);
  EXPECT_EQ(state(ref_), SmState::active);
  EXPECT_EQ(outcomes(), Outcomes{interrupted});
  EXPECT_TRUE(observer_.user_plane.empty());
  EXPECT_EQ(refused(add_voice()), Errc::invalid_state);  // the gNB is busy with the setup
  accept_setup(ref_, {5});
  run_events();
  EXPECT_EQ(observer_.user_plane, std::vector{UpChange::opened});
  modify();  // from the start
  modified({2});
  uplink(ref_, modification_complete(2));
  EXPECT_EQ(outcomes(), Outcomes{completed});
}

TEST_F(ModificationTest, TheConnectionEndsMeanwhile) {
  modify();
  deactivate(ref_, AnReleaseCause::user_inactivity);
  EXPECT_EQ(outcomes(), Outcomes{interrupted});
  EXPECT_EQ(observer_.user_plane, std::vector{UpChange::closed});
  EXPECT_EQ(state(ref_), SmState::active);
}

TEST_F(ModificationTest, TheTunnelEndsMeanwhile) {
  // Only what the gNB takes part in is interrupted.
  for (const bool error_indication : {false, true}) {
    const auto end_tunnel = [&] {
      if (error_indication) {
        upf_.receive_error_indication(session(ref_).up_id);
        run_events();
        report(ref_, N2ReleaseResponse{});
      } else {
        report(ref_, N2NotifyReleased{});
        activate(ref_);
      }
    };
    modify();
    end_tunnel();
    EXPECT_EQ(outcomes(), Outcomes{interrupted});
    accept_setup(ref_, {5});
    modify(new_pcscf());
    if (error_indication) {
      end_tunnel();
    } else {
      report(ref_, N2NotifyReleased{});
    }
    EXPECT_TRUE(outcomes().empty());
    uplink(ref_, modification_complete(2));
    EXPECT_EQ(outcomes(), Outcomes{completed});
    activate(ref_);
    accept_setup(ref_, {5});
  }
}

TEST_F(ModificationTest, TheGnbReleasesTheDefaultFlowMeanwhile) {
  modify();
  N2Notify notify;
  notify.released.push_back({5, {0, 22}});
  EXPECT_TRUE(report(ref_, notify).n2);
  EXPECT_EQ(outcomes(), Outcomes{interrupted});
  EXPECT_EQ(observer_.user_plane, std::vector{UpChange::closed_gbr_lost});
}

TEST_F(ModificationTest, TheGnbReleasesTheNewFlowMeanwhile) {
  modify();
  modified({2});
  N2Notify notify;
  notify.released.push_back({2, {0, 22}});
  report(ref_, notify);
  uplink(ref_, modification_complete(2));
  EXPECT_EQ(outcomes(), Outcomes{completed});
  EXPECT_EQ(observer_.lost, std::vector<Flows>{Flows{2}});
  EXPECT_EQ(flows(), Flows{5});
}

TEST_F(ModificationTest, TheGnbReleasesTheNewFlowAndThenTheTunnel) {
  // Before its answer, which will not come any more
  modify();
  N2Notify notify;
  notify.released.push_back({2, {0, 22}});
  report(ref_, notify);
  EXPECT_EQ(state(ref_), SmState::modification_pending);
  report(ref_, N2NotifyReleased{});
  EXPECT_EQ(state(ref_), SmState::active);
  EXPECT_EQ(outcomes(), Outcomes{interrupted});
}

TEST_F(ModificationTest, OneAtATime) {
  modify();
  EXPECT_EQ(refused(add_voice(80'000)), Errc::invalid_state);
  EXPECT_EQ(refused(new_pcscf()), Errc::invalid_state);
}

TEST_F(ModificationTest, TheUeRefusesWithAStatus) {
  // 6.5.3
  for (const nas::SmCause cause :
       {nas::SmCause::pti_mismatch, nas::SmCause::invalid_pti,
        nas::SmCause::invalid_mandatory_information, nas::SmCause::message_type_not_implemented}) {
    modify(new_pcscf());
    uplink(ref_, status(cause, 0, 2));
    EXPECT_EQ(outcomes(), Outcomes{refused_by_ue});
  }
}

TEST_F(ModificationTest, TheMessageDoesNotReachTheUe) {
  modify();
  amf_.fail_nas_delivery(kIms, smf_);
  EXPECT_EQ(outcomes(), Outcomes{not_delivered});
  EXPECT_EQ(state(ref_), SmState::active);
  EXPECT_EQ(tunnel(ref_), TunnelState::open);
}

TEST_F(ModificationTest, TheUeIsIdleAndTheSmfDoesNotKnowIt) {
  // The AMF keeps only the command; the flow then goes with the setup.
  amf_.set_ue(kSupi, Ue::idle);
  modify();
  EXPECT_TRUE(std::holds_alternative<N2ModifyRequest>(*last_transfer().n2));
  const auto deliveries = amf_.connect_ue(kSupi, smf_);
  EXPECT_EQ(offered(deliveries.at(0).response.value()).flows.size(), 2U);
  accept_setup(ref_, {5, 2});
  uplink(ref_, modification_complete(2));
  EXPECT_EQ(outcomes(), Outcomes{completed});
  EXPECT_EQ(flows(), (Flows{5, 2}));
}

TEST_F(ModificationTest, TheUeIsIdleWhenItsFlowIsReleased) {
  // The new gNB context does not have it, so nobody has to release it.
  call();
  amf_.set_ue(kSupi, Ue::idle);
  modify(remove_voice());
  const auto deliveries = amf_.connect_ue(kSupi, smf_);
  EXPECT_EQ(offered(deliveries.at(0).response.value()).flows.size(), 1U);
  EXPECT_EQ(flows(), Flows{5});
  accept_setup(ref_, {5});
  uplink(ref_, modification_complete(2));
  EXPECT_EQ(outcomes(), Outcomes{completed});

  call();
  amf_.set_ue(kSupi, Ue::idle);
  modify(remove_voice(OnIdle::defer));
  EXPECT_EQ(state(ref_), SmState::active);
  EXPECT_EQ(flows(), Flows{5});
  // Neither the gNB of the UE that cannot be reached
  amf_.set_ue(kSupi, Ue::unreachable);
  modify();
  EXPECT_EQ(outcomes(), Outcomes{not_delivered});
  amf_.set_ue(kSupi, Ue::connected);
  modify();
  modified({2});
  uplink(ref_, modification_complete(2));
  EXPECT_EQ(outcomes(), (Outcomes{completed, completed}));
}

// ---- Without a tunnel ----

class IdleModificationTest : public ModificationTest {
 protected:
  IdleModificationTest() {
    deactivate(ref_, AnReleaseCause::user_inactivity);
    amf_.set_ue(kSupi, Ue::idle);
    run_events();
    observer_.user_plane.clear();
  }
};

TEST_F(IdleModificationTest, ANewFlowPagesTheUe) {
  // core-network.md 1.3: the flow is in the list of the setup, not in a modify request.
  modify();
  EXPECT_EQ(amf_.transfer_calls.at(0).status, N1N2Status::paging);
  EXPECT_EQ(std::get<N2SetupRequest>(*last_transfer().n2).flows.size(), 2U);
  EXPECT_EQ(tunnel(ref_), TunnelState::paging);

  const auto deliveries = amf_.connect_ue(kSupi, smf_);
  ASSERT_EQ(deliveries.size(), 1U);
  EXPECT_EQ(deliveries[0].n1.size(), 1U);  // the command goes with the setup
  EXPECT_EQ(offered(*deliveries[0].response).flows.size(), 2U);
  EXPECT_EQ(state(ref_), SmState::modification_pending);
  accept_setup(ref_, {5, 2});
  uplink(ref_, modification_complete(2));
  EXPECT_EQ(outcomes(), Outcomes{completed});
  EXPECT_EQ(observer_.answered.at(0).accepted, Flows{2});
  EXPECT_EQ(flows(), (Flows{5, 2}));
  EXPECT_TRUE(observer_.lost.empty());
}

TEST_F(IdleModificationTest, ThePagedUeComesBackTwice) {
  modify();
  amf_.connect_ue(kSupi, smf_);
  EXPECT_EQ(offered(activate(ref_)).flows.size(), 1U);  // now the command is lost
  EXPECT_EQ(outcomes(), Outcomes{interrupted});
}

TEST_F(IdleModificationTest, TheUeDoesNotAnswerThePaging) {
  modify();
  amf_.fail_paging(kSupi, smf_);
  EXPECT_EQ(outcomes(), Outcomes{not_delivered});
  EXPECT_EQ(observer_.user_plane, std::vector{UpChange::closed});
  EXPECT_EQ(state(ref_), SmState::active);
}

TEST_F(IdleModificationTest, TheUeCannotBePaged) {
  amf_.set_ue(kSupi, Ue::unreachable);
  modify();
  EXPECT_TRUE(observer_.finished.empty());  // not before modify() has returned
  EXPECT_EQ(outcomes(), Outcomes{not_delivered});
}

TEST_F(IdleModificationTest, TheGnbRefusesTheFlowInTheSetup) {
  // The UE gets the command, because the session is set up.
  modify();
  amf_.connect_ue(kSupi, smf_);
  accept_setup(ref_, {5}, {2});
  uplink(ref_, modification_complete(2));
  EXPECT_EQ(outcomes(), Outcomes{completed});
  EXPECT_TRUE(observer_.answered.at(0).accepted.empty());
  EXPECT_EQ(observer_.answered.at(0).failed, Flows{2});
  EXPECT_EQ(flows(), Flows{5});
  EXPECT_TRUE(observer_.lost.empty());
}

TEST_F(IdleModificationTest, TheGnbRefusesTheSetup) {
  modify();
  amf_.connect_ue(kSupi, smf_);
  report(ref_, N2SetupFailure{});
  EXPECT_EQ(outcomes(), Outcomes{refused_by_gnb});
  EXPECT_EQ(observer_.user_plane, std::vector{UpChange::closed_gbr_lost});
}

TEST_F(IdleModificationTest, TheSetupIsUnusable) {
  modify();
  amf_.connect_ue(kSupi, smf_);
  EXPECT_TRUE(std::holds_alternative<N2ReleaseCommand>(accept_setup(ref_, {2}).n2.value()));
  EXPECT_EQ(outcomes(), Outcomes{interrupted});
}

TEST_F(IdleModificationTest, AMessageAloneDoesNotOpenTheTunnel) {
  // TS 23.502 V17.15.0 4.2.3.3 step 3a, note 1
  modify(new_pcscf());
  EXPECT_FALSE(last_transfer().n2);
  EXPECT_EQ(to_hex(*last_transfer().n1), "2e0200cb7b000880000c040a2e0001");
  const auto deliveries = amf_.connect_ue(kSupi, smf_);
  EXPECT_FALSE(deliveries.at(0).response);
  // The UE opens it itself; the command is on its way, so nothing is interrupted.
  EXPECT_EQ(offered(activate(ref_)).flows.size(), 1U);
  accept_setup(ref_, {5});
  uplink(ref_, modification_complete(2));
  EXPECT_EQ(outcomes(), Outcomes{completed});
}

TEST_F(IdleModificationTest, AFlowThatTheGnbDoesNotHaveEndsAtOnce) {
  Modification silent;
  silent.release.push_back({2, {2, 0}});
  modify(silent);
  EXPECT_TRUE(amf_.transfer_calls.empty());
  EXPECT_EQ(outcomes(), Outcomes{completed});
}

// ---- Commands that wait for the UE: core-network.md 7.4 and 8.2 ----

TEST_F(IdleModificationTest, ADeferredCommandBlocksNothing) {
  const ModificationId first = modify(remove_voice(OnIdle::defer));
  EXPECT_EQ(last_transfer().on_idle, OnIdle::defer);
  EXPECT_FALSE(last_transfer().n2);
  EXPECT_EQ(amf_.transfer_calls.back().status, N1N2Status::deferred);
  EXPECT_EQ(state(ref_), SmState::active);
  pass_seconds(100);  // no T3591
  EXPECT_EQ(amf_.transfer_calls.size(), 1U);

  // A new call pages the UE. It gets both commands, in order.
  const ModificationId second = modify(add_voice());
  EXPECT_EQ(operations(), "+2 +2");  // replaces what the UE has, 6.3.2.4 a 7 and 12
  const auto deliveries = amf_.connect_ue(kSupi, smf_);
  EXPECT_EQ(deliveries.at(0).n1.size(), 2U);
  accept_setup(ref_, {5, 2});
  uplink(ref_, modification_complete(2));
  EXPECT_EQ(state(ref_), SmState::modification_pending);
  uplink(ref_, modification_complete(2));
  EXPECT_EQ(state(ref_), SmState::active);
  run_events();
  ASSERT_EQ(observer_.finished.size(), 2U);
  EXPECT_EQ(observer_.finished[0].id, first);
  EXPECT_EQ(observer_.finished[1].id, second);
  EXPECT_EQ(outcomes(), (Outcomes{completed, completed}));
}

TEST_F(IdleModificationTest, ADeferredCommandIsRefused) {
  modify(remove_voice(OnIdle::defer));
  EXPECT_FALSE(uplink(ref_, command_reject(2)).n1);
  EXPECT_EQ(outcomes(), Outcomes{refused_by_ue});
  EXPECT_EQ(to_hex(uplink(ref_, command_reject(2)).n1.value()), "2e0200d62f");  // only one
}

// The UE gets the removal of an old call, but its answer is lost.
class LostAnswerTest : public IdleModificationTest {
 protected:
  LostAnswerTest() : removal_(modify(remove_voice(OnIdle::defer)).value) {
    EXPECT_EQ(amf_.connect_ue(kSupi, smf_).at(0).n1.size(), 1U);
  }
  void open_tunnel() {
    activate(ref_);
    accept_setup(ref_, {5});
  }
  void go_idle() {
    deactivate(ref_, AnReleaseCause::user_inactivity);
    amf_.set_ue(kSupi, Ue::idle);
  }
  uint32_t add_call() { return modify(add_voice(56'000, 3)).value; }

  const uint32_t removal_;
};

TEST_F(LostAnswerTest, TheNextCommandRepeatsTheRemoval) {
  open_tunnel();
  const uint32_t voice = add_call();
  EXPECT_EQ(amf_.transfer_calls.back().status, N1N2Status::sent);
  EXPECT_EQ(operations(), "-2+3 -2+3");
  modified({3});
  EXPECT_TRUE(ended().empty());
  uplink(ref_, modification_complete(2));  // one answer for both
  EXPECT_EQ(state(ref_), SmState::active);
  EXPECT_EQ(ended(), (Ended{{removal_, completed}, {voice, completed}}));
  EXPECT_EQ(to_hex(uplink(ref_, modification_complete(2)).n1.value()), "2e0200d62f");

  modify(new_pcscf());
  EXPECT_EQ(operations(), " ");
}

TEST_F(LostAnswerTest, BothHaveTheSameOutcome) {
  open_tunnel();
  const uint32_t voice = add_call();
  uplink(ref_, command_reject(2));
  EXPECT_EQ(ended(), (Ended{{removal_, refused_by_ue}, {voice, refused_by_ue}}));
}

TEST_F(LostAnswerTest, ACommandForTheGnbAloneDoesNotCount) {
  open_tunnel();
  Modification silent;
  silent.release.push_back({2, {2, 0}});
  const uint32_t release = modify(silent).value;
  modified({});
  EXPECT_EQ(ended(), (Ended{{release, completed}}));
  uplink(ref_, modification_complete(2));  // late, but not lost
  EXPECT_EQ(ended(), (Ended{{removal_, completed}}));
}

TEST_F(LostAnswerTest, ThePagedUeAnswersOnce) {
  // The AMF has sent the removal on the last connection and does not have it any more.
  go_idle();
  const uint32_t voice = add_call();
  EXPECT_EQ(amf_.transfer_calls.back().status, N1N2Status::paging);
  EXPECT_EQ(operations(), "-2+3 -2+3");
  EXPECT_EQ(amf_.connect_ue(kSupi, smf_).at(0).n1.size(), 1U);
  accept_setup(ref_, {5, 3});
  uplink(ref_, modification_complete(2));
  EXPECT_EQ(state(ref_), SmState::active);
  EXPECT_EQ(ended(), (Ended{{removal_, completed}, {voice, completed}}));
}

TEST_F(LostAnswerTest, AnotherDeferredCommandRepeatsIt) {
  go_idle();
  Modification pcscf = new_pcscf();
  pcscf.on_idle = OnIdle::defer;
  const uint32_t second = modify(pcscf).value;
  EXPECT_EQ(operations(), "-2 -2");
  Modification last = add_voice(56'000, 3);
  const uint32_t voice = modify(last).value;
  EXPECT_EQ(operations(), "-2+3 -2+3");
  EXPECT_TRUE(expect_message<nas::ModificationCommand>(last_transfer().n1).pco);
  EXPECT_EQ(amf_.connect_ue(kSupi, smf_).at(0).n1.size(), 2U);
  accept_setup(ref_, {5, 3});
  uplink(ref_, modification_complete(2));
  EXPECT_EQ(ended(), (Ended{{removal_, completed}, {second, completed}}));
  EXPECT_EQ(state(ref_), SmState::modification_pending);
  uplink(ref_, modification_complete(2));
  EXPECT_EQ(ended(), (Ended{{voice, completed}}));
}

TEST_F(IdleModificationTest, ARepeatedCommandAlsoEndsTheDeferredOne) {
  const uint32_t removal = modify(remove_voice(OnIdle::defer)).value;
  const uint32_t voice = modify(add_voice()).value;
  amf_.connect_ue(kSupi, smf_);
  accept_setup(ref_, {5, 2});  // the UE has got both, but does not answer
  pass_seconds(16);
  EXPECT_EQ(amf_.transfer_calls.back().status, N1N2Status::sent);
  uplink(ref_, modification_complete(2));
  EXPECT_EQ(ended(), (Ended{{removal, completed}, {voice, completed}}));
}

TEST_F(ModificationTest, DeferringDoesNotMatterForAConnectedUe) {
  Modification command = new_pcscf();
  command.on_idle = OnIdle::defer;
  modify(command);
  EXPECT_EQ(state(ref_), SmState::modification_pending);
  pass_seconds(17);
  EXPECT_EQ(amf_.transfer_calls.size(), 2U);
  EXPECT_EQ(last_transfer().on_idle, OnIdle::page);
}

// ---- Wrong use ----

TEST_F(ModificationTest, InvalidModifications) {
  EXPECT_EQ(refused({}), Errc::invalid_argument);
  Modification release_default;
  release_default.release.push_back({5, {2, 0}});
  EXPECT_EQ(refused(release_default), Errc::invalid_argument);
  Modification bad_rule = add_voice();
  bad_rule.rules[0].filters.clear();
  bad_rule.rules[0].precedence.reset();
  EXPECT_EQ(refused(bad_rule), Errc::invalid_argument);
  Modification bad_flow = add_voice();
  bad_flow.flow_descriptions[0].five_qi = uint8_t{0};
  EXPECT_EQ(refused(bad_flow), Errc::invalid_argument);
  // What the UE would refuse: 6.3.2.4 b 5, d 1
  Modification no_identifier = add_voice();
  no_identifier.rules[0].id = 0;
  EXPECT_EQ(refused(no_identifier), Errc::invalid_argument);
  Modification no_qfi = add_voice();
  no_qfi.flow_descriptions[0].qfi = 0;
  EXPECT_EQ(refused(no_qfi), Errc::invalid_argument);
  Modification same_filter = add_voice();
  same_filter.rules[0].filters.push_back(same_filter.rules[0].filters[0]);
  EXPECT_EQ(refused(same_filter), Errc::invalid_argument);
  EXPECT_EQ(state(ref_), SmState::active);
  EXPECT_TRUE(amf_.transfer_calls.empty());
  smf_.release_sm_context(ref_, SmReleaseCause::replaced);
  EXPECT_EQ(refused(add_voice()), Errc::not_found);
  const SmContextRef fresh = establishing(kInternet);
  EXPECT_EQ(smf_.modify(fresh, new_pcscf()).error().code, Errc::invalid_state);
}

}  // namespace
}  // namespace gstack::core::smf::test
