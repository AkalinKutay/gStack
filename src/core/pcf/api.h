#pragma once

#include "core/types.h"

namespace gstack::core {

using AppSessionId = Id<struct AppSessionTag, uint32_t>;  // dia maps it to the Diameter Session-Id
// Codes of the Media-Type AVP, TS 29.214 5.3.19, except other: 0xFFFFFFFF there
enum class MediaType : uint8_t {
  audio = 0,
  video = 1,
  data = 2,
  application = 3,
  control = 4,
  text = 5,
  message = 6,
  other = 7
};
// TS 29.214 5.3.7; rate, direction and RTCP are derived from it (core-network.md 6.8).
// The PCF finds the owner of the SDP by its port, not by from_ue, which is only the label.
struct CodecData {
  bool from_ue = false;  // "uplink"
  bool is_answer = false;
  std::string sdp;  // m=, a= and b= lines
};
// IPFilterRule
struct FlowDescription {
  Direction direction = Direction::ul;
  uint8_t protocol = 17;
  Ipv4 src, dst;
  uint16_t src_port = 0, dst_port = 0;  // src_port does not go into the filter
};
struct MediaSubComponent {
  uint32_t flow_number = 0;
  std::vector<FlowDescription> flows;
};
struct MediaComponent {
  uint32_t number = 0;  // position of the m= line
  MediaType type = MediaType::audio;
  std::vector<CodecData> codec_data;
  // Kamailio sends one element: RTP and RTCP together, four FlowDescriptions.
  std::vector<MediaSubComponent> sub_components;
  // RS-Bandwidth and RR-Bandwidth; used if the SDP has no b=RS, b=RR
  std::optional<uint32_t> rs_bps, rr_bps;
};
struct AfSession {
  Ipv4 ue_ip;
  std::string af_application_id;
  std::vector<MediaComponent> media;
};

enum class AfEvent : uint8_t {
  resources_allocated,  // no message
  modification_failed,  // the old rule stays; no message (core-network.md 1.3)
  allocation_failed,    // ASR, INSUFFICIENT_BEARER_RESOURCES
  resources_lost,       // ASR, BEARER_RELEASED
  session_terminated    // the IMS session is gone, or link_lost; ASR, BEARER_RELEASED
};
// PCF to dia
class AfEventSink {
 public:
  virtual ~AfEventSink() = default;
  virtual void on_af_event(AppSessionId, AfEvent) = 0;  // from the EventQueue
};
// Npcf_PolicyAuthorization; called by dia.
// not_found: 5065; permission_denied: 5063; parse_error: 5061
class PolicyAuthorization {
 public:
  virtual ~PolicyAuthorization() = default;
  // Returns when the session is bound, without waiting for the gNB.
  virtual Result<AppSessionId> create(const AfSession&) = 0;
  virtual Result<void> update(AppSessionId, const AfSession&) = 0;
  virtual void remove(AppSessionId) = 0;  // an unknown id is ignored
  virtual void set_event_sink(AfEventSink*) = 0;
};

using PccRuleId = Id<struct PccRuleTag, uint32_t>;
struct GateStatus {
  bool ul_open = true, dl_open = true;
};
// RTP and RTCP have a rule each; with rtcp-mux there is one rule.
struct PccRule {
  PccRuleId id;
  uint8_t precedence = 0;  // unique in the session; the same value in NAS and UPF
  uint8_t five_qi = 1;
  Arp arp;
  BitRates gbr, mbr;
  GateStatus gate;
  SdfFilter ul, dl;
};
struct PccRuleDelta {
  std::vector<PccRule> install;  // new, or replaces the rule with the same id
  std::vector<PccRuleId> remove;
};
enum class RuleOutcome : uint8_t { allocated, allocation_failed, modification_failed, lost };
struct RuleReport {
  std::vector<PccRuleId> rules;
  RuleOutcome outcome = RuleOutcome::allocated;
};
struct SmPolicyContext {
  std::string dnn;
  SNssai snssai;
  Ipv4 ue_ip;
};
// Npcf_SMPolicyControl; SMF to PCF
class SmPolicyControl {
 public:
  virtual ~SmPolicyControl() = default;
  // The record for session binding
  virtual void session_established(const PduSessionKey&, const SmPolicyContext&) = 0;
  virtual void rule_report(const PduSessionKey&, const RuleReport&) = 0;  // from the EventQueue
  // Running AF sessions get session_terminated.
  virtual void session_released(const PduSessionKey&) = 0;
};
// Npcf_SMPolicyControl_UpdateNotify; PCF to SMF
class SmPolicySink {
 public:
  virtual ~SmPolicySink() = default;
  virtual void apply_rules(const PduSessionKey&, const PccRuleDelta&) = 0;  // answer: rule_report
};

}  // namespace gstack::core
