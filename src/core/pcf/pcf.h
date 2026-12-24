#pragma once

#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "core/dia/api.h"
#include "core/pcf/api.h"

namespace gstack::core::pcf {

struct PcfConfig {
  std::string ims_dnn;                                   // the entry of dnns[] with a pcscf
  std::vector<MediaType> media_types{MediaType::audio};  // ims.media_types
};

// Binds the AF sessions of the P-CSCF to IMS PDU sessions and keeps the PCC rules of both in step.
// An AF session ends with remove(), with its PDU session, with link_lost, and with the events that
// make the P-CSCF end the call (allocation_failed, resources_lost); its rules go with it.
// Runs on core-ctrl; no locks.
class Pcf final : public PolicyAuthorization, public SmPolicyControl, public ImsStateSink {
 public:
  Pcf(PcfConfig config, EventQueue& events);
  // The SMF; needed before the first AF session.
  void set_policy_sink(SmPolicySink* sink) { policy_sink_ = sink; }

  // PolicyAuthorization. A refused request changes nothing.
  Result<AppSessionId> create(const AfSession& request) override;
  // `request` describes the whole session: the rules of a component that is missing are removed.
  // The P-CSCF leaves components with port 0 out (ims.md 6.4).
  Result<void> update(AppSessionId id, const AfSession& request) override;
  void remove(AppSessionId id) override;
  void set_event_sink(AfEventSink* sink) override { event_sink_ = sink; }

  // SmPolicyControl
  void session_established(const PduSessionKey& key, const SmPolicyContext& context) override;
  void rule_report(const PduSessionKey& key, const RuleReport& report) override;
  void session_released(const PduSessionKey& key) override;

  // ImsStateSink
  void on_ims_state(ImsState state) override;

 private:
  struct Rule {
    uint32_t component = 0;
    bool rtcp = false;
    PccRule latest;                 // the last version asked for, or `active` after a refusal
    std::optional<PccRule> active;  // the last version that was allocated
    std::deque<PccRule> open;       // versions without a report, in the order sent

    // The version that the SMF has or will have after the changes on their way; null after the
    // refusal of a new rule.
    const PccRule* current() const {
      return !open.empty() ? &open.back() : active ? &*active : nullptr;
    }
  };
  struct AfContext {
    uint32_t ue_ip = 0;
    std::vector<Rule> rules;
  };
  using AfContexts = std::map<uint32_t, AfContext>;

  // Brings the rules of `context` in line with `media`; returns what changes for the SMF.
  Result<PccRuleDelta> plan(uint32_t id, AfContext& context,
                            const std::vector<MediaComponent>& media);
  std::optional<uint8_t> free_precedence(uint32_t id, const AfContext& context) const;
  static bool waits_for_reports(const AfContext& context);
  // Empty while reports are missing or if this one is not about `context`.
  static std::optional<AfEvent> take_report(AfContext& context, const RuleReport& report);
  // Result of all changes once no report is missing any more
  static std::optional<AfEvent> settle(AfContext& context);
  // Reports `event` and ends the AF session if the P-CSCF will end the call for it.
  void conclude(uint32_t id, AfEvent event);
  static void add_removal(const AfContext& context, PccRuleDelta& delta);
  void apply(uint32_t ue_ip, const PccRuleDelta& delta);
  void post(uint32_t id, AfEvent event);

  const PcfConfig config_;
  EventQueue& events_;
  SmPolicySink* policy_sink_ = nullptr;
  AfEventSink* event_sink_ = nullptr;
  std::map<uint32_t, PduSessionKey> pdu_sessions_;  // IMS sessions by UE address
  AfContexts af_sessions_;                          // by AppSessionId
  uint32_t next_session_ = 1;
  uint32_t next_rule_ = 1;
};

}  // namespace gstack::core::pcf
