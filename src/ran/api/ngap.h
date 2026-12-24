#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <utility>
#include <variant>
#include <vector>

#include "ran/api/types.h"
#include "ran/api/ue_config.h"

// What RRC and NGAP tell each other (ran-protocols.md 10.3). Both run in ran-cp, which may
// allocate. RRC knows a UE by its UeKey only; the NGAP identifiers stay in ngap/proc, criticality
// and CriticalityDiagnostics (7.2) in ngap/codec.
namespace gstack::ran {

using Bytes = std::vector<uint8_t>;

// The fields have no default values: whoever makes one of these fills in all of it.
// NOLINTBEGIN(cppcoreguidelines-pro-type-member-init)
struct Guami {
  Plmn plmn;
  uint8_t region;
  uint16_t set;
  uint8_t pointer;
};
struct FiveGSTmsi {
  uint16_t amf_set;
  uint8_t amf_pointer;
  uint32_t tmsi;
};
struct NgapCause {  // TS 38.413 V17.15.0 9.3.1.2
  enum class Group : uint8_t { RadioNetwork, Transport, Nas, Protocol, Misc } group;
  uint8_t value;  // place in the ENUMERATED of the group, 9.4.5
};
enum class RadioNetworkCause : uint8_t {  // CauseRadioNetwork, those the gNB makes itself
  Unspecified = 0,
  ReleaseDueToNgranReason = 3,
  UserInactivity = 20,
  RadioConnectionWithUeLost = 21,
  RadioResourcesNotAvailable = 22,
  InvalidQosCombination = 23,
  FailureInRadioInterfaceProcedure = 24,
  UnknownPduSessionId = 26,
  UnknownQosFlowId = 27,
  MultiplePduSessionIdInstances = 28,
  MultipleQosFlowIdInstances = 29,
  AlgorithmsNotSupported = 30,
  NotSupported5qi = 34,
  UpIntegrityNotPossible = 37,
  UpConfidentialityNotPossible = 38,
  SliceNotSupported = 39,
  ReleaseDueToPreemption = 46
};
enum class EstablishmentCause : uint8_t {  // the same order in RRC and NGAP
  Emergency,
  HighPriorityAccess,
  MtAccess,
  MoSignalling,
  MoData,
  MoVoiceCall,
  MoVideoCall,
  MoSms,
  MpsPriorityAccess,
  McsPriorityAccess
};
enum class PduSessionType : uint8_t { Ipv4, Ipv6, Ipv4v6 };
enum class UpPolicy : uint8_t { Required, Preferred, NotNeeded };
struct Ambr {
  uint64_t dl, ul;  // bit/s
};
struct UeSecurityCapabilities {
  uint16_t nea_mask, nia_mask;  // NGAP bit string: the most significant bit is NEA1 / NIA1
};
struct SecurityPolicy {
  UpPolicy integrity, confidentiality;
  uint32_t max_integrity_kbps_ul, max_integrity_kbps_dl;  // 0: the maximum rate of the UE
};
struct Arp {
  uint8_t priority;
  bool can_preempt, preemptable;
};
struct QosFlowSetup {
  Qfi qfi;
  FlowQos qos;
  Arp arp;
};
struct QosFlowCause {
  Qfi qfi;
  NgapCause cause;
};
struct SessionSetup {
  PduSessionId id;
  Snssai snssai;
  PduSessionType type;
  GtpTunnel ul;
  std::optional<Ambr> ambr;
  std::optional<SecurityPolicy> security;
  std::vector<QosFlowSetup> flows;
  Bytes nas;
};
struct SessionModify {
  PduSessionId id;
  std::optional<Ambr> ambr;
  std::optional<GtpTunnel> ul;
  std::optional<SecurityPolicy> security;
  std::vector<QosFlowSetup> add_or_modify;
  std::vector<QosFlowCause> release;
  Bytes nas;
};
struct SessionRelease {
  PduSessionId id;
  NgapCause cause;
};

// --- NGAP -> RRC ------------------------------------------------------------------------------

struct AmfAvailable {  // NG Setup or AMF Configuration Update
  Guami guami;
  std::vector<Snssai> slices;
};
struct AmfLost {
  bool release_all;  // true: SCTP is down; false: AMF Status Indication
};
struct Overload {
  bool active;
  uint8_t action;  // place in OverloadAction, TS 38.413 9.4.5; 0xFF: none
  uint8_t reduction_percent;
};
struct PagingRequest {
  FiveGSTmsi tmsi;
  uint16_t cycle_frames;  // 0: only the value of the cell
  uint8_t priority;       // 0: none
};
struct DownlinkNas {
  Bytes nas;
  std::optional<Ambr> ue_ambr;
};
struct ContextSetupRequest {
  Guami guami;
  UeSecurityCapabilities security;
  std::array<uint8_t, 32> k_gnb;
  std::optional<Ambr> ue_ambr;
  std::vector<SessionSetup> sessions;
  Bytes nas, radio_capability;
};
struct ContextModificationRequest {
  std::optional<std::array<uint8_t, 32>> k_gnb;
  std::optional<Ambr> ue_ambr;
  std::optional<UeSecurityCapabilities> security;
  std::optional<Guami> new_guami;
};
struct ContextReleaseCommand {
  NgapCause cause;
};
struct SessionSetupRequest {
  std::vector<SessionSetup> sessions;
  std::optional<Ambr> ue_ambr;
  Bytes nas;
};
struct SessionModifyRequest {
  std::vector<SessionModify> sessions;
};
struct SessionReleaseCommand {
  std::vector<SessionRelease> sessions;
  Bytes nas;
};
struct CapabilityCheckRequest {
  Bytes radio_capability;  // empty: use what came from the UE (6.8.4)
};
struct ResetUes {  // NG Reset
  bool all;        // the whole NG interface; ues is empty then
  // Also empty if NGAP knows none of the connections that a partial reset names.
  std::vector<UeKey> ues;
  NgapCause cause;
};
struct NgapToRrc {
  UeKey ue;  // kNoUe if the message is not about a UE
  std::variant<AmfAvailable, AmfLost, Overload, PagingRequest, DownlinkNas, ContextSetupRequest,
               ContextModificationRequest, ContextReleaseCommand, SessionSetupRequest,
               SessionModifyRequest, SessionReleaseCommand, CapabilityCheckRequest, ResetUes>
      msg;
};

// --- RRC -> NGAP ------------------------------------------------------------------------------

struct InitialUeInfo {
  UeKey ue;
  Bytes nas;
  EstablishmentCause cause;
  Plmn selected_plmn;
  std::optional<FiveGSTmsi> tmsi;
  std::optional<uint16_t> amf_set;  // from registeredAMF
};
struct SessionResult {  // of a setup or a modification
  PduSessionId id;
  bool ok;
  NgapCause cause;  // only if not ok
  GtpTunnel dl;     // setup only, with the next three
  bool security_reported, integrity_on, confidentiality_on;
  std::vector<Qfi> flows;
  std::vector<QosFlowCause> failed;
};
struct ContextSetupResult {
  UeKey ue;
  bool ok;
  NgapCause cause;
  std::vector<SessionResult> sessions;
};
struct ContextModificationResult {
  UeKey ue;
  bool ok;
  NgapCause cause;
};
struct SessionSetupResult {
  UeKey ue;
  std::vector<SessionResult> sessions;
};
struct SessionModifyResult {
  UeKey ue;
  std::vector<SessionResult> sessions;
};
struct SessionReleaseResult {
  UeKey ue;
  std::vector<PduSessionId> sessions;
};
struct SessionNotify {  // of one PDU session (2.4.1, 6.8.3)
  UeKey ue;
  PduSessionId id;
  std::vector<std::pair<Qfi, bool>> flows;  // true: fulfilled
  std::vector<QosFlowCause> released;
  std::optional<NgapCause> session_released;
};
// NOLINTEND(cppcoreguidelines-pro-type-member-init)

}  // namespace gstack::ran
