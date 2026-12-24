#include <INTEGER.h>
#include <ngap_AMFConfigurationUpdate.h>
#include <ngap_AMFStatusIndication.h>
#include <ngap_DownlinkNASTransport.h>
#include <ngap_ErrorIndication.h>
#include <ngap_HandoverRequest.h>
#include <ngap_InitialContextSetupRequest.h>
#include <ngap_InitiatingMessage.h>
#include <ngap_NGAP-PDU.h>
#include <ngap_NGReset.h>
#include <ngap_NGResetAcknowledge.h>
#include <ngap_NGSetupFailure.h>
#include <ngap_NGSetupResponse.h>
#include <ngap_OverloadStart.h>
#include <ngap_OverloadStop.h>
#include <ngap_PDUSessionResourceModifyItemModReq.h>
#include <ngap_PDUSessionResourceModifyListModReq.h>
#include <ngap_PDUSessionResourceModifyRequest.h>
#include <ngap_PDUSessionResourceReleaseCommand.h>
#include <ngap_PDUSessionResourceReleaseCommandTransfer.h>
#include <ngap_PDUSessionResourceSetupItemCxtReq.h>
#include <ngap_PDUSessionResourceSetupItemSUReq.h>
#include <ngap_PDUSessionResourceSetupListCxtReq.h>
#include <ngap_PDUSessionResourceSetupListSUReq.h>
#include <ngap_PDUSessionResourceSetupRequest.h>
#include <ngap_PDUSessionResourceToReleaseItemRelCmd.h>
#include <ngap_PDUSessionResourceToReleaseListRelCmd.h>
#include <ngap_Paging.h>
#include <ngap_ProtocolExtensionContainer.h>
#include <ngap_ProtocolIE-Container.h>
#include <ngap_ProtocolIE-Field.h>
#include <ngap_RANConfigurationUpdateAcknowledge.h>
#include <ngap_RANConfigurationUpdateFailure.h>
#include <ngap_RerouteNASRequest.h>
#include <ngap_ResetType.h>
#include <ngap_SuccessfulOutcome.h>
#include <ngap_TAIListForPaging.h>
#include <ngap_TAIListForPagingItem.h>
#include <ngap_UE-NGAP-ID-pair.h>
#include <ngap_UE-NGAP-IDs.h>
#include <ngap_UE-associatedLogicalNG-connectionItem.h>
#include <ngap_UE-associatedLogicalNG-connectionList.h>
#include <ngap_UEContextModificationRequest.h>
#include <ngap_UEContextReleaseCommand.h>
#include <ngap_UEPagingIdentity.h>
#include <ngap_UERadioCapabilityCheckRequest.h>
#include <ngap_UnavailableGUAMIItem.h>
#include <ngap_UnavailableGUAMIList.h>
#include <ngap_UnsuccessfulOutcome.h>

#include <algorithm>
#include <array>
#include <optional>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "common/asn1/ngap_envelope.h"
#include "ran/ngap/codec/codec.h"
#include "ran/ngap/codec/reader.h"
#include "ran/ngap/codec/transfers.h"

namespace gstack::ran::ngap {
namespace {

constexpr auto kReject = Criticality::Reject;
constexpr auto kIgnore = Criticality::Ignore;
constexpr NgapCause kUnspecified = cause_of(RadioNetworkCause::Unspecified);

template <class List>
size_t count(const List& list, ngap_PDUSessionID_t id) {
  const auto sessions = items(list);
  return static_cast<size_t>(std::count_if(sessions.begin(), sessions.end(), [&](const auto* item) {
    return item->pDUSessionID == id;
  }));
}

std::string text(const OCTET_STRING_t& in) {
  return {reinterpret_cast<const char*>(in.buf), in.size};
}

bool security_key(const ngap_SecurityKey_t& in, std::array<uint8_t, 32>& out) {
  GSTACK_ASSERT(in.size == out.size());
  std::copy_n(in.buf, out.size(), out.begin());
  return true;
}

// Turns one decoded message into its form without ASN.1 and applies TS 38.413 V17.15.0 10.3 to it.
class Decoder {
 public:
  Decoder(const asn1::UnknownValues& unknown, Received& out) noexcept
      : read_(unknown, faults_), out_(out) {}

  void initiating(const ngap_InitiatingMessage_t& in);
  void successful(const ngap_SuccessfulOutcome_t& in);
  void unsuccessful(const ngap_UnsuccessfulOutcome_t& in);

 private:
  void read(const ngap_NGSetupResponse_t& in);
  void read(const ngap_NGSetupFailure_t& in);
  void read(const ngap_RANConfigurationUpdateAcknowledge_t& in);
  void read(const ngap_RANConfigurationUpdateFailure_t& in);
  void read(const ngap_AMFConfigurationUpdate_t& in);
  void read(const ngap_AMFStatusIndication_t& in);
  void read(const ngap_OverloadStart_t& in);
  void read(const ngap_OverloadStop_t& in);
  void read(const ngap_NGReset_t& in);
  void read(const ngap_NGResetAcknowledge_t& in);
  void read(const ngap_ErrorIndication_t& in);
  void read(const ngap_DownlinkNASTransport_t& in);
  void read(const ngap_InitialContextSetupRequest_t& in);
  void read(const ngap_UEContextReleaseCommand_t& in);
  void read(const ngap_UEContextModificationRequest_t& in);
  void read(const ngap_PDUSessionResourceSetupRequest_t& in);
  void read(const ngap_PDUSessionResourceReleaseCommand_t& in);
  void read(const ngap_PDUSessionResourceModifyRequest_t& in);
  void read(const ngap_Paging_t& in);
  void read(const ngap_UERadioCapabilityCheckRequest_t& in);

  // For a message whose procedure the gNB does not have.
  template <class Message>
  void find_ue(const Message& in);

  template <class Failure, class Present, class Container>
  void read_setup_failure(const Container& in, Present unknown);

  // read_ies() for a message about one UE; `mandatory` and `read` do not have the two identifiers.
  template <class Container, class Present, class Read>
  void read_ue_ies(const Container& container, Present unknown, std::vector<MandatoryIe> mandatory,
                   Read&& read);

  bool amf_id(const ngap_AMF_UE_NGAP_ID_t& in, std::optional<AmfUeId>& out);
  bool ran_id(const ngap_RAN_UE_NGAP_ID_t& in, std::optional<RanUeId>& out);
  bool ue_ids(const ngap_UE_NGAP_IDs_t& in);
  bool connections(const ngap_UE_associatedLogicalNG_connectionList_t& in,
                   std::vector<LogicalConnection>& out);
  bool reset_type(const ngap_ResetType_t& in, std::vector<LogicalConnection>& out);
  bool reported(const ngap_CriticalityDiagnostics_t& in, std::vector<IeDiagnostic>& out);

  // `nas` returns the NAS PDU of an item.
  template <class List, class Nas>
  void sessions(const List& in, Nas&& nas, std::vector<SessionSetup>& out);
  void sessions(const ngap_PDUSessionResourceModifyListModReq_t& in,
                PduSessionResourceModifyRequest& out);
  bool sessions(const ngap_PDUSessionResourceToReleaseListRelCmd_t& in,
                std::vector<SessionRelease>& out);
  bool refuse(PduSessionId id, size_t times, std::optional<Findings::Session> refused);

  // Decides what becomes of the message now that all of it was read.
  template <class Message>
  void finish(Message message);
  template <class Message>
  UplinkMessage refusal(const Message& message) const;
  ErrorIndication error_indication() const;

  Faults faults_;
  Reader read_;
  Received& out_;
  TransferNotes notes_;
};

// --- Outcome of a message ---------------------------------------------------------------------

ErrorIndication Decoder::error_indication() const {
  const Received::Header& header = *out_.header;
  return {out_.amf_ue_id, out_.ran_ue_id, faults_.cause(),
          CriticalityDiagnostics{header.procedure, header.type, header.criticality,
                                 faults_.reported()}};
}

// The failure message of the procedure, if it has one and the message told what that needs.
template <class Message>
UplinkMessage Decoder::refusal(const Message& message) const {
  Findings findings{faults_.reported(), {}, {}};
  if constexpr (std::is_same_v<Message, AmfConfigurationUpdate>) {
    return AmfConfigurationUpdateFailure{faults_.cause(), std::move(findings)};
  }
  if (out_.amf_ue_id && out_.ran_ue_id) {
    const UeIds ue{*out_.amf_ue_id, *out_.ran_ue_id};
    if constexpr (std::is_same_v<Message, UeContextModificationRequest>) {
      return UeContextModificationFailure{ue, faults_.cause(), std::move(findings)};
    }
    if constexpr (std::is_same_v<Message, InitialContextSetupRequest>) {
      // 8.3.1.3: every session of the request has failed.
      findings.sessions = notes_.findings.sessions;
      for (const SessionSetup& session : message.request.sessions) {
        findings.sessions.push_back({session.id, faults_.cause(), {}});
      }
      return InitialContextSetupFailure{ue, faults_.cause(), {}, std::move(findings)};
    }
  }
  return error_indication();
}

template <class Message>
void Decoder::finish(Message message) {
  const bool initiating = out_.header->type == TriggeringMessage::Initiating;
  out_.ignored = faults_.ignored();
  out_.ignored.insert(out_.ignored.end(), notes_.ignored.begin(), notes_.ignored.end());
  if (faults_.rejected()) {
    // A bad outcome is handled locally (10.3.4.2).
    if (initiating) out_.reply = refusal(message);
    return;
  }
  bool in_answer = false;
  if constexpr (requires { message.findings; }) {
    if (initiating) {
      auto& ies = notes_.findings.ies;
      ies.insert(ies.begin(), faults_.reported().begin(), faults_.reported().end());
      message.findings = std::move(notes_.findings);
      in_answer = true;
    }
  }
  if (!in_answer && !faults_.reported().empty()) out_.reply = error_indication();
  if constexpr (requires { message.ue; }) message.ue = {*out_.amf_ue_id, *out_.ran_ue_id};
  out_.message = std::move(message);
}

template <class Message>
void Decoder::find_ue(const Message& in) {
  for (const auto* ie : items(in.protocolIEs)) {
    if (ie->id == ngap_ProtocolIE_ID_id_AMF_UE_NGAP_ID) {
      amf_id(*ie->value.choice.AMF_UE_NGAP_ID, out_.amf_ue_id);
    }
    if constexpr (requires { ie->value.choice.RAN_UE_NGAP_ID; }) {
      if (ie->id == ngap_ProtocolIE_ID_id_RAN_UE_NGAP_ID) {
        ran_id(*ie->value.choice.RAN_UE_NGAP_ID, out_.ran_ue_id);
      }
    }
  }
}

// --- Parts ------------------------------------------------------------------------------------

template <class Container, class Present, class Read>
void Decoder::read_ue_ies(const Container& container, Present unknown,
                          std::vector<MandatoryIe> mandatory, Read&& read) {
  mandatory.push_back({ngap_ProtocolIE_ID_id_AMF_UE_NGAP_ID, kReject});
  mandatory.push_back({ngap_ProtocolIE_ID_id_RAN_UE_NGAP_ID, kReject});
  read_ies(container, unknown, mandatory, faults_, [&](const auto& ie) {
    switch (ie.id) {
      case ngap_ProtocolIE_ID_id_AMF_UE_NGAP_ID:
        return amf_id(*ie.value.choice.AMF_UE_NGAP_ID, out_.amf_ue_id);
      case ngap_ProtocolIE_ID_id_RAN_UE_NGAP_ID:
        return ran_id(*ie.value.choice.RAN_UE_NGAP_ID, out_.ran_ue_id);
      default:
        return read(ie);
    }
  });
}

bool Decoder::amf_id(const ngap_AMF_UE_NGAP_ID_t& in, std::optional<AmfUeId>& out) {
  AmfUeId id = 0;
  if (asn_INTEGER2uint64(&in, &id) != 0) return false;
  out = id;
  return true;
}

bool Decoder::ran_id(const ngap_RAN_UE_NGAP_ID_t& in, std::optional<RanUeId>& out) {
  out = static_cast<RanUeId>(in);
  return true;
}

bool Decoder::ue_ids(const ngap_UE_NGAP_IDs_t& in) {
  switch (in.present) {
    case ngap_UE_NGAP_IDs_PR_uE_NGAP_ID_pair:
      read_.extensions(in.choice.uE_NGAP_ID_pair->iE_Extensions);
      return amf_id(in.choice.uE_NGAP_ID_pair->aMF_UE_NGAP_ID, out_.amf_ue_id) &&
             ran_id(in.choice.uE_NGAP_ID_pair->rAN_UE_NGAP_ID, out_.ran_ue_id);
    case ngap_UE_NGAP_IDs_PR_aMF_UE_NGAP_ID:
      return amf_id(in.choice.aMF_UE_NGAP_ID, out_.amf_ue_id);
    case ngap_UE_NGAP_IDs_PR_choice_Extensions:
      return read_.choice_extension(*in.choice.choice_Extensions);
    default:
      return false;
  }
}

bool Decoder::connections(const ngap_UE_associatedLogicalNG_connectionList_t& in,
                          std::vector<LogicalConnection>& out) {
  out.clear();
  for (const auto* item : items(in)) {
    read_.extensions(item->iE_Extensions);
    LogicalConnection& connection = out.emplace_back();
    if (item->aMF_UE_NGAP_ID != nullptr && !amf_id(*item->aMF_UE_NGAP_ID, connection.amf)) {
      return false;
    }
    if (item->rAN_UE_NGAP_ID != nullptr) ran_id(*item->rAN_UE_NGAP_ID, connection.ran);
  }
  return true;
}

bool Decoder::reset_type(const ngap_ResetType_t& in, std::vector<LogicalConnection>& out) {
  switch (in.present) {
    case ngap_ResetType_PR_nG_Interface:
      return read_.known(in.choice.nG_Interface);
    case ngap_ResetType_PR_partOfNG_Interface:
      return connections(*in.choice.partOfNG_Interface, out);
    case ngap_ResetType_PR_choice_Extensions:
      return read_.choice_extension(*in.choice.choice_Extensions);
    default:
      return false;
  }
}

bool Decoder::reported(const ngap_CriticalityDiagnostics_t& in, std::vector<IeDiagnostic>& out) {
  CriticalityDiagnostics diagnostics;
  if (!read_.diagnostics(in, diagnostics)) return false;
  out = std::move(diagnostics.ies);
  return true;
}

// Whether a session that was read is to be refused: `refused` comes from its transfer, `times` says
// how often its ID is in the list. All sessions with the same ID fail (8.2.1.4, 8.2.3.4) and are
// reported once, with an error of 10.3 rather than with the repetition.
bool Decoder::refuse(PduSessionId id, size_t times, std::optional<Findings::Session> refused) {
  const auto is_syntax_error = [](const Findings::Session& session) {
    return session.cause.group == NgapCause::Group::Protocol;
  };
  if (times > 1 && !(refused && is_syntax_error(*refused))) {
    refused = {id, cause_of(RadioNetworkCause::MultiplePduSessionIdInstances), {}};
  }
  if (!refused) return false;
  std::erase_if(notes_.findings.flows,
                [&](const Findings::Flow& flow) { return flow.session == id; });
  auto& sessions = notes_.findings.sessions;
  const auto other = std::find_if(sessions.begin(), sessions.end(),
                                  [&](const Findings::Session& entry) { return entry.id == id; });
  if (other == sessions.end()) {
    sessions.push_back(std::move(*refused));
  } else if (!is_syntax_error(*other)) {
    *other = std::move(*refused);
  }
  return true;
}

template <class List, class Nas>
void Decoder::sessions(const List& in, Nas&& nas, std::vector<SessionSetup>& out) {
  out.clear();
  notes_ = {};
  for (const auto* item : items(in)) {
    read_.extensions(item->iE_Extensions);
    SessionSetup session{};
    session.id = static_cast<PduSessionId>(item->pDUSessionID);
    read_.snssai(item->s_NSSAI, session.snssai);
    if (const auto* pdu = nas(*item); pdu != nullptr) session.nas = octets(*pdu);
    auto refused = read_transfer(item->pDUSessionResourceSetupRequestTransfer, session, notes_);
    if (!refuse(session.id, count(in, item->pDUSessionID), std::move(refused))) {
      out.push_back(std::move(session));
    }
  }
}

void Decoder::sessions(const ngap_PDUSessionResourceModifyListModReq_t& in,
                       PduSessionResourceModifyRequest& out) {
  out.request.sessions.clear();
  notes_ = {};
  for (const auto* item : items(in)) {
    SessionModify session{};
    session.id = static_cast<PduSessionId>(item->pDUSessionID);
    std::optional<Snssai> slice;
    read_.extensions(item->iE_Extensions, {ngap_ProtocolIE_ID_id_S_NSSAI});
    if (item->iE_Extensions != nullptr) {
      for (const auto* ie : items(*item->iE_Extensions)) {
        if (ie->id == ngap_ProtocolIE_ID_id_S_NSSAI) {
          read_.snssai(*ie->extensionValue.choice.S_NSSAI, slice.emplace());
        }
      }
    }
    if (item->nAS_PDU != nullptr) session.nas = octets(*item->nAS_PDU);
    std::vector<Qfi> without_qos;
    auto refused =
        read_transfer(item->pDUSessionResourceModifyRequestTransfer, session, without_qos, notes_);
    if (refuse(session.id, count(in, item->pDUSessionID), std::move(refused))) continue;
    if (slice) out.slices.emplace_back(session.id, *slice);
    for (const Qfi qfi : without_qos) out.flows_without_qos.emplace_back(session.id, qfi);
    out.request.sessions.push_back(std::move(session));
  }
}

// The answer cannot refuse one session, so what is wrong in a transfer counts for the message.
bool Decoder::sessions(const ngap_PDUSessionResourceToReleaseListRelCmd_t& in,
                       std::vector<SessionRelease>& out) {
  out.clear();
  for (const auto* item : items(in)) {
    read_.extensions(item->iE_Extensions);
    SessionRelease session{static_cast<PduSessionId>(item->pDUSessionID), kUnspecified};
    const auto& contents = item->pDUSessionResourceReleaseCommandTransfer;
    asn1::UnknownValues unknown;
    const auto transfer = asn1::decode_aper<ngap_PDUSessionResourceReleaseCommandTransfer_t>(
        {contents.buf, contents.size}, unknown);
    if (!transfer) return false;
    Reader read(unknown, faults_);
    read.extensions(transfer.value()->iE_Extensions);
    read.cause(transfer.value()->cause, session.cause);
    const bool again = std::any_of(out.begin(), out.end(), [&](const SessionRelease& other) {
      return other.id == session.id;
    });
    if (!again) out.push_back(session);  // 8.2.2.4
  }
  return true;
}

// --- Messages ---------------------------------------------------------------------------------
// The mandatory IEs, their order and their criticality are those of 9.4.4. An IE that a message
// does not name here is one that the gNB does not support.

void Decoder::read(const ngap_NGSetupResponse_t& in) {
  NgSetupResponse message{};
  read_ies(in.protocolIEs, ngap_NGSetupResponseIEs__value_PR_asn1cUnknown,
           {{ngap_ProtocolIE_ID_id_AMFName, kReject},
            {ngap_ProtocolIE_ID_id_ServedGUAMIList, kReject},
            {ngap_ProtocolIE_ID_id_RelativeAMFCapacity, kIgnore},
            {ngap_ProtocolIE_ID_id_PLMNSupportList, kReject}},
           faults_, [&](const auto& ie) {
             const auto& value = ie.value.choice;
             switch (ie.id) {
               case ngap_ProtocolIE_ID_id_AMFName:
                 message.amf_name = text(*value.AMFName);
                 return true;
               case ngap_ProtocolIE_ID_id_ServedGUAMIList:
                 return read_.guamis(*value.ServedGUAMIList, message.guamis);
               case ngap_ProtocolIE_ID_id_PLMNSupportList:
                 return read_.plmns(*value.PLMNSupportList, message.plmns);
               case ngap_ProtocolIE_ID_id_CriticalityDiagnostics:
                 return reported(*value.CriticalityDiagnostics, message.reported);
               case ngap_ProtocolIE_ID_id_RelativeAMFCapacity:  // for the choice among AMFs
                 return true;
               default:
                 return false;
             }
           });
  finish(std::move(message));
}

template <class Failure, class Present, class Container>
void Decoder::read_setup_failure(const Container& in, Present unknown) {
  Failure message{kUnspecified, 0, {}};
  read_ies(in, unknown, {{ngap_ProtocolIE_ID_id_Cause, kIgnore}}, faults_, [&](const auto& ie) {
    const auto& value = ie.value.choice;
    switch (ie.id) {
      case ngap_ProtocolIE_ID_id_Cause:
        return read_.cause(*value.Cause, message.cause);
      case ngap_ProtocolIE_ID_id_TimeToWait:
        return read_.time_to_wait(*value.TimeToWait, message.time_to_wait_s);
      case ngap_ProtocolIE_ID_id_CriticalityDiagnostics:
        return reported(*value.CriticalityDiagnostics, message.reported);
      default:
        return false;
    }
  });
  finish(std::move(message));
}

void Decoder::read(const ngap_NGSetupFailure_t& in) {
  read_setup_failure<NgSetupFailure>(in.protocolIEs, ngap_NGSetupFailureIEs__value_PR_asn1cUnknown);
}

void Decoder::read(const ngap_RANConfigurationUpdateFailure_t& in) {
  read_setup_failure<RanConfigurationUpdateFailure>(
      in.protocolIEs, ngap_RANConfigurationUpdateFailureIEs__value_PR_asn1cUnknown);
}

void Decoder::read(const ngap_RANConfigurationUpdateAcknowledge_t& in) {
  RanConfigurationUpdateAcknowledge message;
  read_ies(in.protocolIEs, ngap_RANConfigurationUpdateAcknowledgeIEs__value_PR_asn1cUnknown, {},
           faults_, [&](const auto& ie) {
             return ie.id == ngap_ProtocolIE_ID_id_CriticalityDiagnostics &&
                    reported(*ie.value.choice.CriticalityDiagnostics, message.reported);
           });
  finish(std::move(message));
}

void Decoder::read(const ngap_AMFConfigurationUpdate_t& in) {
  AmfConfigurationUpdate message;
  read_ies(in.protocolIEs, ngap_AMFConfigurationUpdateIEs__value_PR_asn1cUnknown, {}, faults_,
           [&](const auto& ie) {
             const auto& value = ie.value.choice;
             switch (ie.id) {
               case ngap_ProtocolIE_ID_id_AMFName:
                 message.amf_name = text(*value.AMFName);
                 return true;
               case ngap_ProtocolIE_ID_id_ServedGUAMIList: {
                 std::vector<Guami> guamis;
                 if (!read_.guamis(*value.ServedGUAMIList, guamis)) return false;
                 message.guamis = std::move(guamis);
                 return true;
               }
               case ngap_ProtocolIE_ID_id_PLMNSupportList: {
                 std::vector<PlmnSlices> plmns;
                 if (!read_.plmns(*value.PLMNSupportList, plmns)) return false;
                 message.plmns = std::move(plmns);
                 return true;
               }
               case ngap_ProtocolIE_ID_id_RelativeAMFCapacity:  // for the choice among AMFs
                 return true;
               default:
                 return false;
             }
           });
  finish(std::move(message));
}

void Decoder::read(const ngap_AMFStatusIndication_t& in) {
  AmfStatusIndication message;
  read_ies(in.protocolIEs, ngap_AMFStatusIndicationIEs__value_PR_asn1cUnknown,
           {{ngap_ProtocolIE_ID_id_UnavailableGUAMIList, kReject}}, faults_, [&](const auto& ie) {
             if (ie.id != ngap_ProtocolIE_ID_id_UnavailableGUAMIList) return false;
             message.unavailable.clear();
             for (const auto* item : items(*ie.value.choice.UnavailableGUAMIList)) {
               read_.extensions(item->iE_Extensions);
               if (!read_.guami(item->gUAMI, message.unavailable.emplace_back())) return false;
             }
             return true;
           });
  finish(std::move(message));
}

void Decoder::read(const ngap_OverloadStart_t& in) {
  constexpr uint8_t kNoAction = 0xFF;
  OverloadStart message{{true, kNoAction, 0}};
  read_ies(in.protocolIEs, ngap_OverloadStartIEs__value_PR_asn1cUnknown, {}, faults_,
           [&](const auto& ie) {
             const auto& value = ie.value.choice;
             switch (ie.id) {
               case ngap_ProtocolIE_ID_id_AMFOverloadResponse:
                 return read_.overload(*value.OverloadResponse, message.overload.action);
               case ngap_ProtocolIE_ID_id_AMFTrafficLoadReductionIndication:  // 1-99 %
                 message.overload.reduction_percent =
                     static_cast<uint8_t>(*value.TrafficLoadReductionIndication);
                 return true;
               default:
                 return false;
             }
           });
  finish(message);
}

void Decoder::read(const ngap_OverloadStop_t& in) {
  read_ies(in.protocolIEs, ngap_OverloadStopIEs__value_PR_asn1cUnknown, {}, faults_,
           [](const auto&) { return false; });
  finish(OverloadStop{});
}

void Decoder::read(const ngap_NGReset_t& in) {
  NgReset message{kUnspecified, {}, {}};
  read_ies(in.protocolIEs, ngap_NGResetIEs__value_PR_asn1cUnknown,
           {{ngap_ProtocolIE_ID_id_Cause, kIgnore}, {ngap_ProtocolIE_ID_id_ResetType, kReject}},
           faults_, [&](const auto& ie) {
             const auto& value = ie.value.choice;
             switch (ie.id) {
               case ngap_ProtocolIE_ID_id_Cause:
                 return read_.cause(*value.Cause, message.cause);
               case ngap_ProtocolIE_ID_id_ResetType:
                 return reset_type(*value.ResetType, message.connections);
               default:
                 return false;
             }
           });
  finish(std::move(message));
}

void Decoder::read(const ngap_NGResetAcknowledge_t& in) {
  NgResetAcknowledge message;
  read_ies(in.protocolIEs, ngap_NGResetAcknowledgeIEs__value_PR_asn1cUnknown, {}, faults_,
           [&](const auto& ie) {
             const auto& value = ie.value.choice;
             switch (ie.id) {
               case ngap_ProtocolIE_ID_id_UE_associatedLogicalNG_connectionList:
                 return connections(*value.UE_associatedLogicalNG_connectionList,
                                    message.connections);
               case ngap_ProtocolIE_ID_id_CriticalityDiagnostics:
                 return reported(*value.CriticalityDiagnostics, message.findings.ies);
               default:
                 return false;
             }
           });
  finish(std::move(message));
}

void Decoder::read(const ngap_ErrorIndication_t& in) {
  ErrorIndication message;
  read_ies(in.protocolIEs, ngap_ErrorIndicationIEs__value_PR_asn1cUnknown, {}, faults_,
           [&](const auto& ie) {
             const auto& value = ie.value.choice;
             switch (ie.id) {
               case ngap_ProtocolIE_ID_id_AMF_UE_NGAP_ID:
                 return amf_id(*value.AMF_UE_NGAP_ID, out_.amf_ue_id);
               case ngap_ProtocolIE_ID_id_RAN_UE_NGAP_ID:
                 return ran_id(*value.RAN_UE_NGAP_ID, out_.ran_ue_id);
               case ngap_ProtocolIE_ID_id_Cause:
                 return read_.cause(*value.Cause, message.cause.emplace(kUnspecified));
               case ngap_ProtocolIE_ID_id_CriticalityDiagnostics:
                 return read_.diagnostics(*value.CriticalityDiagnostics,
                                          message.diagnostics.emplace());
               default:
                 return false;
             }
           });
  message.amf = out_.amf_ue_id;
  message.ran = out_.ran_ue_id;
  finish(std::move(message));
}

void Decoder::read(const ngap_DownlinkNASTransport_t& in) {
  DownlinkNasTransport message{};
  read_ue_ies(in.protocolIEs, ngap_DownlinkNASTransport_IEs__value_PR_asn1cUnknown,
              {{ngap_ProtocolIE_ID_id_NAS_PDU, kReject}}, [&](const auto& ie) {
                const auto& value = ie.value.choice;
                switch (ie.id) {
                  case ngap_ProtocolIE_ID_id_NAS_PDU:
                    message.request.nas = octets(*value.NAS_PDU);
                    return true;
                  case ngap_ProtocolIE_ID_id_UEAggregateMaximumBitRate:
                    return read_.ambr(*value.UEAggregateMaximumBitRate, message.request.ue_ambr);
                  case ngap_ProtocolIE_ID_id_AllowedNSSAI:
                    return read_.allowed_nssai(*value.AllowedNSSAI);
                  case ngap_ProtocolIE_ID_id_UERadioCapability:
                    message.radio_capability = octets(*value.UERadioCapability);
                    return true;
                  case ngap_ProtocolIE_ID_id_UECapabilityInfoRequest:
                    message.radio_capability_wanted = read_.known(*value.UECapabilityInfoRequest);
                    return message.radio_capability_wanted;
                  case ngap_ProtocolIE_ID_id_OldAMF:  // nothing follows from it (8.6.2.2)
                    return true;
                  default:
                    return false;
                }
              });
  finish(std::move(message));
}

void Decoder::read(const ngap_InitialContextSetupRequest_t& in) {
  InitialContextSetupRequest message{};
  ContextSetupRequest& request = message.request;
  read_ue_ies(in.protocolIEs, ngap_InitialContextSetupRequestIEs__value_PR_asn1cUnknown,
              {{ngap_ProtocolIE_ID_id_GUAMI, kReject},
               {ngap_ProtocolIE_ID_id_AllowedNSSAI, kReject},
               {ngap_ProtocolIE_ID_id_UESecurityCapabilities, kReject},
               {ngap_ProtocolIE_ID_id_SecurityKey, kReject}},
              [&](const auto& ie) {
                const auto& value = ie.value.choice;
                switch (ie.id) {
                  case ngap_ProtocolIE_ID_id_UEAggregateMaximumBitRate:
                    return read_.ambr(*value.UEAggregateMaximumBitRate, request.ue_ambr);
                  case ngap_ProtocolIE_ID_id_GUAMI:
                    return read_.guami(*value.GUAMI, request.guami);
                  case ngap_ProtocolIE_ID_id_PDUSessionResourceSetupListCxtReq:
                    sessions(
                        *value.PDUSessionResourceSetupListCxtReq,
                        [](const auto& item) { return item.nAS_PDU; }, request.sessions);
                    return true;
                  case ngap_ProtocolIE_ID_id_AllowedNSSAI:
                    return read_.allowed_nssai(*value.AllowedNSSAI);
                  case ngap_ProtocolIE_ID_id_UESecurityCapabilities:
                    return read_.security_capabilities(*value.UESecurityCapabilities,
                                                       request.security);
                  case ngap_ProtocolIE_ID_id_SecurityKey:
                    return security_key(*value.SecurityKey, request.k_gnb);
                  case ngap_ProtocolIE_ID_id_UERadioCapability:
                    request.radio_capability = octets(*value.UERadioCapability);
                    return true;
                  case ngap_ProtocolIE_ID_id_NAS_PDU:
                    request.nas = octets(*value.NAS_PDU);
                    return true;
                  case ngap_ProtocolIE_ID_id_OldAMF:  // nothing follows from it (8.3.1.2)
                    return true;
                  default:
                    return false;
                }
              });
  // Condition ifPDUsessionResourceSetup (9.2.2.1)
  const bool wanted =
      holds(in.protocolIEs, ngap_ProtocolIE_ID_id_PDUSessionResourceSetupListCxtReq);
  const bool present = holds(in.protocolIEs, ngap_ProtocolIE_ID_id_UEAggregateMaximumBitRate);
  if (wanted && !present) {
    faults_.missing(ngap_ProtocolIE_ID_id_UEAggregateMaximumBitRate, kReject);
  } else if (present && !wanted) {
    faults_.falsely_constructed();
  }
  finish(std::move(message));
}

void Decoder::read(const ngap_UEContextReleaseCommand_t& in) {
  UeContextReleaseCommand message{0, {}, kUnspecified, {}};
  read_ies(in.protocolIEs, ngap_UEContextReleaseCommand_IEs__value_PR_asn1cUnknown,
           {{ngap_ProtocolIE_ID_id_UE_NGAP_IDs, kReject}, {ngap_ProtocolIE_ID_id_Cause, kIgnore}},
           faults_, [&](const auto& ie) {
             switch (ie.id) {
               case ngap_ProtocolIE_ID_id_UE_NGAP_IDs:
                 return ue_ids(*ie.value.choice.UE_NGAP_IDs);
               case ngap_ProtocolIE_ID_id_Cause:
                 return read_.cause(*ie.value.choice.Cause, message.cause);
               default:
                 return false;
             }
           });
  message.amf = out_.amf_ue_id.value_or(0);  // without it the message is rejected
  message.ran = out_.ran_ue_id;
  finish(std::move(message));
}

void Decoder::read(const ngap_UEContextModificationRequest_t& in) {
  UeContextModificationRequest message{};
  ContextModificationRequest& request = message.request;
  read_ue_ies(in.protocolIEs, ngap_UEContextModificationRequestIEs__value_PR_asn1cUnknown, {},
              [&](const auto& ie) {
                const auto& value = ie.value.choice;
                switch (ie.id) {
                  case ngap_ProtocolIE_ID_id_SecurityKey:
                    return security_key(*value.SecurityKey, request.k_gnb.emplace());
                  case ngap_ProtocolIE_ID_id_UEAggregateMaximumBitRate:
                    return read_.ambr(*value.UEAggregateMaximumBitRate, request.ue_ambr);
                  case ngap_ProtocolIE_ID_id_UESecurityCapabilities:
                    return read_.security_capabilities(*value.UESecurityCapabilities,
                                                       request.security.emplace());
                  case ngap_ProtocolIE_ID_id_NewAMF_UE_NGAP_ID:
                    return amf_id(*value.AMF_UE_NGAP_ID_1, message.new_amf_ue_id);
                  case ngap_ProtocolIE_ID_id_NewGUAMI: {
                    Guami guami{};
                    if (!read_.guami(*value.GUAMI, guami)) return false;
                    request.new_guami = guami;
                    return true;
                  }
                  default:
                    return false;
                }
              });
  finish(std::move(message));
}

void Decoder::read(const ngap_PDUSessionResourceSetupRequest_t& in) {
  PduSessionResourceSetupRequest message{};
  SessionSetupRequest& request = message.request;
  read_ue_ies(in.protocolIEs, ngap_PDUSessionResourceSetupRequestIEs__value_PR_asn1cUnknown,
              {{ngap_ProtocolIE_ID_id_PDUSessionResourceSetupListSUReq, kReject}},
              [&](const auto& ie) {
                const auto& value = ie.value.choice;
                switch (ie.id) {
                  case ngap_ProtocolIE_ID_id_NAS_PDU:
                    request.nas = octets(*value.NAS_PDU);
                    return true;
                  case ngap_ProtocolIE_ID_id_PDUSessionResourceSetupListSUReq:
                    sessions(
                        *value.PDUSessionResourceSetupListSUReq,
                        [](const auto& item) { return item.pDUSessionNAS_PDU; }, request.sessions);
                    return true;
                  case ngap_ProtocolIE_ID_id_UEAggregateMaximumBitRate:
                    return read_.ambr(*value.UEAggregateMaximumBitRate, request.ue_ambr);
                  default:
                    return false;
                }
              });
  finish(std::move(message));
}

void Decoder::read(const ngap_PDUSessionResourceReleaseCommand_t& in) {
  PduSessionResourceReleaseCommand message{};
  read_ue_ies(in.protocolIEs, ngap_PDUSessionResourceReleaseCommandIEs__value_PR_asn1cUnknown,
              {{ngap_ProtocolIE_ID_id_PDUSessionResourceToReleaseListRelCmd, kReject}},
              [&](const auto& ie) {
                const auto& value = ie.value.choice;
                switch (ie.id) {
                  case ngap_ProtocolIE_ID_id_NAS_PDU:
                    message.request.nas = octets(*value.NAS_PDU);
                    return true;
                  case ngap_ProtocolIE_ID_id_PDUSessionResourceToReleaseListRelCmd:
                    return sessions(*value.PDUSessionResourceToReleaseListRelCmd,
                                    message.request.sessions);
                  default:
                    return false;
                }
              });
  finish(std::move(message));
}

void Decoder::read(const ngap_PDUSessionResourceModifyRequest_t& in) {
  PduSessionResourceModifyRequest message{};
  read_ue_ies(in.protocolIEs, ngap_PDUSessionResourceModifyRequestIEs__value_PR_asn1cUnknown,
              {{ngap_ProtocolIE_ID_id_PDUSessionResourceModifyListModReq, kReject}},
              [&](const auto& ie) {
                const auto& value = ie.value.choice;
                switch (ie.id) {
                  case ngap_ProtocolIE_ID_id_PDUSessionResourceModifyListModReq:
                    sessions(*value.PDUSessionResourceModifyListModReq, message);
                    return true;
                  default:
                    return false;
                }
              });
  finish(std::move(message));
}

void Decoder::read(const ngap_Paging_t& in) {
  Paging message{};
  bool identity = false;
  read_ies(
      in.protocolIEs, ngap_PagingIEs__value_PR_asn1cUnknown,
      {{ngap_ProtocolIE_ID_id_UEPagingIdentity, kIgnore},
       {ngap_ProtocolIE_ID_id_TAIListForPaging, kIgnore}},
      faults_, [&](const auto& ie) {
        const auto& value = ie.value.choice;
        switch (ie.id) {
          case ngap_ProtocolIE_ID_id_UEPagingIdentity:
            switch (value.UEPagingIdentity->present) {
              case ngap_UEPagingIdentity_PR_fiveG_S_TMSI:
                identity = read_.s_tmsi(*value.UEPagingIdentity->choice.fiveG_S_TMSI,
                                        message.request.tmsi);
                return identity;
              case ngap_UEPagingIdentity_PR_choice_Extensions:
                return read_.choice_extension(*value.UEPagingIdentity->choice.choice_Extensions);
              default:
                return false;
            }
          case ngap_ProtocolIE_ID_id_PagingDRX:
            return read_.paging_drx(*value.PagingDRX, message.request.cycle_frames);
          case ngap_ProtocolIE_ID_id_TAIListForPaging: {
            std::vector<Tai> areas;
            for (const auto* item : items(*value.TAIListForPaging)) {
              read_.extensions(item->iE_Extensions);
              if (!read_.tai(item->tAI, areas.emplace_back())) return false;
            }
            message.areas = std::move(areas);
            return true;
          }
          case ngap_ProtocolIE_ID_id_PagingPriority:
            if (!read_.known(*value.PagingPriority)) return false;
            message.request.priority = static_cast<uint8_t>(*value.PagingPriority + 1);
            return true;
          default:
            return false;
        }
      });
  finish(std::move(message));
  if (!identity) out_.message.reset();  // nobody to page, and nothing to report (10.3.5)
}

void Decoder::read(const ngap_UERadioCapabilityCheckRequest_t& in) {
  UeRadioCapabilityCheckRequest message{};
  read_ue_ies(in.protocolIEs, ngap_UERadioCapabilityCheckRequestIEs__value_PR_asn1cUnknown, {},
              [&](const auto& ie) {
                const auto& value = ie.value.choice;
                switch (ie.id) {
                  case ngap_ProtocolIE_ID_id_UERadioCapability:
                    message.request.radio_capability = octets(*value.UERadioCapability);
                    return true;
                  default:
                    return false;
                }
              });
  finish(std::move(message));
}

// --- Dispatch ---------------------------------------------------------------------------------

void not_comprehended(Received& out) {
  const Received::Header& header = *out.header;
  if (header.criticality == Criticality::Ignore) return;
  const auto cause = header.criticality == Criticality::Reject
                         ? ProtocolCause::AbstractSyntaxErrorReject
                         : ProtocolCause::AbstractSyntaxErrorIgnoreAndNotify;
  out.reply = ErrorIndication{
      out.amf_ue_id, out.ran_ue_id, cause_of(cause),
      CriticalityDiagnostics{header.procedure, header.type, header.criticality, {}}};
}

void Decoder::initiating(const ngap_InitiatingMessage_t& in) {
  const auto& value = in.value.choice;
  switch (in.value.present) {
    case ngap_InitiatingMessage__value_PR_AMFConfigurationUpdate:
      return read(*value.AMFConfigurationUpdate);
    case ngap_InitiatingMessage__value_PR_AMFStatusIndication:
      return read(*value.AMFStatusIndication);
    case ngap_InitiatingMessage__value_PR_DownlinkNASTransport:
      return read(*value.DownlinkNASTransport);
    case ngap_InitiatingMessage__value_PR_ErrorIndication:
      return read(*value.ErrorIndication);
    case ngap_InitiatingMessage__value_PR_InitialContextSetupRequest:
      return read(*value.InitialContextSetupRequest);
    case ngap_InitiatingMessage__value_PR_NGReset:
      return read(*value.NGReset);
    case ngap_InitiatingMessage__value_PR_OverloadStart:
      return read(*value.OverloadStart);
    case ngap_InitiatingMessage__value_PR_OverloadStop:
      return read(*value.OverloadStop);
    case ngap_InitiatingMessage__value_PR_PDUSessionResourceModifyRequest:
      return read(*value.PDUSessionResourceModifyRequest);
    case ngap_InitiatingMessage__value_PR_PDUSessionResourceReleaseCommand:
      return read(*value.PDUSessionResourceReleaseCommand);
    case ngap_InitiatingMessage__value_PR_PDUSessionResourceSetupRequest:
      return read(*value.PDUSessionResourceSetupRequest);
    case ngap_InitiatingMessage__value_PR_Paging:
      return read(*value.Paging);
    case ngap_InitiatingMessage__value_PR_UEContextModificationRequest:
      return read(*value.UEContextModificationRequest);
    case ngap_InitiatingMessage__value_PR_UEContextReleaseCommand:
      return read(*value.UEContextReleaseCommand);
    case ngap_InitiatingMessage__value_PR_UERadioCapabilityCheckRequest:
      return read(*value.UERadioCapabilityCheckRequest);
    // The unsupported ones with criticality reject that are about a UE: the ERROR INDICATION
    // names it (8.7.5.2).
    case ngap_InitiatingMessage__value_PR_HandoverRequest:
      find_ue(*value.HandoverRequest);
      break;
    case ngap_InitiatingMessage__value_PR_RerouteNASRequest:
      find_ue(*value.RerouteNASRequest);
      break;
    default:
      break;
  }
  not_comprehended(out_);
}

void Decoder::successful(const ngap_SuccessfulOutcome_t& in) {
  const auto& value = in.value.choice;
  switch (in.value.present) {
    case ngap_SuccessfulOutcome__value_PR_NGResetAcknowledge:
      return read(*value.NGResetAcknowledge);
    case ngap_SuccessfulOutcome__value_PR_NGSetupResponse:
      return read(*value.NGSetupResponse);
    case ngap_SuccessfulOutcome__value_PR_RANConfigurationUpdateAcknowledge:
      return read(*value.RANConfigurationUpdateAcknowledge);
    default:
      return not_comprehended(out_);
  }
}

void Decoder::unsuccessful(const ngap_UnsuccessfulOutcome_t& in) {
  const auto& value = in.value.choice;
  switch (in.value.present) {
    case ngap_UnsuccessfulOutcome__value_PR_NGSetupFailure:
      return read(*value.NGSetupFailure);
    case ngap_UnsuccessfulOutcome__value_PR_RANConfigurationUpdateFailure:
      return read(*value.RANConfigurationUpdateFailure);
    default:
      return not_comprehended(out_);
  }
}

}  // namespace

Received decode(std::span<const uint8_t> pdu) {
  Received out;
  if (const auto envelope = asn1::read_ngap_envelope(pdu); envelope) {
    out.header = {static_cast<Procedure>(envelope.value().procedure_code),
                  static_cast<TriggeringMessage>(envelope.value().triggering_message),
                  static_cast<Criticality>(envelope.value().procedure_criticality)};
  }
  asn1::UnknownValues unknown;
  const auto message = asn1::decode_aper<ngap_NGAP_PDU_t>(pdu, unknown);
  if (message && out.header) {
    Decoder decoder(unknown, out);
    const auto& choice = message.value()->choice;
    switch (out.header->type) {
      case TriggeringMessage::Initiating:
        decoder.initiating(*choice.initiatingMessage);
        break;
      case TriggeringMessage::SuccessfulOutcome:
        decoder.successful(*choice.successfulOutcome);
        break;
      case TriggeringMessage::UnsuccessfulOutcome:
        decoder.unsuccessful(*choice.unsuccessfulOutcome);
        break;
    }
  } else if (out.header && message.error().code == Errc::unsupported) {
    not_comprehended(out);
  } else {  // 10.2
    ErrorIndication error{{}, {}, cause_of(ProtocolCause::TransferSyntaxError), {}};
    if (out.header) {
      error.diagnostics = CriticalityDiagnostics{
          out.header->procedure, out.header->type, out.header->criticality, {}};
    }
    out.reply = std::move(error);
  }
  // An ERROR INDICATION never causes another one (10.5).
  if (out.header && out.header->procedure == Procedure::ErrorIndication) out.reply.reset();
  return out;
}

}  // namespace gstack::ran::ngap
