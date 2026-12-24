// Session binding, rule updates and events against the fakes of SMF and dia, which abort when the
// PCF breaks a rule of core-network.md 8.2.

#include "core/pcf/pcf.h"

#include <gtest/gtest.h>

#include <string>
#include <utility>
#include <vector>

#include "tests/core/fakes/fake_core.h"
#include "tests/core/fakes/fake_pcf.h"
#include "tests/core/pcf/support.h"

namespace gstack::core::pcf::test {
namespace {

using enum AfEvent;
using Events = std::vector<std::pair<AppSessionId, AfEvent>>;

const PduSessionKey kPduA{{"001010000000001"}, 2};
const PduSessionKey kPduB{{"001010000000002"}, 2};
const Sdp kHold{with(kSdpA, {"a=sendonly"}), with(kSdpB, {"a=recvonly"})};
const Sdp kMux{with(kSdpA, {"a=rtcp-mux"}), with(kSdpB, {"a=rtcp-mux"})};

class PcfTest : public testing::Test {
 protected:
  explicit PcfTest(std::vector<MediaType> media_types = {MediaType::audio})
      : pcf_({"ims", std::move(media_types)}, core_) {
    pcf_.set_policy_sink(&smf_);
    pcf_.set_event_sink(&dia_);
    smf_.set_control(&pcf_);
    smf_.open_session(kPduA, {"ims", {}, kIpA});
    smf_.open_session(kPduB, {"ims", {}, kIpB});
  }

  AppSessionId create(Side side, const Sdp& sdp = kCall) {
    const Result<AppSessionId> id = pcf_.create(af_session(side, sdp));
    EXPECT_TRUE(id) << (id ? "" : id.error().message);
    return id ? id.value() : AppSessionId{};
  }
  // With the reports of the SMF
  AppSessionId established(Side side, const Sdp& sdp = kCall) {
    const AppSessionId id = create(side, sdp);
    core_.run_events();
    dia_.events.clear();
    smf_.apply_calls.clear();
    return id;
  }
  Errc refusal(const Result<AppSessionId>& result) {
    EXPECT_FALSE(result);
    return result ? Errc::internal : result.error().code;
  }
  Errc refusal(const Result<void>& result) {
    EXPECT_FALSE(result);
    return result ? Errc::internal : result.error().code;
  }
  void report(const PduSessionKey& key, std::vector<PccRuleId> rules, RuleOutcome outcome) {
    core_.run_event([&] { pcf_.rule_report(key, {std::move(rules), outcome}); });
  }
  const PccRuleDelta& last_delta() const { return smf_.apply_calls.back().delta; }

  fakes::FakeCore core_;
  fakes::FakeSmPolicySink smf_{core_};
  fakes::FakeAfEventSink dia_{core_};
  Pcf pcf_;
};

// ---- Session binding ----

TEST_F(PcfTest, BindsByAddressAndDnn) {
  AfSession other = af_session(Side::a, kCall);
  other.ue_ip = {0x0A2E000C};
  EXPECT_EQ(refusal(pcf_.create(other)), Errc::not_found);
  // A session of another data network is no IMS session (TS 29.513 6.2 c).
  const PduSessionKey internet{{"001010000000003"}, 1};
  smf_.open_session(internet, {"internet", {}, {0x0A2E000C}});
  EXPECT_EQ(refusal(pcf_.create(other)), Errc::not_found);
  smf_.close_session(internet);
  EXPECT_TRUE(smf_.apply_calls.empty());

  create(Side::b);
  ASSERT_EQ(smf_.apply_calls.size(), 1U);
  EXPECT_EQ(smf_.apply_calls[0].key, kPduB);
  EXPECT_TRUE(smf_.rules(kPduA).empty());
}

TEST_F(PcfTest, CaseOfTheDnnIsNotSignificant) {
  // TS 23.003 9.1
  smf_.close_session(kPduA);
  smf_.open_session(kPduA, {"IMS", {}, kIpA});
  create(Side::a);
  smf_.close_session(kPduB);
  smf_.open_session(kPduB, {"ims2", {}, kIpB});
  EXPECT_EQ(refusal(pcf_.create(af_session(Side::b, kCall))), Errc::not_found);
}

TEST_F(PcfTest, MeasuredCallBecomesTwoRules) {
  const AppSessionId id = create(Side::a);
  EXPECT_TRUE(dia_.events.empty());  // the answer to the AAR does not wait for the gNB
  ASSERT_EQ(smf_.apply_calls.size(), 1U);
  EXPECT_TRUE(last_delta().remove.empty());
  const std::vector<PccRule>& rules = last_delta().install;
  ASSERT_EQ(rules.size(), 2U);
  EXPECT_FALSE(rules[0].id == rules[1].id);
  // core-network.md 2.6: precedence values from 10; 6.8: 5QI 1, ARP 2, may preempt, not preemptable
  EXPECT_EQ(rules[0].precedence, 10);
  EXPECT_EQ(rules[1].precedence, 11);
  for (const PccRule& rule : rules) {
    EXPECT_EQ(rule.five_qi, 1);
    EXPECT_EQ(rule.arp.priority, 2);
    EXPECT_TRUE(rule.arp.can_preempt);
    EXPECT_FALSE(rule.arp.preemptable);
    EXPECT_TRUE(rule.gate.ul_open && rule.gate.dl_open);
    EXPECT_EQ(rule.ul.remote_ip, kIpB);
    EXPECT_EQ(rule.dl.remote_ip, kIpB);
  }
  // ims.md 3.3: RTP UL 41 000, DL 42 000; RTCP 2600; GBR = MBR (Table 7.3.3-1)
  EXPECT_EQ(rules[0].mbr.ul, 41'000U);
  EXPECT_EQ(rules[0].mbr.dl, 42'000U);
  EXPECT_EQ(rules[0].gbr.ul, 41'000U);
  EXPECT_EQ(rules[0].gbr.dl, 42'000U);
  EXPECT_EQ(rules[1].mbr.ul, 2600U);
  EXPECT_EQ(rules[1].gbr.dl, 2600U);
  EXPECT_EQ(rules[0].ul.remote_port, 50000);
  EXPECT_EQ(rules[0].dl.local_port, 49152);
  EXPECT_EQ(rules[1].ul.remote_port, 50001);
  EXPECT_EQ(rules[1].dl.local_port, 49153);

  core_.run_events();
  EXPECT_EQ(dia_.events, (Events{{id, resources_allocated}}));
}

TEST_F(PcfTest, WithoutMediaThereIsASessionButNoRule) {
  const Result<AppSessionId> id = pcf_.create({kIpA, "", {}});
  ASSERT_TRUE(id);
  EXPECT_TRUE(smf_.apply_calls.empty());
  EXPECT_TRUE(pcf_.update(id.value(), af_session(Side::a, kCall)));
  EXPECT_EQ(smf_.rules(kPduA).size(), 2U);
}

// ---- Authorization ----

TEST_F(PcfTest, MediaThatIsNotPermitted) {
  // core-network.md 6.8: 5063 for everything outside of ims.media_types, also next to good audio
  AfSession request = af_session(Side::a, kCall);
  request.media.push_back(component(Side::a, kCall, 2));
  for (const MediaType type :
       {MediaType::video, MediaType::data, MediaType::application, MediaType::control,
        MediaType::text, MediaType::message, MediaType::other}) {
    request.media[1].type = type;
    EXPECT_EQ(refusal(pcf_.create(request)), Errc::permission_denied);
  }
  request.media[1].codec_data.clear();  // even if the SDP could not be used
  EXPECT_EQ(refusal(pcf_.create(request)), Errc::permission_denied);
  EXPECT_TRUE(smf_.apply_calls.empty());

  const AppSessionId id = established(Side::a);
  EXPECT_EQ(refusal(pcf_.update(id, request)), Errc::permission_denied);
  EXPECT_TRUE(smf_.apply_calls.empty());
  EXPECT_EQ(smf_.rules(kPduA).size(), 2U);
  EXPECT_EQ(core_.run_events(), 0U);
}

TEST_F(PcfTest, RefusedMediaNeedsNoPermission) {
  AfSession request = af_session(Side::a, kCall);
  request.media.push_back(component(Side::a, {kSdpA, replaced(kSdpB, "50000", "0")}, 2));
  request.media[1].type = MediaType::video;
  EXPECT_TRUE(pcf_.create(request));
  EXPECT_EQ(smf_.rules(kPduA).size(), 2U);
}

class PcfVideoTest : public PcfTest {
 protected:
  PcfVideoTest() : PcfTest({MediaType::audio, MediaType::video, MediaType::text}) {}
};

TEST_F(PcfVideoTest, PermittedVideoGets5Qi2) {
  AfSession request = af_session(Side::a, kCall);
  request.media.push_back(component(Side::a, kCall, 2));
  request.media[1].type = MediaType::video;
  ASSERT_TRUE(pcf_.create(request));
  const std::vector<PccRule>& rules = last_delta().install;
  ASSERT_EQ(rules.size(), 4U);
  EXPECT_EQ(rules[1].five_qi, 1);
  EXPECT_EQ(rules[2].five_qi, 2);
  EXPECT_EQ(rules[3].five_qi, 2);  // NOTE 1: RTCP has the 5QI of its RTP
  // No GBR 5QI, so the configuration alone does not permit it.
  request.media[1].type = MediaType::text;
  EXPECT_EQ(refusal(pcf_.create(request)), Errc::permission_denied);
}

TEST_F(PcfVideoTest, AudioBecomesVideo) {
  // Nothing but the 5QI changes; it still moves the rules to another QoS flow.
  const AppSessionId id = established(Side::a);
  AfSession request = af_session(Side::a, kCall);
  request.media[0].type = MediaType::video;
  ASSERT_TRUE(pcf_.update(id, request));
  ASSERT_EQ(last_delta().install.size(), 2U);
  EXPECT_EQ(last_delta().install[0].id, PccRuleId{1});
  EXPECT_EQ(last_delta().install[0].five_qi, 2);
  EXPECT_EQ(last_delta().install[1].five_qi, 2);
}

TEST_F(PcfTest, MalformedInformation) {
  AfSession request = af_session(Side::a, kCall);
  request.media[0].codec_data[1].sdp = "m=audio";
  EXPECT_EQ(refusal(pcf_.create(request)), Errc::parse_error);
  request = af_session(Side::a, kCall);
  request.media.push_back(request.media[0]);  // twice the same number
  EXPECT_EQ(refusal(pcf_.create(request)), Errc::parse_error);
  EXPECT_TRUE(smf_.apply_calls.empty());
  EXPECT_EQ(core_.run_events(), 0U);
}

TEST_F(PcfTest, PrecedenceValuesRunOut) {
  // 10 to 69: below the range of reflective QoS (TS 29.512 Table 5.6.2.6-1 NOTE 4)
  AfSession request{kIpA, "", {}};
  for (uint32_t number = 1; number <= 31; ++number) {
    request.media.push_back(component(Side::a, kCall, number));
  }
  EXPECT_EQ(refusal(pcf_.create(request)), Errc::permission_denied);
  EXPECT_TRUE(smf_.apply_calls.empty());
  request.media.pop_back();
  const Result<AppSessionId> id = pcf_.create(request);
  ASSERT_TRUE(id);
  EXPECT_EQ(last_delta().install.front().precedence, 10);
  EXPECT_EQ(last_delta().install.back().precedence, 69);
  EXPECT_EQ(refusal(pcf_.create(af_session(Side::a, kMux))), Errc::permission_denied);
  create(Side::b);  // another PDU session
  pcf_.remove(id.value());
  create(Side::a);
  EXPECT_EQ(last_delta().install.front().precedence, 10);
}

// ---- Updates ----

TEST_F(PcfTest, RepeatedInformationChangesNothing) {
  // ims.md 3.2: the P-CSCF sends an AAR for every answer with SDP.
  const AppSessionId id = create(Side::a);
  EXPECT_TRUE(pcf_.update(id, af_session(Side::a, kCall)));  // before the SMF has reported
  core_.run_events();
  EXPECT_TRUE(pcf_.update(id, af_session(Side::a, kCall)));
  EXPECT_EQ(smf_.apply_calls.size(), 1U);
  EXPECT_EQ(core_.run_events(), 0U);
  EXPECT_EQ(dia_.events, (Events{{id, resources_allocated}}));
}

TEST_F(PcfTest, HoldChangesTheGateOfTheRtpRuleOnly) {
  const AppSessionId id = established(Side::a);
  const std::vector<PccRule> before = smf_.rules(kPduA);
  ASSERT_TRUE(pcf_.update(id, af_session(Side::a, kHold)));
  ASSERT_EQ(smf_.apply_calls.size(), 1U);
  EXPECT_TRUE(last_delta().remove.empty());
  ASSERT_EQ(last_delta().install.size(), 1U);
  const PccRule& held = last_delta().install[0];
  EXPECT_EQ(held.id, before[0].id);
  EXPECT_EQ(held.precedence, before[0].precedence);
  EXPECT_TRUE(held.gate.ul_open);
  EXPECT_FALSE(held.gate.dl_open);
  EXPECT_EQ(held.mbr.dl, 42'000U);
  core_.run_events();
  EXPECT_EQ(dia_.events, (Events{{id, resources_allocated}}));

  ASSERT_TRUE(pcf_.update(id, af_session(Side::a, kCall)));
  EXPECT_TRUE(last_delta().install.at(0).gate.dl_open);
}

TEST_F(PcfTest, EveryFieldOfARuleCounts) {
  const AppSessionId id = established(Side::a);
  // RTP rate of one direction, RTCP rate, and the RTCP port of each end
  const Sdp steps[] = {{replaced(kSdpA, "b=AS:42", "b=AS:30"), kSdpB},
                       {kSdpA, replaced(kSdpB, "b=AS:41", "b=AS:30")},
                       {kSdpA, replaced(kSdpB, "b=RR:2000", "b=RR:3000")},
                       {with(kSdpA, {"a=rtcp:53020"}), kSdpB},
                       {kSdpA, with(kSdpB, {"a=rtcp:53020"})}};
  for (const Sdp& step : steps) {
    for (const Sdp& sdp : {step, kCall}) {
      smf_.apply_calls.clear();
      ASSERT_TRUE(pcf_.update(id, af_session(Side::a, sdp)));
      ASSERT_EQ(smf_.apply_calls.size(), 1U);
      EXPECT_EQ(last_delta().install.size(), 1U);
    }
  }
}

TEST_F(PcfTest, RtcpMuxOnAndOff) {
  const AppSessionId id = established(Side::a);
  const std::vector<PccRule> before = smf_.rules(kPduA);
  ASSERT_TRUE(pcf_.update(id, af_session(Side::a, kMux)));
  EXPECT_EQ(last_delta().remove, std::vector{before[1].id});
  ASSERT_EQ(last_delta().install.size(), 1U);
  EXPECT_EQ(last_delta().install[0].id, before[0].id);
  EXPECT_EQ(last_delta().install[0].mbr.dl, 44'600U);
  core_.run_events();

  ASSERT_TRUE(pcf_.update(id, af_session(Side::a, kCall)));
  ASSERT_EQ(last_delta().install.size(), 2U);
  const PccRule& rtcp = last_delta().install[1];
  EXPECT_NE(rtcp.id.value, before[1].id.value);  // a late report cannot mean the new rule
  EXPECT_EQ(rtcp.precedence, before[1].precedence);
  core_.run_events();
  EXPECT_EQ(dia_.events, (Events{{id, resources_allocated}, {id, resources_allocated}}));
}

TEST_F(PcfTest, MediaComponentsComeAndGo) {
  const Sdp refused{kSdpA, replaced(kSdpB, "50000", "0")};
  const AppSessionId id = established(Side::a);
  AfSession request = af_session(Side::a, kCall);
  request.media.push_back(component(Side::a, kCall, 2));
  ASSERT_TRUE(pcf_.update(id, request));
  EXPECT_TRUE(last_delta().remove.empty());
  ASSERT_EQ(last_delta().install.size(), 2U);
  EXPECT_EQ(last_delta().install[0].precedence, 12);
  EXPECT_EQ(last_delta().install[1].precedence, 13);
  core_.run_events();

  // Port 0 removes it: Flow Status REMOVED
  request.media[0] = component(Side::a, refused, 1);
  smf_.apply_calls.clear();
  ASSERT_TRUE(pcf_.update(id, request));
  ASSERT_EQ(smf_.apply_calls.size(), 1U);
  EXPECT_TRUE(last_delta().install.empty());
  EXPECT_EQ(last_delta().remove, (std::vector<PccRuleId>{{1}, {2}}));
  ASSERT_TRUE(pcf_.update(id, request));
  EXPECT_EQ(smf_.apply_calls.size(), 1U);
  dia_.events.clear();
  EXPECT_EQ(core_.run_events(), 0U);  // a removal is not reported

  // The free values are used again, one component replaces another in one change.
  request.media = {component(Side::a, refused, 2), component(Side::a, kCall, 3)};
  ASSERT_TRUE(pcf_.update(id, request));
  EXPECT_EQ(last_delta().remove, (std::vector<PccRuleId>{{3}, {4}}));
  EXPECT_EQ(last_delta().install.at(0).precedence, 10);
  request.media = {component(Side::a, refused, 3), component(Side::a, kCall, 4)};
  ASSERT_TRUE(pcf_.update(id, request));  // also the values of the component that goes
  EXPECT_EQ(last_delta().install.at(0).precedence, 10);
  EXPECT_EQ(last_delta().install.at(1).precedence, 11);
}

TEST_F(PcfTest, AMissingComponentIsRemoved) {
  // ims.md 6.4: the P-CSCF does not describe a component whose port has become 0.
  AfSession request = af_session(Side::a, kCall);
  request.media.push_back(component(Side::a, kCall, 2));
  const AppSessionId id = pcf_.create(request).value();
  core_.run_events();
  request.media.erase(request.media.begin());
  ASSERT_TRUE(pcf_.update(id, request));
  EXPECT_TRUE(last_delta().install.empty());
  EXPECT_EQ(last_delta().remove, (std::vector<PccRuleId>{{1}, {2}}));
  request.media.clear();
  ASSERT_TRUE(pcf_.update(id, request));
  EXPECT_EQ(last_delta().remove, (std::vector<PccRuleId>{{3}, {4}}));
  EXPECT_TRUE(smf_.rules(kPduA).empty());
  // The AF session goes on and may get media again.
  ASSERT_TRUE(pcf_.update(id, af_session(Side::a, kCall)));
  EXPECT_EQ(smf_.rules(kPduA).size(), 2U);
}

TEST_F(PcfTest, HoldWithTheAddressZeroChangesNothing) {
  // RFC 3264 8.4. There is no address to filter by, and a refusal would end the call.
  const AppSessionId id = established(Side::a);
  for (const Ipv4 holder : {kIpA, kIpB}) {
    EXPECT_TRUE(pcf_.update(id, {kIpA, "", {held_component(Side::a, holder)}}));
    EXPECT_TRUE(pcf_.update(id, af_session(Side::a, kCall)));
  }
  EXPECT_TRUE(smf_.apply_calls.empty());
  EXPECT_EQ(core_.run_events(), 0U);
  EXPECT_EQ(smf_.rules(kPduA).size(), 2U);
  // Another component of the same request does change.
  EXPECT_TRUE(
      pcf_.update(id, {kIpA, "", {held_component(Side::a, kIpB), component(Side::a, kCall, 2)}}));
  EXPECT_TRUE(last_delta().remove.empty());
  EXPECT_EQ(last_delta().install.size(), 2U);
}

TEST_F(PcfTest, CallThatStartsOnHoldWithTheAddressZero) {
  AfSession request{kIpA, "", {held_component(Side::a, kIpB)}};
  const Result<AppSessionId> id = pcf_.create(request);
  ASSERT_TRUE(id);
  EXPECT_TRUE(smf_.apply_calls.empty());
  EXPECT_TRUE(pcf_.update(id.value(), af_session(Side::a, kCall)));
  EXPECT_EQ(smf_.rules(kPduA).size(), 2U);
  request.media[0].type = MediaType::video;
  EXPECT_EQ(refusal(pcf_.create(request)), Errc::permission_denied);
}

TEST_F(PcfTest, RefusedUpdateChangesNothing) {
  const AppSessionId id = established(Side::a);
  // The first component would change and the second is malformed.
  AfSession request = af_session(Side::a, kHold);
  request.media.push_back(component(Side::a, {kSdpA, "m=audio"}, 2));
  EXPECT_EQ(refusal(pcf_.update(id, request)), Errc::parse_error);
  // The UE address belongs to the binding; without one the update is complete.
  request = af_session(Side::a, kHold);
  request.ue_ip = kIpB;
  EXPECT_EQ(refusal(pcf_.update(id, request)), Errc::parse_error);
  EXPECT_EQ(refusal(pcf_.update({id.value + 1}, af_session(Side::a, kHold))), Errc::not_found);
  EXPECT_TRUE(smf_.apply_calls.empty());
  request = af_session(Side::a, kCall);
  request.ue_ip = {};
  EXPECT_TRUE(pcf_.update(id, request));
  EXPECT_TRUE(smf_.apply_calls.empty());
}

TEST_F(PcfTest, TwoCallsOfOneUe) {
  const AppSessionId first = established(Side::a);
  const AppSessionId second = create(Side::a);
  EXPECT_FALSE(first == second);
  EXPECT_EQ(last_delta().install.at(0).precedence, 12);
  EXPECT_EQ(last_delta().install.at(1).precedence, 13);
  core_.run_events();
  EXPECT_EQ(dia_.events, (Events{{second, resources_allocated}}));
  pcf_.remove(first);
  EXPECT_EQ(last_delta().remove.size(), 2U);
  EXPECT_EQ(smf_.rules(kPduA).size(), 2U);
}

TEST_F(PcfTest, RemoveDeletesTheRules) {
  const AppSessionId id = established(Side::a);
  pcf_.remove(id);
  ASSERT_EQ(smf_.apply_calls.size(), 1U);
  EXPECT_TRUE(last_delta().install.empty());
  EXPECT_TRUE(smf_.rules(kPduA).empty());
  pcf_.remove(id);
  pcf_.remove({4711});
  EXPECT_EQ(smf_.apply_calls.size(), 1U);
  EXPECT_EQ(core_.run_events(), 0U);  // the P-CSCF ended the call itself
  EXPECT_EQ(refusal(pcf_.update(id, af_session(Side::a, kCall))), Errc::not_found);
}

// ---- Reports of the SMF ----

TEST_F(PcfTest, NewCallWithoutResources) {
  smf_.fail_installs = true;
  const AppSessionId id = create(Side::a);
  core_.run_events();
  EXPECT_EQ(dia_.events, (Events{{id, allocation_failed}}));
  // The STR that follows the ASR finds nothing.
  EXPECT_EQ(refusal(pcf_.update(id, af_session(Side::a, kCall))), Errc::not_found);
  pcf_.remove(id);
  EXPECT_EQ(smf_.apply_calls.size(), 1U);
  smf_.fail_installs = false;
  create(Side::a);
  EXPECT_EQ(last_delta().install.at(0).precedence, 10);
}

TEST_F(PcfTest, RefusedChangeLeavesTheOldRule) {
  const AppSessionId id = established(Side::a);
  smf_.fail_installs = true;
  ASSERT_TRUE(pcf_.update(id, af_session(Side::a, kHold)));
  core_.run_events();
  EXPECT_EQ(dia_.events, (Events{{id, modification_failed}}));
  EXPECT_TRUE(smf_.rules(kPduA).at(0).gate.dl_open);

  // The PCF knows that the old rule is in force: the end of the hold needs no change, and the hold
  // itself is tried again when the P-CSCF asks again.
  smf_.fail_installs = false;
  smf_.apply_calls.clear();
  ASSERT_TRUE(pcf_.update(id, af_session(Side::a, kCall)));
  EXPECT_TRUE(smf_.apply_calls.empty());
  ASSERT_TRUE(pcf_.update(id, af_session(Side::a, kHold)));
  EXPECT_EQ(last_delta().install.size(), 1U);
  EXPECT_FALSE(smf_.rules(kPduA).at(0).gate.dl_open);
}

TEST_F(PcfTest, RefusedChangeWithANewRuleKeepsTheCall) {
  // From rtcp-mux to separate ports: the RTP rule changes, the RTCP rule is new. The SMF reports
  // the two in turn; the call goes on with the old RTP rule.
  const AppSessionId id = established(Side::a, kMux);
  smf_.fail_installs = true;
  ASSERT_TRUE(pcf_.update(id, af_session(Side::a, kCall)));
  core_.run_events();
  EXPECT_EQ(dia_.events, (Events{{id, modification_failed}}));
  ASSERT_EQ(smf_.rules(kPduA).size(), 1U);
  EXPECT_EQ(smf_.rules(kPduA)[0].mbr.dl, 44'600U);
  // The rule that was never installed is not removed at the end.
  pcf_.remove(id);
  EXPECT_EQ(last_delta().remove, std::vector{PccRuleId{1}});
}

TEST_F(PcfTest, RefusedChangeWhileAnotherIsUnderWay) {
  // The SMF works on the changes one after the other (core-network.md 1.3).
  const AppSessionId id = established(Side::a);
  smf_.set_control(nullptr);
  const PccRuleId rtp = smf_.rules(kPduA)[0].id;
  const Sdp slow{kSdpA, replaced(kSdpB, "b=AS:41", "b=AS:30")};
  ASSERT_TRUE(pcf_.update(id, af_session(Side::a, kHold)));
  ASSERT_TRUE(pcf_.update(id, af_session(Side::a, slow)));
  EXPECT_EQ(smf_.apply_calls.size(), 2U);
  core_.run_events();
  report(kPduA, {rtp}, RuleOutcome::allocated);
  EXPECT_TRUE(dia_.events.empty());
  report(kPduA, {rtp}, RuleOutcome::modification_failed);
  EXPECT_EQ(dia_.events, (Events{{id, modification_failed}}));
  // The hold is in force: asking for it again changes nothing, the end of it does.
  ASSERT_TRUE(pcf_.update(id, af_session(Side::a, kHold)));
  EXPECT_EQ(smf_.apply_calls.size(), 2U);
  ASSERT_TRUE(pcf_.update(id, af_session(Side::a, kCall)));
  EXPECT_EQ(smf_.apply_calls.size(), 3U);
}

TEST_F(PcfTest, BackToTheOldRuleWhileTheChangeIsUnderWay) {
  // The change may still succeed, so the way back has to be sent.
  const AppSessionId id = established(Side::a);
  ASSERT_TRUE(pcf_.update(id, af_session(Side::a, kHold)));
  ASSERT_TRUE(pcf_.update(id, af_session(Side::a, kCall)));
  EXPECT_EQ(smf_.apply_calls.size(), 2U);
  EXPECT_TRUE(smf_.rules(kPduA).at(0).gate.dl_open);
  core_.run_events();
  EXPECT_EQ(dia_.events, (Events{{id, resources_allocated}}));
}

TEST_F(PcfTest, FirstAttemptFailsAndTheNextWorks) {
  smf_.set_control(nullptr);
  const AppSessionId id = create(Side::a);
  ASSERT_TRUE(pcf_.update(id, af_session(Side::a, kHold)));
  report(kPduA, {{1}, {2}}, RuleOutcome::allocation_failed);
  EXPECT_TRUE(dia_.events.empty());
  report(kPduA, {{1}}, RuleOutcome::allocated);
  // RTP works and RTCP does not: the call goes on.
  EXPECT_EQ(dia_.events, (Events{{id, modification_failed}}));
  pcf_.remove(id);
  EXPECT_EQ(last_delta().remove, std::vector{PccRuleId{1}});
}

TEST_F(PcfTest, LostFlowEndsTheCallsOnIt) {
  // All voice of a UE is on one QoS flow (ims.md 3.1): one report for the rules of both calls.
  const AppSessionId first = established(Side::a);
  const AppSessionId second = established(Side::a);
  const AppSessionId other = established(Side::b);
  smf_.lose(kPduA, {{1}, {2}, {3}, {4}});
  core_.run_events();
  EXPECT_EQ(dia_.events, (Events{{first, resources_lost}, {second, resources_lost}}));
  EXPECT_TRUE(smf_.apply_calls.empty());  // the SMF has deleted the rules (TS 29.512 4.2.4.15)
  EXPECT_EQ(refusal(pcf_.update(first, af_session(Side::a, kCall))), Errc::not_found);
  EXPECT_TRUE(pcf_.update(other, af_session(Side::b, kCall)));
}

TEST_F(PcfTest, PartOfTheCallIsLost) {
  // Only an ASR can tell the P-CSCF (ims.md 6.4); the rest must not stay behind.
  const AppSessionId id = established(Side::a);
  smf_.lose(kPduA, {{1}});
  core_.run_events();
  EXPECT_EQ(dia_.events, (Events{{id, resources_lost}}));
  EXPECT_EQ(last_delta().remove, std::vector{PccRuleId{2}});
  EXPECT_TRUE(smf_.rules(kPduA).empty());
}

TEST_F(PcfTest, FlowIsLostWhileAChangeIsOnItsWay) {
  // The loss is in the event queue when the change arrives, which then installs the rule again.
  const AppSessionId id = established(Side::a);
  smf_.lose(kPduA, {{1}, {2}});
  ASSERT_TRUE(pcf_.update(id, af_session(Side::a, kHold)));
  EXPECT_EQ(smf_.rules(kPduA).size(), 1U);
  core_.run_events();
  EXPECT_EQ(dia_.events, (Events{{id, resources_lost}}));
  EXPECT_TRUE(smf_.rules(kPduA).empty());
}

TEST_F(PcfTest, ReportsThatConcernNobody) {
  const AppSessionId id = established(Side::a);
  report(kPduA, {{99}}, RuleOutcome::lost);
  report(kPduA, {{1}, {2}}, RuleOutcome::allocated);  // nothing is open
  report(kPduA, {{1}}, RuleOutcome::modification_failed);
  EXPECT_TRUE(dia_.events.empty());
  ASSERT_TRUE(pcf_.update(id, af_session(Side::a, kHold)));  // the state is as before
  core_.run_events();
  EXPECT_EQ(dia_.events, (Events{{id, resources_allocated}}));
  dia_.events.clear();
  // Reports that were in the queue when the AF session ended
  const AppSessionId late = create(Side::b);
  pcf_.remove(late);
  core_.run_events();
  EXPECT_TRUE(dia_.events.empty());
}

TEST_F(PcfTest, RefusalWhileOtherRulesAreOpen) {
  // The resume is refused while the rules of a second component have no report, and those rules go
  // before it comes. The PCF must not take the resume for done: the downlink would stay closed.
  const AppSessionId id = established(Side::a, kHold);
  smf_.set_control(nullptr);
  AfSession request = af_session(Side::a, kCall);
  ASSERT_TRUE(pcf_.update(id, request));
  request.media.push_back(component(Side::a, kCall, 2));
  ASSERT_TRUE(pcf_.update(id, request));
  core_.run_events();
  report(kPduA, {{1}}, RuleOutcome::modification_failed);
  EXPECT_TRUE(dia_.events.empty());

  request.media.pop_back();
  ASSERT_TRUE(pcf_.update(id, request));
  EXPECT_EQ(last_delta().remove, (std::vector<PccRuleId>{{3}, {4}}));
  ASSERT_EQ(last_delta().install.size(), 1U);
  EXPECT_EQ(last_delta().install[0].id, PccRuleId{1});
  EXPECT_TRUE(last_delta().install[0].gate.dl_open);
  report(kPduA, {{3}, {4}}, RuleOutcome::allocated);  // late
  EXPECT_TRUE(dia_.events.empty());
  report(kPduA, {{1}}, RuleOutcome::allocated);
  EXPECT_EQ(dia_.events, (Events{{id, resources_allocated}}));
}

TEST_F(PcfTest, LastOpenRuleGoesAfterARefusedChange) {
  // As above, but the first component is on hold without an address, so nothing is sent for it: the
  // removal itself completes the changes.
  const AppSessionId id = established(Side::a, kHold);
  smf_.set_control(nullptr);
  AfSession request = af_session(Side::a, kCall);
  request.media.push_back(component(Side::a, kCall, 2));
  ASSERT_TRUE(pcf_.update(id, request));
  core_.run_events();
  report(kPduA, {{1}}, RuleOutcome::modification_failed);
  ASSERT_TRUE(pcf_.update(id, {kIpA, "", {held_component(Side::a, kIpB)}}));
  EXPECT_TRUE(dia_.events.empty());
  core_.run_events();
  EXPECT_EQ(dia_.events, (Events{{id, modification_failed}}));
  ASSERT_TRUE(pcf_.update(id, af_session(Side::a, kHold)));
  EXPECT_EQ(smf_.apply_calls.size(), 2U);  // it is in force
  ASSERT_TRUE(pcf_.update(id, af_session(Side::a, kCall)));
  EXPECT_EQ(smf_.apply_calls.size(), 3U);
}

TEST_F(PcfTest, LastOpenRuleGoesAfterARefusedCall) {
  // No rule is left and no report will come: the P-CSCF has to learn it now.
  smf_.set_control(nullptr);
  AfSession request = af_session(Side::a, kCall);
  request.media.push_back(component(Side::a, kCall, 2));
  const AppSessionId id = pcf_.create(request).value();
  core_.run_events();
  report(kPduA, {{1}, {2}}, RuleOutcome::allocation_failed);
  EXPECT_TRUE(dia_.events.empty());
  ASSERT_TRUE(pcf_.update(id, {kIpA, "", {held_component(Side::a, kIpB)}}));
  EXPECT_EQ(last_delta().remove, (std::vector<PccRuleId>{{3}, {4}}));
  core_.run_events();
  EXPECT_EQ(dia_.events, (Events{{id, allocation_failed}}));
  EXPECT_EQ(refusal(pcf_.update(id, request)), Errc::not_found);
}

TEST_F(PcfTest, RefusedRuleIsInstalledAgainWhileOthersAreOpen) {
  smf_.set_control(nullptr);
  AfSession request = af_session(Side::a, kCall);
  request.media.push_back(component(Side::a, kCall, 2));
  const AppSessionId id = pcf_.create(request).value();
  core_.run_events();
  report(kPduA, {{1}, {2}}, RuleOutcome::allocation_failed);
  ASSERT_TRUE(pcf_.update(id, request));  // the P-CSCF asks for the same again
  EXPECT_TRUE(last_delta().remove.empty());
  ASSERT_EQ(last_delta().install.size(), 2U);
  EXPECT_EQ(last_delta().install[0].id, PccRuleId{1});
  EXPECT_EQ(last_delta().install[1].id, PccRuleId{2});
  report(kPduA, {{3}, {4}}, RuleOutcome::allocated);
  EXPECT_TRUE(dia_.events.empty());
  report(kPduA, {{1}, {2}}, RuleOutcome::allocated);
  EXPECT_EQ(dia_.events, (Events{{id, resources_allocated}}));
}

TEST_F(PcfTest, RefusedRuleNeedsNoRemoval) {
  // TS 29.512 4.2.4.15 NOTE: the SMF does not have it.
  smf_.set_control(nullptr);
  AfSession request = af_session(Side::a, kCall);
  request.media.push_back(component(Side::a, kCall, 2));
  const AppSessionId first = pcf_.create(request).value();
  const AppSessionId second = pcf_.create(request).value();
  core_.run_events();
  report(kPduA, {{1}, {2}, {5}, {6}}, RuleOutcome::allocation_failed);
  smf_.apply_calls.clear();
  request.media.erase(request.media.begin());
  ASSERT_TRUE(pcf_.update(first, request));
  EXPECT_TRUE(smf_.apply_calls.empty());
  pcf_.remove(second);
  EXPECT_EQ(last_delta().remove, (std::vector<PccRuleId>{{7}, {8}}));
}

// ---- End of the PDU session and of the IMS ----

TEST_F(PcfTest, ReleasedPduSessionEndsItsCalls) {
  const AppSessionId first = established(Side::a);
  const AppSessionId second = established(Side::a);
  const AppSessionId other = established(Side::b);
  smf_.close_session(kPduA);
  EXPECT_TRUE(dia_.events.empty());
  core_.run_events();
  EXPECT_EQ(dia_.events, (Events{{first, session_terminated}, {second, session_terminated}}));
  EXPECT_TRUE(smf_.apply_calls.empty());  // the rules went with the PDU session
  pcf_.remove(first);
  EXPECT_TRUE(smf_.apply_calls.empty());
  EXPECT_EQ(refusal(pcf_.create(af_session(Side::a, kCall))), Errc::not_found);
  EXPECT_TRUE(pcf_.update(other, af_session(Side::b, kHold)));

  // The address can be given to another session.
  smf_.open_session({{"001010000000003"}, 5}, {"ims", {}, kIpA});
  create(Side::a);
  EXPECT_EQ(smf_.apply_calls.back().key, (PduSessionKey{{"001010000000003"}, 5}));
  EXPECT_EQ(last_delta().install.at(0).precedence, 10);
}

TEST_F(PcfTest, LostLinkEndsEveryCallOnce) {
  const AppSessionId first = established(Side::a);
  const AppSessionId second = established(Side::a);
  const AppSessionId third = established(Side::b);
  smf_.set_control(nullptr);
  const AppSessionId open = create(Side::b);  // the SMF has not reported yet
  const Result<AppSessionId> idle = pcf_.create({kIpA, "", {}});
  ASSERT_TRUE(idle);
  smf_.apply_calls.clear();
  core_.run_event([&] {
    pcf_.on_ims_state(ImsState::link_lost);
    EXPECT_TRUE(dia_.events.empty());
  });
  EXPECT_EQ(dia_.events, (Events{{first, session_terminated},
                                 {second, session_terminated},
                                 {third, session_terminated},
                                 {open, session_terminated},
                                 {idle.value(), session_terminated}}));
  // One change for each PDU session; both stay open.
  ASSERT_EQ(smf_.apply_calls.size(), 2U);
  EXPECT_EQ(smf_.apply_calls[0].delta.remove.size(), 4U);
  EXPECT_EQ(smf_.apply_calls[1].delta.remove.size(), 4U);
  EXPECT_TRUE(smf_.rules(kPduA).empty());
  EXPECT_TRUE(smf_.rules(kPduB).empty());

  dia_.events.clear();
  pcf_.remove(first);
  core_.run_event([&] { pcf_.on_ims_state(ImsState::link_lost); });
  EXPECT_TRUE(dia_.events.empty());
  EXPECT_EQ(smf_.apply_calls.size(), 2U);
  const AppSessionId next = create(Side::a);
  EXPECT_GT(next.value, idle.value().value);  // the P-CSCF may still answer for an old one
  EXPECT_EQ(last_delta().install.at(0).precedence, 10);
}

TEST_F(PcfTest, OtherImsStatesChangeNothing) {
  established(Side::a);
  core_.run_event([&] { pcf_.on_ims_state(ImsState::up); });
  core_.run_event([&] { pcf_.on_ims_state(ImsState::down); });
  EXPECT_TRUE(dia_.events.empty());
  EXPECT_TRUE(smf_.apply_calls.empty());
  EXPECT_EQ(smf_.rules(kPduA).size(), 2U);
}

TEST_F(PcfTest, EventsNeedNoSink) {
  create(Side::a);
  pcf_.set_event_sink(nullptr);
  core_.run_events();
  EXPECT_TRUE(dia_.events.empty());
}

TEST_F(PcfTest, MisuseAborts) {
  const SmPolicyContext context{"ims", {}, {0x0A2E000C}};
  const SmPolicyContext same_address{"ims", {}, kIpA};
  const PduSessionKey other{kPduA.supi, 3};
  EXPECT_DEATH(pcf_.session_established(kPduA, context), "established already");
  EXPECT_DEATH(pcf_.session_established(other, same_address), "one UE address");
  pcf_.set_policy_sink(nullptr);
  EXPECT_DEATH(create(Side::a), "set_policy_sink");
}

}  // namespace
}  // namespace gstack::core::pcf::test
