#pragma once

#include <deque>
#include <map>
#include <optional>
#include <set>
#include <utility>
#include <vector>

#include "core/dia/api.h"
#include "core/pcf/api.h"
#include "tests/core/fakes/fake_core.h"

namespace gstack::core::fakes {

// PCF for tests of dia: session binding by UE address and the permitted media types.
class FakePolicyAuthorization final : public PolicyAuthorization, public ImsStateSink {
 public:
  struct UpdateCall {
    AppSessionId id;
    AfSession session;
  };

  explicit FakePolicyAuthorization(FakeCore& core) : core_(core) {}
  // UE addresses of IMS sessions; others are refused with not_found.
  void add_ims_session(Ipv4 ue_ip) { ue_ips_.push_back(ue_ip); }
  // Reports an event of a running session from the event queue.
  void emit(AppSessionId id, AfEvent event);
  // Null if the session does not exist.
  const AfSession* session(AppSessionId id) const;
  size_t session_count() const noexcept { return sessions_.size(); }

  Result<AppSessionId> create(const AfSession& session) override;
  Result<void> update(AppSessionId id, const AfSession& session) override;
  void remove(AppSessionId id) override;
  void set_event_sink(AfEventSink* sink) override { sink_ = sink; }
  // link_lost deletes every AF session and reports session_terminated for each.
  void on_ims_state(ImsState state) override;

  std::vector<MediaType> allowed_media = {MediaType::audio};
  std::vector<AfSession> create_calls;
  std::vector<UpdateCall> update_calls;
  std::vector<AppSessionId> remove_calls;
  Faults create_faults, update_faults;

 private:
  std::optional<Error> check(const AfSession& session) const;
  void report(AppSessionId id, AfEvent event);

  FakeCore& core_;
  AfEventSink* sink_ = nullptr;
  std::vector<Ipv4> ue_ips_;
  std::map<uint32_t, AfSession> sessions_;
  uint32_t next_id_ = 1;
};

// dia for tests of the PCF.
class FakeAfEventSink final : public AfEventSink {
 public:
  explicit FakeAfEventSink(FakeCore& core) : core_(core) {}
  void on_af_event(AppSessionId id, AfEvent event) override;

  std::vector<std::pair<AppSessionId, AfEvent>> events;

 private:
  FakeCore& core_;
};

// PCF for tests of the SMF: hands out rules and follows their state from the reports.
class FakeSmPolicyControl final : public SmPolicyControl {
 public:
  struct EstablishedCall {
    PduSessionKey key;
    SmPolicyContext context;
  };
  struct ReportCall {
    PduSessionKey key;
    RuleReport report;
  };

  explicit FakeSmPolicyControl(FakeCore& core) : core_(core) {}
  void set_sink(SmPolicySink* sink) { sink_ = sink; }
  // Calls SmPolicySink::apply_rules() for an established session.
  void apply(const PduSessionKey& key, const PccRuleDelta& delta);
  // Rules the SMF reported as allocated, in their last working version.
  std::vector<PccRule> active_rules(const PduSessionKey& key) const;
  // Rules without a report for their last version.
  size_t open_rules(const PduSessionKey& key) const;
  bool established(const PduSessionKey& key) const;

  void session_established(const PduSessionKey& key, const SmPolicyContext& context) override;
  void rule_report(const PduSessionKey& key, const RuleReport& report) override;
  void session_released(const PduSessionKey& key) override;

  std::vector<EstablishedCall> established_calls;
  std::vector<ReportCall> report_calls;
  std::vector<PduSessionKey> released_calls;

 private:
  struct Rule {
    PccRuleId id;
    std::optional<PccRule> active;
    std::deque<PccRule> open;  // sent, not reported; the SMF works on them in order
  };
  struct Session {
    PduSessionKey key;
    std::vector<Rule> rules;
  };
  template <class Sessions>
  static auto* find(Sessions& sessions, const PduSessionKey& key);

  FakeCore& core_;
  SmPolicySink* sink_ = nullptr;
  std::vector<Session> sessions_;
};

// SMF for tests of the PCF: keeps the rules and answers every installation.
class FakeSmPolicySink final : public SmPolicySink {
 public:
  struct ApplyCall {
    PduSessionKey key;
    PccRuleDelta delta;
  };

  explicit FakeSmPolicySink(FakeCore& core) : core_(core) {}
  // Without it the test sends the reports itself.
  void set_control(SmPolicyControl* control) { control_ = control; }
  // Rules are taken only for open sessions; the PCF learns both from the SMF.
  void open_session(const PduSessionKey& key, const SmPolicyContext& context);
  void close_session(const PduSessionKey& key);
  // Rules in force, by id.
  std::vector<PccRule> rules(const PduSessionKey& key) const;
  // The gNB dropped flows: removes the rules and reports them as lost.
  void lose(const PduSessionKey& key, const std::vector<PccRuleId>& rules);

  void apply_rules(const PduSessionKey& key, const PccRuleDelta& delta) override;

  // The coming installations fail; a rule that is already in force stays as it was.
  bool fail_installs = false;
  std::vector<ApplyCall> apply_calls;

 private:
  struct Session {
    PduSessionKey key;
    std::map<uint32_t, PccRule> rules;
    std::set<uint32_t> known;  // ever installed, also without success
  };
  Session& session(const PduSessionKey& key);
  void report(const PduSessionKey& key, std::vector<PccRuleId> rules, RuleOutcome outcome);

  FakeCore& core_;
  SmPolicyControl* control_ = nullptr;
  std::vector<Session> sessions_;
};

}  // namespace gstack::core::fakes
