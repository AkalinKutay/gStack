#include "tests/core/fakes/fake_pcf.h"

#include <algorithm>

namespace gstack::core::fakes {

// ---- PolicyAuthorization ----

std::optional<Error> FakePolicyAuthorization::check(const AfSession& session) const {
  if (std::find(ue_ips_.begin(), ue_ips_.end(), session.ue_ip) == ue_ips_.end()) {
    return Error{Errc::not_found, "no IMS session with this UE address"};
  }
  for (const MediaComponent& media : session.media) {
    if (std::find(allowed_media.begin(), allowed_media.end(), media.type) == allowed_media.end()) {
      return Error{Errc::permission_denied, "media type not permitted"};
    }
  }
  return std::nullopt;
}

Result<AppSessionId> FakePolicyAuthorization::create(const AfSession& session) {
  core_.record("PolicyAuthorization.create");
  create_calls.push_back(session);
  if (std::optional<Error> fault = create_faults.next()) {
    return *std::move(fault);
  }
  if (std::optional<Error> error = check(session)) {
    return *std::move(error);
  }
  const AppSessionId id{next_id_++};
  sessions_.emplace(id.value, session);
  return id;
}

Result<void> FakePolicyAuthorization::update(AppSessionId id, const AfSession& session) {
  core_.record("PolicyAuthorization.update");
  update_calls.push_back({id, session});
  if (std::optional<Error> fault = update_faults.next()) {
    return *std::move(fault);
  }
  const auto it = sessions_.find(id.value);
  if (it == sessions_.end()) {
    return Error{Errc::not_found, "unknown AF session"};
  }
  if (std::optional<Error> error = check(session)) {
    return *std::move(error);
  }
  it->second = session;
  return {};
}

void FakePolicyAuthorization::remove(AppSessionId id) {
  core_.record("PolicyAuthorization.remove");
  remove_calls.push_back(id);
  sessions_.erase(id.value);
}

void FakePolicyAuthorization::emit(AppSessionId id, AfEvent event) {
  GSTACK_ASSERT(sessions_.contains(id.value) && "unknown AF session");
  report(id, event);
}

void FakePolicyAuthorization::on_ims_state(ImsState state) {
  core_.record_event("ImsStateSink.on_ims_state");
  if (state == ImsState::link_lost) {
    for (const auto& [id, session] : std::exchange(sessions_, {})) {
      report({id}, AfEvent::session_terminated);
    }
  }
}

void FakePolicyAuthorization::report(AppSessionId id, AfEvent event) {
  core_.post([this, id, event] {
    if (sink_ != nullptr) {
      sink_->on_af_event(id, event);
    }
  });
}

const AfSession* FakePolicyAuthorization::session(AppSessionId id) const {
  const auto it = sessions_.find(id.value);
  return it == sessions_.end() ? nullptr : &it->second;
}

// ---- AfEventSink ----

void FakeAfEventSink::on_af_event(AppSessionId id, AfEvent event) {
  core_.record_event("AfEventSink.on_af_event");
  events.emplace_back(id, event);
}

// ---- SmPolicyControl ----

template <class Sessions>
auto* FakeSmPolicyControl::find(Sessions& sessions, const PduSessionKey& key) {
  const auto it = std::find_if(sessions.begin(), sessions.end(),
                               [&](const Session& session) { return session.key == key; });
  return it == sessions.end() ? nullptr : &*it;
}

bool FakeSmPolicyControl::established(const PduSessionKey& key) const {
  return find(sessions_, key) != nullptr;
}

void FakeSmPolicyControl::session_established(const PduSessionKey& key,
                                              const SmPolicyContext& context) {
  core_.record("SmPolicyControl.session_established");
  GSTACK_ASSERT(!established(key) && "the session is established already");
  GSTACK_ASSERT(!context.dnn.empty() && context.ue_ip.addr != 0 && "incomplete binding data");
  established_calls.push_back({key, context});
  sessions_.push_back({key, {}});
}

void FakeSmPolicyControl::session_released(const PduSessionKey& key) {
  core_.record("SmPolicyControl.session_released");
  GSTACK_ASSERT(established(key) && "the session is not established");
  released_calls.push_back(key);
  sessions_.erase(std::remove_if(sessions_.begin(), sessions_.end(),
                                 [&](const Session& session) { return session.key == key; }),
                  sessions_.end());
}

void FakeSmPolicyControl::apply(const PduSessionKey& key, const PccRuleDelta& delta) {
  GSTACK_ASSERT(sink_ != nullptr && "set_sink() first");
  Session* session = find(sessions_, key);
  GSTACK_ASSERT(session != nullptr && "the session is not established");
  for (const PccRuleId id : delta.remove) {
    std::erase_if(session->rules, [&](const Rule& rule) { return rule.id == id; });
  }
  for (const PccRule& install : delta.install) {
    auto it = std::find_if(session->rules.begin(), session->rules.end(),
                           [&](const Rule& rule) { return rule.id == install.id; });
    if (it == session->rules.end()) {
      session->rules.push_back({install.id, std::nullopt, {}});
      it = session->rules.end() - 1;
    }
    it->open.push_back(install);
  }
  const FakeCore::DirectCall direct(core_);
  sink_->apply_rules(key, delta);
}

void FakeSmPolicyControl::rule_report(const PduSessionKey& key, const RuleReport& report) {
  core_.record_event("SmPolicyControl.rule_report");
  GSTACK_ASSERT(!report.rules.empty() && "a report without rules");
  report_calls.push_back({key, report});
  // The session or the rule may be gone by now.
  Session* session = find(sessions_, key);
  if (session == nullptr) {
    return;
  }
  for (const PccRuleId id : report.rules) {
    const auto it = std::find_if(session->rules.begin(), session->rules.end(),
                                 [&](const Rule& rule) { return rule.id == id; });
    if (it == session->rules.end()) {
      continue;
    }
    if (report.outcome == RuleOutcome::lost) {
      session->rules.erase(it);
      continue;
    }
    GSTACK_ASSERT(!it->open.empty() && "a second report for one installation");
    // A failed change leaves the old rule in force and has its own outcome (core-network.md 1.3).
    GSTACK_ASSERT((report.outcome != RuleOutcome::allocation_failed || !it->active) &&
                  "the rule is in force: modification_failed");
    GSTACK_ASSERT((report.outcome != RuleOutcome::modification_failed || it->active) &&
                  "the rule is new: allocation_failed");
    if (report.outcome == RuleOutcome::allocated) {
      it->active = it->open.front();
    }
    it->open.pop_front();
    if (!it->active && it->open.empty()) {
      session->rules.erase(it);
    }
  }
}

std::vector<PccRule> FakeSmPolicyControl::active_rules(const PduSessionKey& key) const {
  std::vector<PccRule> active;
  if (const Session* session = find(sessions_, key)) {
    for (const Rule& rule : session->rules) {
      if (rule.active) {
        active.push_back(*rule.active);
      }
    }
  }
  return active;
}

size_t FakeSmPolicyControl::open_rules(const PduSessionKey& key) const {
  const Session* session = find(sessions_, key);
  if (session == nullptr) {
    return 0;
  }
  return static_cast<size_t>(std::count_if(session->rules.begin(), session->rules.end(),
                                           [](const Rule& rule) { return !rule.open.empty(); }));
}

// ---- SmPolicySink ----

FakeSmPolicySink::Session& FakeSmPolicySink::session(const PduSessionKey& key) {
  const auto it = std::find_if(sessions_.begin(), sessions_.end(),
                               [&](const Session& session) { return session.key == key; });
  GSTACK_ASSERT(it != sessions_.end() && "the PDU session does not exist");
  return *it;
}

void FakeSmPolicySink::open_session(const PduSessionKey& key, const SmPolicyContext& context) {
  GSTACK_ASSERT(std::none_of(sessions_.begin(), sessions_.end(),
                             [&](const Session& session) { return session.key == key; }) &&
                "the PDU session exists");
  sessions_.push_back({key, {}, {}});
  if (control_ != nullptr) {
    const FakeCore::DirectCall direct(core_);
    control_->session_established(key, context);
  }
}

void FakeSmPolicySink::close_session(const PduSessionKey& key) {
  const PduSessionKey closed = session(key).key;
  std::erase_if(sessions_, [&](const Session& session) { return session.key == closed; });
  if (control_ != nullptr) {
    const FakeCore::DirectCall direct(core_);
    control_->session_released(closed);
  }
}

std::vector<PccRule> FakeSmPolicySink::rules(const PduSessionKey& key) const {
  std::vector<PccRule> out;
  for (const Session& session : sessions_) {
    if (session.key == key) {
      for (const auto& [id, rule] : session.rules) {
        out.push_back(rule);
      }
    }
  }
  return out;
}

void FakeSmPolicySink::report(const PduSessionKey& key, std::vector<PccRuleId> rules,
                              RuleOutcome outcome) {
  if (rules.empty()) {
    return;
  }
  core_.post([this, key, report = RuleReport{std::move(rules), outcome}] {
    if (control_ != nullptr) {
      control_->rule_report(key, report);
    }
  });
}

void FakeSmPolicySink::apply_rules(const PduSessionKey& key, const PccRuleDelta& delta) {
  core_.record("SmPolicySink.apply_rules");
  GSTACK_ASSERT((!delta.install.empty() || !delta.remove.empty()) && "an empty change");
  apply_calls.push_back({key, delta});
  Session& s = session(key);
  for (const PccRuleId id : delta.remove) {
    // The PCF may not have heard yet that the rule failed or was lost.
    GSTACK_ASSERT(s.known.contains(id.value) && "removal of a rule that was never installed");
    s.rules.erase(id.value);
  }
  std::vector<PccRuleId> allocated;
  std::vector<PccRuleId> not_allocated;
  std::vector<PccRuleId> not_modified;
  for (const PccRule& rule : delta.install) {
    s.known.insert(rule.id.value);
    const bool in_force = s.rules.contains(rule.id.value);
    if (fail_installs) {
      (in_force ? not_modified : not_allocated).push_back(rule.id);
      continue;
    }
    s.rules.insert_or_assign(rule.id.value, rule);
    allocated.push_back(rule.id);
  }
  std::vector<uint8_t> precedences;
  for (const auto& [id, rule] : s.rules) {
    precedences.push_back(rule.precedence);
  }
  std::sort(precedences.begin(), precedences.end());
  GSTACK_ASSERT(std::adjacent_find(precedences.begin(), precedences.end()) == precedences.end() &&
                "two rules of the session have the same precedence");
  report(key, std::move(allocated), RuleOutcome::allocated);
  report(key, std::move(not_allocated), RuleOutcome::allocation_failed);
  report(key, std::move(not_modified), RuleOutcome::modification_failed);
}

void FakeSmPolicySink::lose(const PduSessionKey& key, const std::vector<PccRuleId>& lost) {
  for (const PccRuleId id : lost) {
    const size_t erased = session(key).rules.erase(id.value);
    GSTACK_ASSERT(erased == 1 && "the rule is not in force");
  }
  report(key, lost, RuleOutcome::lost);
}

}  // namespace gstack::core::fakes
