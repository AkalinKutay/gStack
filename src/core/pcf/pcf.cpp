#include "core/pcf/pcf.h"

#include <algorithm>
#include <bitset>
#include <tuple>
#include <utility>

#include "core/pcf/media_rules.h"

namespace gstack::core::pcf {
namespace {

// core-network.md 2.6; 70 to 99 belong to reflective QoS (TS 29.512 V17.18.0 Table 5.6.2.6-1).
constexpr uint8_t kFirstPrecedence = 10;
constexpr uint8_t kLastPrecedence = 69;
constexpr Arp kArp{2, true, false};  // core-network.md 6.8

// TS 23.003 V17.11.0 9.1: the case of a DNN is not significant.
bool same_dnn(const std::string& a, const std::string& b) {
  const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; };
  return std::equal(a.begin(), a.end(), b.begin(), b.end(),
                    [&](char x, char y) { return lower(x) == lower(y); });
}

auto content(const PccRule& rule) {
  const auto filter = [](const SdfFilter& f) {
    return std::tuple(f.remote_ip.addr, f.protocol, f.remote_port, f.local_port);
  };
  return std::tuple(rule.id.value, rule.precedence, rule.five_qi, rule.arp.priority,
                    rule.arp.can_preempt, rule.arp.preemptable, rule.gbr.dl, rule.gbr.ul,
                    rule.mbr.dl, rule.mbr.ul, rule.gate.ul_open, rule.gate.dl_open, filter(rule.ul),
                    filter(rule.dl));
}
bool same(const PccRule& a, const PccRule& b) { return content(a) == content(b); }

struct Wanted {
  uint32_t component = 0;
  uint8_t five_qi = 0;
  ComponentRules media;
};

const Wanted* find(const std::vector<Wanted>& wanted, uint32_t component) {
  const auto it = std::find_if(wanted.begin(), wanted.end(),
                               [&](const Wanted& w) { return w.component == component; });
  return it != wanted.end() ? &*it : nullptr;
}

Result<std::vector<Wanted>> authorize(const std::vector<MediaComponent>& media, Ipv4 ue_ip,
                                      const std::vector<MediaType>& permitted) {
  std::vector<Wanted> wanted;
  for (const MediaComponent& component : media) {
    if (find(wanted, component.number) != nullptr) {
      return Error{Errc::parse_error, "two media components with the same number"};
    }
    Result<ComponentRules> rules = derive_media_rules(component, ue_ip);
    // A removed stream asks for nothing, so its type does not matter.
    if (rules && !rules.value().unchanged && rules.value().rules.empty()) {
      wanted.push_back({component.number, 0, {}});
      continue;
    }
    const std::optional<uint8_t> qi = five_qi(component.type);
    if (!qi || std::find(permitted.begin(), permitted.end(), component.type) == permitted.end()) {
      return Error{Errc::permission_denied, "media type not permitted"};
    }
    if (!rules) {
      return rules.error();
    }
    wanted.push_back({component.number, *qi, std::move(rules).value()});
  }
  return wanted;
}

}  // namespace

Pcf::Pcf(PcfConfig config, EventQueue& events) : config_(std::move(config)), events_(events) {}

// ---- PolicyAuthorization ----

Result<AppSessionId> Pcf::create(const AfSession& request) {
  if (!pdu_sessions_.contains(request.ue_ip.addr)) {
    return Error{Errc::not_found, "no IMS session with this UE address"};
  }
  const uint32_t id = next_session_;
  AfContext context{request.ue_ip.addr, {}};
  const Result<PccRuleDelta> delta = plan(id, context, request.media);
  if (!delta) {
    return delta.error();
  }
  ++next_session_;
  af_sessions_.emplace(id, std::move(context));
  apply(request.ue_ip.addr, delta.value());
  return AppSessionId{id};
}

Result<void> Pcf::update(AppSessionId id, const AfSession& request) {
  const auto it = af_sessions_.find(id.value);
  if (it == af_sessions_.end()) {
    return Error{Errc::not_found, "unknown AF session"};
  }
  const uint32_t ue_ip = it->second.ue_ip;
  // Framed-IP-Address is optional here (TS 29.214 V17.6.0 5.6.1).
  if (request.ue_ip != Ipv4{} && request.ue_ip != Ipv4{ue_ip}) {
    return Error{Errc::parse_error, "the UE address of an AF session cannot change"};
  }
  AfContext changed = it->second;
  const Result<PccRuleDelta> delta = plan(id.value, changed, request.media);
  if (!delta) {
    return delta.error();
  }
  // The rules that still had a report to come may have been removed just now.
  const std::optional<AfEvent> event =
      waits_for_reports(it->second) ? settle(changed) : std::nullopt;
  it->second = std::move(changed);
  apply(ue_ip, delta.value());
  if (event) {
    conclude(id.value, *event);
  }
  return {};
}

void Pcf::remove(AppSessionId id) {
  const auto ended = af_sessions_.extract(id.value);
  if (!ended.empty()) {
    PccRuleDelta delta;
    add_removal(ended.mapped(), delta);
    apply(ended.mapped().ue_ip, delta);
  }
}

Result<PccRuleDelta> Pcf::plan(uint32_t id, AfContext& context,
                               const std::vector<MediaComponent>& media) {
  const Result<std::vector<Wanted>> wanted = authorize(media, {context.ue_ip}, config_.media_types);
  if (!wanted) {
    return wanted.error();
  }
  PccRuleDelta delta;
  // Removals first: their precedence values are free again.
  std::erase_if(context.rules, [&](const Rule& rule) {
    const Wanted* component = find(wanted.value(), rule.component);
    if (component != nullptr &&
        (component->media.unchanged ||
         std::any_of(component->media.rules.begin(), component->media.rules.end(),
                     [&](const MediaRule& media_rule) { return media_rule.rtcp == rule.rtcp; }))) {
      return false;
    }
    if (rule.current() != nullptr) {
      delta.remove.push_back(rule.latest.id);
    }
    return true;
  });
  for (const Wanted& component : wanted.value()) {
    for (const MediaRule& media_rule : component.media.rules) {
      auto rule = std::find_if(context.rules.begin(), context.rules.end(), [&](const Rule& r) {
        return r.component == component.component && r.rtcp == media_rule.rtcp;
      });
      PccRule next;
      if (rule != context.rules.end()) {
        next = rule->latest;
      } else {
        const std::optional<uint8_t> precedence = free_precedence(id, context);
        if (!precedence) {
          return Error{Errc::permission_denied, "too many media flows in the IMS session"};
        }
        next.id = {next_rule_++};
        next.precedence = *precedence;
        context.rules.push_back({component.component, media_rule.rtcp, next, std::nullopt, {}});
        rule = context.rules.end() - 1;
      }
      next.five_qi = component.five_qi;
      next.arp = kArp;
      next.gbr = next.mbr = media_rule.rate;
      next.gate = media_rule.gate;
      next.ul = media_rule.ul;
      next.dl = media_rule.dl;
      // The P-CSCF repeats itself with every SDP answer (ims.md 3.2). `latest` may be refused.
      const PccRule* current = rule->current();
      if (current == nullptr || !same(next, *current)) {
        rule->open.push_back(next);
        delta.install.push_back(next);
      }
      rule->latest = next;
    }
  }
  return delta;
}

std::optional<uint8_t> Pcf::free_precedence(uint32_t id, const AfContext& context) const {
  std::bitset<256> used;
  const auto mark = [&](const AfContext& marked) {
    for (const Rule& rule : marked.rules) {
      used.set(rule.latest.precedence);
    }
  };
  mark(context);
  for (const auto& [other_id, other] : af_sessions_) {
    if (other_id != id && other.ue_ip == context.ue_ip) {
      mark(other);
    }
  }
  for (uint8_t value = kFirstPrecedence; value <= kLastPrecedence; ++value) {
    if (!used.test(value)) {
      return value;
    }
  }
  return std::nullopt;
}

// ---- SmPolicyControl ----

void Pcf::session_established(const PduSessionKey& key, const SmPolicyContext& context) {
  if (!same_dnn(context.dnn, config_.ims_dnn)) {
    return;
  }
  GSTACK_ASSERT(std::none_of(pdu_sessions_.begin(), pdu_sessions_.end(),
                             [&](const auto& session) { return session.second == key; }) &&
                "the session is established already");
  const bool added = pdu_sessions_.emplace(context.ue_ip.addr, key).second;
  GSTACK_ASSERT(added && "two IMS sessions with one UE address");
}

void Pcf::rule_report(const PduSessionKey&, const RuleReport& report) {
  // Rule ids are unique in the PCF; the rules of an AF session that has ended are not found.
  std::vector<std::pair<uint32_t, AfEvent>> results;
  for (auto& [id, context] : af_sessions_) {
    if (const std::optional<AfEvent> event = take_report(context, report)) {
      results.emplace_back(id, *event);
    }
  }
  for (const auto& [id, event] : results) {
    conclude(id, event);
  }
}

bool Pcf::waits_for_reports(const AfContext& context) {
  return std::any_of(context.rules.begin(), context.rules.end(),
                     [](const Rule& rule) { return !rule.open.empty(); });
}

std::optional<AfEvent> Pcf::take_report(AfContext& context, const RuleReport& report) {
  const bool lost = report.outcome == RuleOutcome::lost;
  bool concerned = false;
  for (Rule& rule : context.rules) {
    if (std::find(report.rules.begin(), report.rules.end(), rule.latest.id) == report.rules.end()) {
      continue;
    }
    if (lost) {
      rule.active.reset();
      concerned = true;
    } else if (!rule.open.empty()) {
      if (report.outcome == RuleOutcome::allocated) {
        rule.active = rule.open.front();
      }
      rule.open.pop_front();
      concerned = true;
    }
  }
  if (!concerned) {
    return std::nullopt;
  }
  // A lost rule may still have a change in the queue of the SMF, which brings it back: current() is
  // not null then, and the end of the AF session removes the rule.
  return lost ? AfEvent::resources_lost : settle(context);
}

std::optional<AfEvent> Pcf::settle(AfContext& context) {
  if (context.rules.empty() || waits_for_reports(context)) {
    return std::nullopt;
  }
  if (std::all_of(context.rules.begin(), context.rules.end(), [](const Rule& rule) {
        return rule.active && same(*rule.active, rule.latest);
      })) {
    return AfEvent::resources_allocated;
  }
  // A refused change leaves the rule as it was (TS 29.512 V17.18.0 4.2.4.15).
  std::erase_if(context.rules, [](const Rule& rule) { return !rule.active; });
  for (Rule& rule : context.rules) {
    rule.latest = *rule.active;
  }
  return context.rules.empty() ? AfEvent::allocation_failed : AfEvent::modification_failed;
}

void Pcf::session_released(const PduSessionKey& key) {
  const auto session = std::find_if(pdu_sessions_.begin(), pdu_sessions_.end(),
                                    [&](const auto& entry) { return entry.second == key; });
  if (session == pdu_sessions_.end()) {
    return;
  }
  const uint32_t ue_ip = session->first;
  pdu_sessions_.erase(session);
  std::erase_if(af_sessions_, [&](const auto& entry) {
    if (entry.second.ue_ip != ue_ip) {
      return false;
    }
    post(entry.first, AfEvent::session_terminated);
    return true;
  });
}

// ---- ImsStateSink ----

void Pcf::on_ims_state(ImsState state) {
  if (state != ImsState::link_lost) {
    return;
  }
  std::map<uint32_t, PccRuleDelta> removals;
  for (const auto& [id, context] : std::exchange(af_sessions_, {})) {
    add_removal(context, removals[context.ue_ip]);
    post(id, AfEvent::session_terminated);
  }
  for (const auto& [ue_ip, delta] : removals) {
    apply(ue_ip, delta);
  }
}

// ---- Towards SMF and dia ----

void Pcf::add_removal(const AfContext& context, PccRuleDelta& delta) {
  for (const Rule& rule : context.rules) {
    if (rule.current() != nullptr) {
      delta.remove.push_back(rule.latest.id);
    }
  }
}

void Pcf::apply(uint32_t ue_ip, const PccRuleDelta& delta) {
  const auto session = pdu_sessions_.find(ue_ip);
  if (session == pdu_sessions_.end() || (delta.install.empty() && delta.remove.empty())) {
    return;
  }
  GSTACK_ASSERT(policy_sink_ != nullptr && "set_policy_sink() first");
  const PduSessionKey key = session->second;  // the SMF may release the session meanwhile
  policy_sink_->apply_rules(key, delta);
}

void Pcf::conclude(uint32_t id, AfEvent event) {
  if (event == AfEvent::allocation_failed || event == AfEvent::resources_lost) {
    remove({id});
  }
  post(id, event);
}

void Pcf::post(uint32_t id, AfEvent event) {
  events_.post([this, id, event] {
    if (event_sink_ != nullptr) {
      event_sink_->on_af_event({id}, event);
    }
  });
}

}  // namespace gstack::core::pcf
