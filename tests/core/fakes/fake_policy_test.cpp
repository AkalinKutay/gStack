#include <gtest/gtest.h>

#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "tests/core/fakes/fake_dia.h"
#include "tests/core/fakes/fake_pcf.h"

namespace gstack::core::fakes {
namespace {

const PduSessionKey kIms{{"001010000000001"}, 2};
constexpr Ipv4 kUe{0x0A2E0002};

AfSession call(MediaType type) {
  AfSession session;
  session.ue_ip = kUe;
  MediaComponent media;
  media.number = 1;
  media.type = type;
  session.media.push_back(media);
  return session;
}

PccRule rule(uint32_t id, uint8_t precedence, uint64_t rate = 42'000) {
  PccRule out;
  out.id = {id};
  out.precedence = precedence;
  out.gbr = out.mbr = {rate, rate};
  return out;
}

TEST(FakePolicyAuthorizationTest, BindsBySessionAddressAndMedia) {
  FakeCore core;
  FakePolicyAuthorization pcf(core);
  EXPECT_EQ(pcf.create(call(MediaType::audio)).error().code, Errc::not_found);
  pcf.add_ims_session(kUe);
  EXPECT_EQ(pcf.create(call(MediaType::video)).error().code, Errc::permission_denied);
  const Result<AppSessionId> id = pcf.create(call(MediaType::audio));
  ASSERT_TRUE(id);
  ASSERT_NE(pcf.session(id.value()), nullptr);

  AfSession changed = call(MediaType::audio);
  changed.media[0].rs_bps = 8000;
  EXPECT_TRUE(pcf.update(id.value(), changed));
  EXPECT_EQ(pcf.session(id.value())->media[0].rs_bps, 8000U);
  EXPECT_EQ(pcf.update(id.value(), call(MediaType::video)).error().code, Errc::permission_denied);
  EXPECT_EQ(pcf.session(id.value())->media[0].rs_bps, 8000U);
  EXPECT_EQ(pcf.update({99}, changed).error().code, Errc::not_found);

  pcf.create_faults.fail(Errc::parse_error);
  pcf.update_faults.fail(Errc::parse_error);
  EXPECT_EQ(pcf.create(changed).error().code, Errc::parse_error);
  EXPECT_EQ(pcf.update(id.value(), changed).error().code, Errc::parse_error);

  pcf.remove(id.value());
  pcf.remove(id.value());  // unknown ids are ignored
  EXPECT_EQ(pcf.session_count(), 0U);
  EXPECT_EQ(pcf.remove_calls.size(), 2U);
  EXPECT_EQ(pcf.create_calls.size(), 4U);
}

TEST(FakePolicyAuthorizationTest, EventsComeFromTheQueue) {
  FakeCore core;
  FakePolicyAuthorization pcf(core);
  FakeAfEventSink dia(core);
  pcf.add_ims_session(kUe);
  pcf.set_event_sink(&dia);
  const AppSessionId id = pcf.create(call(MediaType::audio)).value();
  pcf.emit(id, AfEvent::resources_allocated);
  pcf.emit(id, AfEvent::resources_lost);
  EXPECT_TRUE(dia.events.empty());
  core.run_events();
  EXPECT_EQ(dia.events, (std::vector{std::pair{id, AfEvent::resources_allocated},
                                     std::pair{id, AfEvent::resources_lost}}));
  EXPECT_DEATH(pcf.emit({99}, AfEvent::resources_lost), "unknown AF session");
}

TEST(FakePolicyAuthorizationTest, ALostLinkTerminatesEverySession) {
  // core-network.md 8.2
  FakeCore core;
  FakePolicyAuthorization pcf(core);
  FakeAfEventSink dia(core);
  pcf.add_ims_session(kUe);
  pcf.set_event_sink(&dia);
  const AppSessionId first = pcf.create(call(MediaType::audio)).value();
  const AppSessionId second = pcf.create(call(MediaType::audio)).value();
  core.run_event([&] { pcf.on_ims_state(ImsState::up); });
  core.run_event([&] { pcf.on_ims_state(ImsState::down); });
  EXPECT_EQ(pcf.session_count(), 2U);
  core.run_event([&] {
    pcf.on_ims_state(ImsState::link_lost);
    EXPECT_EQ(pcf.session_count(), 0U);
    EXPECT_TRUE(dia.events.empty());
  });
  EXPECT_EQ(dia.events, (std::vector{std::pair{first, AfEvent::session_terminated},
                                     std::pair{second, AfEvent::session_terminated}}));
  // The STR that follows the ASR is ignored.
  pcf.remove(first);
  EXPECT_EQ(core.run_events(), 0U);
}

class FakePolicyTest : public testing::Test {
 protected:
  // The two sides against each other: PCF for the SMF, SMF for the PCF.
  FakePolicyTest() {
    pcf_.set_sink(&smf_);
    smf_.set_control(&pcf_);
    smf_.open_session(kIms, {"ims", {}, kUe});
  }

  FakeCore core_;
  FakeSmPolicyControl pcf_{core_};
  FakeSmPolicySink smf_{core_};
};

TEST_F(FakePolicyTest, InstalledRulesBecomeActiveWithTheReport) {
  pcf_.apply(kIms, {{rule(1, 10), rule(2, 11)}, {}});
  EXPECT_EQ(smf_.rules(kIms).size(), 2U);
  EXPECT_TRUE(pcf_.active_rules(kIms).empty());
  EXPECT_EQ(pcf_.open_rules(kIms), 2U);
  core_.run_events();
  EXPECT_EQ(pcf_.active_rules(kIms).size(), 2U);
  EXPECT_EQ(pcf_.open_rules(kIms), 0U);
  ASSERT_EQ(pcf_.report_calls.size(), 1U);
  EXPECT_EQ(pcf_.report_calls[0].report.outcome, RuleOutcome::allocated);

  // Both changes in one call: the precedence of rule 2 is free again.
  pcf_.apply(kIms, {{rule(3, 11)}, {{2}}});
  core_.run_events();
  EXPECT_EQ(pcf_.active_rules(kIms).size(), 2U);
  EXPECT_EQ(smf_.rules(kIms).at(1).id, PccRuleId{3});
}

TEST_F(FakePolicyTest, AFailedChangeKeepsTheOldRule) {
  pcf_.apply(kIms, {{rule(1, 10, 42'000)}, {}});
  core_.run_events();
  smf_.fail_installs = true;
  pcf_.apply(kIms, {{rule(1, 10, 30'000), rule(2, 11)}, {}});
  core_.run_events();
  ASSERT_EQ(pcf_.report_calls.size(), 3U);
  EXPECT_EQ(pcf_.report_calls[1].report.outcome, RuleOutcome::allocation_failed);
  EXPECT_EQ(pcf_.report_calls[1].report.rules, std::vector{PccRuleId{2}});
  EXPECT_EQ(pcf_.report_calls[2].report.outcome, RuleOutcome::modification_failed);
  EXPECT_EQ(pcf_.report_calls[2].report.rules, std::vector{PccRuleId{1}});
  ASSERT_EQ(pcf_.active_rules(kIms).size(), 1U);
  EXPECT_EQ(pcf_.active_rules(kIms)[0].mbr.dl, 42'000U);
  EXPECT_EQ(smf_.rules(kIms).at(0).mbr.dl, 42'000U);
  // The PCF removes both; the SMF accepts the id of the rule that never worked.
  pcf_.apply(kIms, {{}, {{1}, {2}}});
  EXPECT_TRUE(smf_.rules(kIms).empty());
}

TEST_F(FakePolicyTest, LostRulesAreReported) {
  pcf_.apply(kIms, {{rule(1, 10)}, {}});
  core_.run_events();
  smf_.lose(kIms, {{1}});
  EXPECT_TRUE(smf_.rules(kIms).empty());
  EXPECT_EQ(pcf_.active_rules(kIms).size(), 1U);
  core_.run_events();
  EXPECT_TRUE(pcf_.active_rules(kIms).empty());
  EXPECT_EQ(pcf_.report_calls.back().report.outcome, RuleOutcome::lost);
}

TEST_F(FakePolicyTest, AReportMayArriveAfterTheRelease) {
  pcf_.apply(kIms, {{rule(1, 10)}, {}});
  smf_.close_session(kIms);
  EXPECT_FALSE(pcf_.established(kIms));
  EXPECT_EQ(core_.run_events(), 1U);
  EXPECT_EQ(pcf_.report_calls.size(), 1U);
  EXPECT_TRUE(pcf_.active_rules(kIms).empty());
  EXPECT_EQ(pcf_.open_rules(kIms), 0U);
}

TEST_F(FakePolicyTest, MisuseAborts) {
  const PduSessionKey other{kIms.supi, 3};
  const PccRuleDelta one{{rule(1, 10)}, {}};
  const PccRuleDelta unknown{{}, {{7}}};
  const PccRuleDelta same_precedence{{rule(1, 10), rule(2, 10)}, {}};
  const SmPolicyContext complete{"ims", {}, kUe};
  const SmPolicyContext no_address{"ims", {}, {}};
  EXPECT_DEATH(pcf_.session_established(kIms, complete), "established already");
  EXPECT_DEATH(pcf_.session_established(other, no_address), "binding data");
  EXPECT_DEATH(pcf_.session_released(other), "not established");
  EXPECT_DEATH(pcf_.apply(other, one), "not established");
  EXPECT_DEATH(core_.run_event([&] { pcf_.rule_report(kIms, RuleReport{}); }), "without rules");
  EXPECT_DEATH(smf_.apply_rules(other, one), "does not exist");
  EXPECT_DEATH(smf_.open_session(kIms, complete), "exists");
  EXPECT_DEATH(smf_.close_session(other), "does not exist");
  EXPECT_DEATH(smf_.apply_rules(kIms, PccRuleDelta{}), "empty change");
  EXPECT_DEATH(smf_.apply_rules(kIms, unknown), "never installed");
  EXPECT_DEATH(smf_.apply_rules(kIms, same_precedence), "same precedence");
  EXPECT_DEATH(smf_.lose(kIms, {{1}}), "not in force");

  // Outcomes that do not fit the state of the rule.
  const auto report = [&](RuleOutcome outcome) {
    core_.run_event([&] { pcf_.rule_report(kIms, RuleReport{{{1}}, outcome}); });
  };
  smf_.set_control(nullptr);
  pcf_.apply(kIms, one);
  EXPECT_DEATH(report(RuleOutcome::modification_failed), "rule is new");
  report(RuleOutcome::allocated);
  EXPECT_DEATH(report(RuleOutcome::allocated), "second report");
  pcf_.apply(kIms, one);
  EXPECT_DEATH(report(RuleOutcome::allocation_failed), "in force");
}

// Reports on the stack of apply_rules(): the PCF would hear of the result before it has finished.
class HastySmf final : public SmPolicySink {
 public:
  explicit HastySmf(SmPolicyControl& pcf) : pcf_(pcf) {}
  void apply_rules(const PduSessionKey& key, const PccRuleDelta& delta) override {
    pcf_.rule_report(key, {{delta.install.at(0).id}, RuleOutcome::allocated});
  }

 private:
  SmPolicyControl& pcf_;
};

TEST(FakePolicyDeathTest, AReportOnTheStackOfTheCallAborts) {
  FakeCore core;
  FakeSmPolicyControl pcf(core);
  HastySmf smf(pcf);
  pcf.set_sink(&smf);
  pcf.session_established(kIms, {"ims", {}, kUe});
  const PccRuleDelta one{{rule(1, 10)}, {}};
  EXPECT_DEATH(pcf.apply(kIms, one), "was not posted");
  EXPECT_DEATH(core.run_event([&] { pcf.apply(kIms, one); }), "was not posted");
}

TEST(FakeDiaTest, KeepsWhatItIsTold) {
  FakeCore core;
  FakeImsStateSink state(core);
  FakeImsDeregistration dia(core);
  core.run_event([&] { state.on_ims_state(ImsState::up); });
  core.run_event([&] { state.on_ims_state(ImsState::link_lost); });
  core.run_event([&] { dia.deregister(kIms.supi, DeregReason::ue_deregistered); });
  EXPECT_DEATH(state.on_ims_state(ImsState::up), "was not posted");
  EXPECT_EQ(state.states, (std::vector{ImsState::up, ImsState::link_lost}));
  ASSERT_EQ(dia.calls.size(), 1U);
  EXPECT_EQ(dia.calls[0].supi, kIms.supi);
  EXPECT_EQ(dia.calls[0].reason, DeregReason::ue_deregistered);
  EXPECT_EQ(core.calls,
            (std::vector<std::string>{"ImsStateSink.on_ims_state", "ImsStateSink.on_ims_state",
                                      "ImsDeregistration.deregister"}));
}

}  // namespace
}  // namespace gstack::core::fakes
