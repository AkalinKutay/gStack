#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "ran/api/ngap.h"
#include "ran/api/types.h"

// The messages of the procedures in ran-protocols.md 7.2 without ASN.1. Clauses are those of
// TS 38.413 V17.15.0. What RRC gets or gives is in the types of ran/api/ngap.h; the NGAP
// identifiers and the diagnostics stay with NGAP.
namespace gstack::ran::ngap {

using AmfUeId = uint64_t;  // AMF UE NGAP ID, 40 bits
using RanUeId = uint32_t;

// NOLINTBEGIN(cppcoreguidelines-pro-type-member-init): whoever makes one fills in all of it.
struct UeIds {
  AmfUeId amf;
  RanUeId ran;
  friend bool operator==(const UeIds&, const UeIds&) = default;
};

// --- Error reports (9.3.1.3, 10) --------------------------------------------------------------

enum class Procedure : uint8_t {  // 9.4.7
  AmfConfigurationUpdate = 0,
  AmfStatusIndication = 1,
  DownlinkNasTransport = 4,
  ErrorIndication = 9,
  InitialContextSetup = 14,
  InitialUeMessage = 15,
  NasNonDeliveryIndication = 19,
  NgReset = 20,
  NgSetup = 21,
  OverloadStart = 22,
  OverloadStop = 23,
  Paging = 24,
  PduSessionResourceModify = 26,
  PduSessionResourceRelease = 28,
  PduSessionResourceSetup = 29,
  PduSessionResourceNotify = 30,
  RanConfigurationUpdate = 35,
  UeContextModification = 40,
  UeContextRelease = 41,
  UeContextReleaseRequest = 42,
  UeRadioCapabilityCheck = 43,
  UeRadioCapabilityInfoIndication = 44,
  UplinkNasTransport = 46
};
// The orders of these three are those of the ENUMERATED types in 9.4.5 and 9.4.6.
enum class TriggeringMessage : uint8_t { Initiating, SuccessfulOutcome, UnsuccessfulOutcome };
enum class Criticality : uint8_t { Reject, Ignore, Notify };
enum class IeError : uint8_t { NotUnderstood, Missing };

inline constexpr size_t kMaxIeErrors = 256;  // in one report: maxnoofErrors
struct IeDiagnostic {
  uint16_t id;  // ProtocolIE-ID, 9.4.7
  Criticality criticality;
  IeError error;
  friend bool operator==(const IeDiagnostic&, const IeDiagnostic&) = default;
};
struct CriticalityDiagnostics {
  // In an ERROR INDICATION only
  std::optional<Procedure> procedure;
  std::optional<TriggeringMessage> triggering_message;
  std::optional<Criticality> procedure_criticality;
  std::vector<IeDiagnostic> ies;
};

enum class ProtocolCause : uint8_t {  // CauseProtocol, 9.4.5
  TransferSyntaxError,
  AbstractSyntaxErrorReject,
  AbstractSyntaxErrorIgnoreAndNotify,
  MessageNotCompatibleWithReceiverState,
  SemanticError,
  FalselyConstructedMessage,
  Unspecified
};
constexpr NgapCause cause_of(ProtocolCause cause) noexcept {
  return {NgapCause::Group::Protocol, static_cast<uint8_t>(cause)};
}
constexpr NgapCause cause_of(RadioNetworkCause cause) noexcept {
  return {NgapCause::Group::RadioNetwork, static_cast<uint8_t>(cause)};
}
// For an AP ID error (10.6)
inline constexpr NgapCause kUnknownLocalUeNgapId{NgapCause::Group::RadioNetwork, 14};
inline constexpr NgapCause kInconsistentRemoteUeNgapId{NgapCause::Group::RadioNetwork, 15};

// What decode() turned down in a request of the AMF, or has to report. The answer to the request
// takes it along unchanged; encode() joins it with the results of RRC.
struct Findings {
  struct Session {  // is not in the request for RRC
    PduSessionId id;
    NgapCause cause;
    std::vector<IeDiagnostic> ies;
  };
  struct Flow {  // is not in the session for RRC
    PduSessionId session;
    Qfi qfi;
    NgapCause cause;
  };
  std::vector<IeDiagnostic> ies;
  std::vector<Session> sessions;
  std::vector<Flow> flows;
};

// --- Parts of messages ------------------------------------------------------------------------

struct Tai {
  Plmn plmn;
  uint32_t tac;  // 24 bits
};
struct Location {             // User Location Information of an NR cell, 9.3.1.16
  Plmn cell_plmn;             // of the NR CGI: the first PLMN of the cell
  uint64_t nr_cell_identity;  // 36 bits
  Tai tai;                    // with the PLMN that the UE selected (8.6.1.2)
};
struct PlmnSlices {
  Plmn plmn;
  std::vector<Snssai> slices;
};
struct SupportedTa {
  uint32_t tac;  // 24 bits
  std::vector<PlmnSlices> plmns;
};
struct LogicalConnection {  // UE-associated Logical NG-connection Item, 9.3.3.25
  std::optional<AmfUeId> amf;
  std::optional<RanUeId> ran;
  friend bool operator==(const LogicalConnection&, const LogicalConnection&) = default;
};

// --- Both directions --------------------------------------------------------------------------

struct NgReset {
  NgapCause cause;
  std::vector<LogicalConnection> connections;  // empty: the whole NG interface
  Findings findings;
};
struct NgResetAcknowledge {
  std::vector<LogicalConnection> connections;  // in the order of the NG RESET
  Findings findings;  // from the AMF: its report about our NG RESET, elsewhere called `reported`
};
struct ErrorIndication {  // cause or diagnostics must be there (8.7.5.2)
  std::optional<AmfUeId> amf;
  std::optional<RanUeId> ran;
  std::optional<NgapCause> cause;
  std::optional<CriticalityDiagnostics> diagnostics;
};

// --- From the AMF -----------------------------------------------------------------------------
// A cause that the AMF did not give, or that this release does not define, is radioNetwork
// "unspecified". `reported`: the Criticality Diagnostics about the message of the gNB.

struct NgSetupResponse {
  std::string amf_name;
  std::vector<Guami> guamis;
  std::vector<PlmnSlices> plmns;
  std::vector<IeDiagnostic> reported;
};
struct NgSetupFailure {
  NgapCause cause;
  uint8_t time_to_wait_s;  // 0: none
  std::vector<IeDiagnostic> reported;
};
struct RanConfigurationUpdateAcknowledge {
  std::vector<IeDiagnostic> reported;
};
struct RanConfigurationUpdateFailure {
  NgapCause cause;
  uint8_t time_to_wait_s;  // 0: none
  std::vector<IeDiagnostic> reported;
};
struct AmfConfigurationUpdate {  // what is not there stays as it is (8.7.3.2)
  std::optional<std::string> amf_name;
  std::optional<std::vector<Guami>> guamis;
  std::optional<std::vector<PlmnSlices>> plmns;
  Findings findings;
};
struct AmfStatusIndication {
  std::vector<Guami> unavailable;
};
struct OverloadStart {
  Overload overload;
};
struct OverloadStop {};
struct DownlinkNasTransport {
  UeIds ue;
  DownlinkNas request;
  Bytes radio_capability;        // to be stored for the UE; empty: none
  bool radio_capability_wanted;  // answer with UE RADIO CAPABILITY INFO INDICATION (8.6.2.2)
};
struct InitialContextSetupRequest {
  UeIds ue;
  ContextSetupRequest request;
  Findings findings;
};
struct UeContextReleaseCommand {
  AmfUeId amf;
  std::optional<RanUeId> ran;
  NgapCause cause;
  Findings findings;
};
struct UeContextModificationRequest {
  UeIds ue;
  ContextModificationRequest request;
  std::optional<AmfUeId> new_amf_ue_id;  // from now on (8.3.4.2)
  Findings findings;
};
struct PduSessionResourceSetupRequest {
  UeIds ue;
  SessionSetupRequest request;
  Findings findings;
};
struct PduSessionResourceReleaseCommand {
  UeIds ue;
  SessionReleaseCommand request;
  Findings findings;
};
struct PduSessionResourceModifyRequest {
  UeIds ue;
  SessionModifyRequest request;
  std::vector<std::pair<PduSessionId, Snssai>> slices;  // replace the S-NSSAI of the session
  // Listed without QoS parameters: an existing flow stays as it is, a new one cannot be set up.
  std::vector<std::pair<PduSessionId, Qfi>> flows_without_qos;
  Findings findings;
};
struct Paging {
  PagingRequest request;
  std::vector<Tai> areas;  // empty: the AMF gave none
};
struct UeRadioCapabilityCheckRequest {
  UeIds ue;
  CapabilityCheckRequest request;
  Findings findings;
};
using DownlinkMessage =
    std::variant<NgSetupResponse, NgSetupFailure, RanConfigurationUpdateAcknowledge,
                 RanConfigurationUpdateFailure, AmfConfigurationUpdate, NgReset, NgResetAcknowledge,
                 ErrorIndication, AmfStatusIndication, OverloadStart, OverloadStop,
                 DownlinkNasTransport, InitialContextSetupRequest, UeContextReleaseCommand,
                 UeContextModificationRequest, PduSessionResourceSetupRequest,
                 PduSessionResourceReleaseCommand, PduSessionResourceModifyRequest, Paging,
                 UeRadioCapabilityCheckRequest>;

// --- To the AMF -------------------------------------------------------------------------------

struct NgSetupRequest {
  Plmn plmn;
  uint32_t gnb_id;
  uint8_t gnb_id_bits;        // 22-32
  std::string ran_node_name;  // UTF-8; empty: none
  std::vector<SupportedTa> areas;
  uint16_t default_paging_cycle_frames;  // 32, 64, 128 or 256
};
struct RanConfigurationUpdate {  // what is not there stays as it is (8.7.2.2)
  std::string ran_node_name;     // empty: not there
  std::vector<SupportedTa> areas;
  std::optional<uint16_t> default_paging_cycle_frames;
};
struct AmfConfigurationUpdateAcknowledge {
  Findings findings;
};
struct AmfConfigurationUpdateFailure {
  NgapCause cause;
  Findings findings;
};
struct InitialUeMessage {
  RanUeId ran;
  Bytes nas;
  Location location;
  EstablishmentCause cause;
  std::optional<FiveGSTmsi> tmsi;
  bool context_request;  // the AMF shall start an Initial Context Setup (8.6.1.2)
};
struct UplinkNasTransport {
  UeIds ue;
  Bytes nas;
  Location location;
};
struct NasNonDeliveryIndication {
  UeIds ue;
  Bytes nas;
  NgapCause cause;
};
struct InitialContextSetupResponse {
  UeIds ue;
  std::vector<SessionResult> sessions;
  Findings findings;
};
struct InitialContextSetupFailure {
  UeIds ue;
  NgapCause cause;
  std::vector<SessionResult> sessions;  // every session of the request (8.3.1.3), none of them ok
  Findings findings;
};
struct UeContextReleaseRequest {
  UeIds ue;
  NgapCause cause;
  std::vector<PduSessionId> sessions;  // with an active user plane
};
struct UeContextReleaseComplete {
  UeIds ue;
  std::optional<Location> location;
  std::vector<PduSessionId> sessions;
  Findings findings;
};
struct UeContextModificationResponse {
  UeIds ue;
  Findings findings;
};
struct UeContextModificationFailure {
  UeIds ue;
  NgapCause cause;
  Findings findings;
};
struct PduSessionResourceSetupResponse {
  UeIds ue;
  std::vector<SessionResult> sessions;
  std::optional<Location> location;
  Findings findings;
};
struct PduSessionResourceReleaseResponse {
  UeIds ue;
  std::vector<PduSessionId> sessions;
  std::optional<Location> location;
  Findings findings;
};
struct PduSessionResourceModifyResponse {
  UeIds ue;
  std::vector<SessionResult> sessions;
  std::optional<Location> location;
  Findings findings;
};
struct PduSessionResourceNotify {
  UeIds ue;
  std::vector<SessionNotify> sessions;
  std::optional<Location> location;
};
struct UeRadioCapabilityInfoIndication {
  UeIds ue;
  Bytes radio_capability;
};
struct UeRadioCapabilityCheckResponse {
  UeIds ue;
  bool ims_voice_supported;
  Findings findings;
};
// NOLINTEND(cppcoreguidelines-pro-type-member-init)
using UplinkMessage = std::variant<
    NgSetupRequest, RanConfigurationUpdate, AmfConfigurationUpdateAcknowledge,
    AmfConfigurationUpdateFailure, NgReset, NgResetAcknowledge, ErrorIndication, InitialUeMessage,
    UplinkNasTransport, NasNonDeliveryIndication, InitialContextSetupResponse,
    InitialContextSetupFailure, UeContextReleaseRequest, UeContextReleaseComplete,
    UeContextModificationResponse, UeContextModificationFailure, PduSessionResourceSetupResponse,
    PduSessionResourceReleaseResponse, PduSessionResourceModifyResponse, PduSessionResourceNotify,
    UeRadioCapabilityInfoIndication, UeRadioCapabilityCheckResponse>;

}  // namespace gstack::ran::ngap
