#pragma once

#include "core/types.h"

namespace gstack::core {

// TS 38.413 9.3.1.2; group: position in the CHOICE
struct NgapCause {
  uint8_t group = 0, value = 0;
};
struct FailedFlow {
  Qfi qfi = 0;
  NgapCause cause;
};
// The lists come from the gNB: fill them with try_push_back() and refuse what does not fit;
// push_back() would abort.
using FlowList = StaticVector<Qfi, 8>;
using FailedList = StaticVector<FailedFlow, 8>;

// TS 38.413 9.3.1.103
enum class MaxIntegrityRate : uint8_t { kbps_64, max_ue_rate };
struct IntegrityRates {
  MaxIntegrityRate ul = MaxIntegrityRate::kbps_64, dl = MaxIntegrityRate::kbps_64;
};

// N2 SM information without ASN.1; only amf/ngap knows the NGAP coding.
// SMF to gNB:
struct N2SetupRequest {
  GtpTunnel ul;
  SNssai snssai;
  PduSessionType type = PduSessionType::ipv4;
  BitRates session_ambr;
  UpSecurity security;
  IntegrityRates max_integrity;  // sent unless security.integrity is not_needed
  std::vector<QosFlow> flows;
};
struct N2ModifyRequest {
  std::optional<BitRates> session_ambr;
  std::vector<QosFlow> add_or_modify;
  FailedList release;
};
struct N2ReleaseCommand {
  NgapCause cause;
};
using N2SmRequest = std::variant<N2SetupRequest, N2ModifyRequest, N2ReleaseCommand>;

// gNB to SMF:
struct N2SetupResponse {
  GtpTunnel dl;
  FlowList accepted;
  FailedList failed;
};
// While the session is being established, the answer is the REJECT (#26) with released = true:
// the ACCEPT did not reach the UE (TS 24.501 6.4.1.7 e). Later the session stays.
struct N2SetupFailure {
  NgapCause cause;
};
struct N2ModifyResponse {
  std::optional<GtpTunnel> dl;
  FlowList accepted;
  FailedList failed;
};
// The NAS command did not reach the UE (core-network.md 1.3).
struct N2ModifyFailure {
  NgapCause cause;
};
struct N2ReleaseResponse {};
// The gNB released flows.
struct N2Notify {
  FailedList released;
};
// The gNB released the resources of the session (core-network.md 7.4).
struct N2NotifyReleased {
  NgapCause cause;
};
using N2SmReport = std::variant<N2SetupResponse, N2SetupFailure, N2ModifyResponse, N2ModifyFailure,
                                N2ReleaseResponse, N2Notify, N2NotifyReleased>;

using SmContextRef = Id<struct SmContextTag, uint32_t>;
enum class RequestType : uint8_t { initial = 1, existing = 2 };  // NAS coding
enum class UpAction : uint8_t { none, activate, deactivate };
// The first three keep GBR flows (core-network.md 7.4).
enum class AnReleaseCause : uint8_t { user_inactivity, redirection, new_nas_connection, other };
enum class SmReleaseCause : uint8_t {
  ue_deregistered,
  implicit_deregistration,
  not_in_ue_status,
  replaced
};
enum class N1N2Failure : uint8_t { paging_no_response, nas_not_delivered };

struct CreateSmContext {
  PduSessionKey key;
  SNssai snssai;
  std::string dnn;  // empty: the default DNN of the subscriber
  RequestType request_type = RequestType::initial;
  BytesView n1;  // PDU SESSION ESTABLISHMENT REQUEST
};
// Only the fields that are set are processed.
struct UpdateSmContext {
  BytesView n1;
  std::optional<N2SmReport> n2;
  UpAction up = UpAction::none;
  AnReleaseCause release_cause = AnReleaseCause::other;  // with up = deactivate
};
// The AMF sends it; for a service request it merges the sessions.
struct SmResponse {
  std::optional<Bytes> n1;
  // Empty after up = activate: the SMF does not open the user plane, the AMF sets up nothing.
  std::optional<N2SmRequest> n2;
  bool released = false;  // the context is gone, the SmContextRef is invalid
};
struct CreateSmResponse {
  // Empty: there is no session. response.n1 is the REJECT or, if the message is no correct PDU
  // SESSION ESTABLISHMENT REQUEST, a 5GSM STATUS or empty (TS 24.501 clause 7).
  std::optional<SmContextRef> ref;
  SmResponse response;
};
// Nsmf_PDUSession; called by the AMF
class Smf {
 public:
  virtual ~Smf() = default;
  // The AMF releases an older context of the same key first, with `replaced`.
  virtual CreateSmResponse create_sm_context(const CreateSmContext&) = 0;
  virtual SmResponse update_sm_context(SmContextRef, const UpdateSmContext&) = 0;
  virtual void release_sm_context(SmContextRef, SmReleaseCause) = 0;  // sends nothing to the UE
  // From the EventQueue; the context may be gone.
  virtual void n1n2_failed(SmContextRef, N1N2Failure) = 0;
};

}  // namespace gstack::core
