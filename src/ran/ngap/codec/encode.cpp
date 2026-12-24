#include <INTEGER.h>
#include <ngap_AMFConfigurationUpdateAcknowledge.h>
#include <ngap_AMFConfigurationUpdateFailure.h>
#include <ngap_AssociatedQosFlowItem.h>
#include <ngap_BroadcastPLMNItem.h>
#include <ngap_BroadcastPLMNList.h>
#include <ngap_CriticalityDiagnostics-IE-Item.h>
#include <ngap_CriticalityDiagnostics-IE-List.h>
#include <ngap_CriticalityDiagnostics.h>
#include <ngap_ErrorIndication.h>
#include <ngap_Extended-RANNodeName.h>
#include <ngap_FiveG-S-TMSI.h>
#include <ngap_GNB-ID.h>
#include <ngap_GTPTunnel.h>
#include <ngap_GlobalGNB-ID.h>
#include <ngap_GlobalRANNodeID.h>
#include <ngap_InitialContextSetupFailure.h>
#include <ngap_InitialContextSetupResponse.h>
#include <ngap_InitialUEMessage.h>
#include <ngap_InitiatingMessage.h>
#include <ngap_NASNonDeliveryIndication.h>
#include <ngap_NGAP-PDU.h>
#include <ngap_NGReset.h>
#include <ngap_NGResetAcknowledge.h>
#include <ngap_NGSetupRequest.h>
#include <ngap_PDUSessionResourceFailedToModifyItemModRes.h>
#include <ngap_PDUSessionResourceFailedToModifyListModRes.h>
#include <ngap_PDUSessionResourceFailedToSetupItemCxtFail.h>
#include <ngap_PDUSessionResourceFailedToSetupItemCxtRes.h>
#include <ngap_PDUSessionResourceFailedToSetupItemSURes.h>
#include <ngap_PDUSessionResourceFailedToSetupListCxtFail.h>
#include <ngap_PDUSessionResourceFailedToSetupListCxtRes.h>
#include <ngap_PDUSessionResourceFailedToSetupListSURes.h>
#include <ngap_PDUSessionResourceItemCxtRelCpl.h>
#include <ngap_PDUSessionResourceItemCxtRelReq.h>
#include <ngap_PDUSessionResourceListCxtRelCpl.h>
#include <ngap_PDUSessionResourceListCxtRelReq.h>
#include <ngap_PDUSessionResourceModifyItemModRes.h>
#include <ngap_PDUSessionResourceModifyListModRes.h>
#include <ngap_PDUSessionResourceModifyResponse.h>
#include <ngap_PDUSessionResourceModifyResponseTransfer.h>
#include <ngap_PDUSessionResourceModifyUnsuccessfulTransfer.h>
#include <ngap_PDUSessionResourceNotify.h>
#include <ngap_PDUSessionResourceNotifyItem.h>
#include <ngap_PDUSessionResourceNotifyList.h>
#include <ngap_PDUSessionResourceNotifyReleasedTransfer.h>
#include <ngap_PDUSessionResourceNotifyTransfer.h>
#include <ngap_PDUSessionResourceReleaseResponse.h>
#include <ngap_PDUSessionResourceReleaseResponseTransfer.h>
#include <ngap_PDUSessionResourceReleasedItemNot.h>
#include <ngap_PDUSessionResourceReleasedItemRelRes.h>
#include <ngap_PDUSessionResourceReleasedListNot.h>
#include <ngap_PDUSessionResourceReleasedListRelRes.h>
#include <ngap_PDUSessionResourceSetupItemCxtRes.h>
#include <ngap_PDUSessionResourceSetupItemSURes.h>
#include <ngap_PDUSessionResourceSetupListCxtRes.h>
#include <ngap_PDUSessionResourceSetupListSURes.h>
#include <ngap_PDUSessionResourceSetupResponse.h>
#include <ngap_PDUSessionResourceSetupResponseTransfer.h>
#include <ngap_PDUSessionResourceSetupUnsuccessfulTransfer.h>
#include <ngap_ProtocolIE-Container.h>
#include <ngap_ProtocolIE-Field.h>
#include <ngap_QosFlowAddOrModifyResponseItem.h>
#include <ngap_QosFlowAddOrModifyResponseList.h>
#include <ngap_QosFlowListWithCause.h>
#include <ngap_QosFlowNotifyItem.h>
#include <ngap_QosFlowNotifyList.h>
#include <ngap_QosFlowWithCauseItem.h>
#include <ngap_RANConfigurationUpdate.h>
#include <ngap_ResetType.h>
#include <ngap_SecurityResult.h>
#include <ngap_SliceSupportItem.h>
#include <ngap_SliceSupportList.h>
#include <ngap_SuccessfulOutcome.h>
#include <ngap_SupportedTAItem.h>
#include <ngap_SupportedTAList.h>
#include <ngap_UE-associatedLogicalNG-connectionItem.h>
#include <ngap_UE-associatedLogicalNG-connectionList.h>
#include <ngap_UEContextModificationFailure.h>
#include <ngap_UEContextModificationResponse.h>
#include <ngap_UEContextReleaseComplete.h>
#include <ngap_UEContextReleaseRequest.h>
#include <ngap_UERadioCapabilityCheckResponse.h>
#include <ngap_UERadioCapabilityInfoIndication.h>
#include <ngap_UnsuccessfulOutcome.h>
#include <ngap_UplinkNASTransport.h>
#include <ngap_UserLocationInformation.h>
#include <ngap_UserLocationInformationNR.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <new>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "common/asn1/asn1.h"
#include "common/sctp/sctp.h"
#include "ran/ngap/codec/codec.h"

// Criticality and place of the IEs in a message are those of TS 38.413 V17.15.0 9.4.4: the calls
// below stand in that order, which the AMF may insist on (10.3.6).

// Selects the message of a procedure, e.g. (pdu, initiatingMessage, InitiatingMessage, NGSetup,
// reject, NGSetupRequest), and returns it.
#define GSTACK_NGAP_MESSAGE(pdu, alternative, type, procedure, criticality, name) \
  start(pdu, ngap_NGAP_PDU_PR_##alternative, (pdu).choice.alternative,            \
        ngap_ProcedureCode_id_##procedure, ngap_Criticality_##criticality,        \
        ngap_##type##__value_PR_##name, &decltype(ngap_##type##__value::choice)::name)
// Appends an IE of the object set `set` and returns its value.
#define GSTACK_NGAP_IE(message, set, name, criticality, type)                \
  add(message, ngap_ProtocolIE_ID_id_##name, ngap_Criticality_##criticality, \
      ngap_##set##__value_PR_##type, &decltype(ngap_##set##__value::choice)::type)
#define GSTACK_NGAP_UE_IDS(message, set, criticality, ue)                                 \
  do {                                                                                    \
    set_amf_id(GSTACK_NGAP_IE(message, set, AMF_UE_NGAP_ID, criticality, AMF_UE_NGAP_ID), \
               (ue).amf);                                                                 \
    GSTACK_NGAP_IE(message, set, RAN_UE_NGAP_ID, criticality, RAN_UE_NGAP_ID) = (ue).ran; \
  } while (false)

namespace gstack::ran::ngap {
namespace {

template <class Kind, class Alternative, class Present, class Message, class Choice>
auto& start(ngap_NGAP_PDU_t& pdu, Kind kind, Alternative& alternative, long procedure,
            long criticality, Present present, Message Choice::*message) {
  auto& outer = asn1::choose(pdu, kind, alternative);
  outer.procedureCode = procedure;
  outer.criticality = criticality;
  return asn1::choose(outer.value, present, outer.value.choice.*message);
}

template <class Message, class Present, class Value, class Choice>
auto& add(Message& message, long id, long criticality, Present present, Value Choice::*value) {
  auto& ie = asn1::append(message.protocolIEs);
  ie.id = id;
  ie.criticality = criticality;
  return asn1::choose(ie.value, present, ie.value.choice.*value);
}

// --- Values -----------------------------------------------------------------------------------

// asn1c releases the buffers of a message with free().
uint8_t* allocate(size_t size) {
  auto* memory = static_cast<uint8_t*>(std::malloc(std::max<size_t>(size, 1)));
  if (memory == nullptr) throw std::bad_alloc();
  return memory;
}

void set_octets(OCTET_STRING_t& out, std::span<const uint8_t> octets) {
  out.buf = allocate(octets.size());
  out.size = octets.size();
  std::copy(octets.begin(), octets.end(), out.buf);
}

void set_text(OCTET_STRING_t& out, std::string_view text) {
  set_octets(out, {reinterpret_cast<const uint8_t*>(text.data()), text.size()});
}

// A value that does not fit into its field leaves it empty. All these fields have a fixed size, so
// the encoding then fails with Errc::invalid_argument.
constexpr bool fits(uint64_t value, size_t bits) { return bits >= 64 || value >> bits == 0; }

void set_number(OCTET_STRING_t& out, uint64_t value, size_t octets) {
  if (!fits(value, 8 * octets)) return;
  out.buf = allocate(octets);
  out.size = octets;
  for (size_t i = octets; i-- > 0; value >>= 8U) out.buf[i] = static_cast<uint8_t>(value);
}

void set_bits(BIT_STRING_t& out, uint64_t value, size_t bits) {
  if (!fits(value, bits)) return;
  const size_t unused = (8 - bits % 8) % 8;
  const size_t octets = (bits + unused) / 8;
  out.buf = allocate(octets);
  out.size = octets;
  out.bits_unused = static_cast<int>(unused);
  value <<= unused;
  for (size_t i = octets; i-- > 0; value >>= 8U) out.buf[i] = static_cast<uint8_t>(value);
}

void set_amf_id(ngap_AMF_UE_NGAP_ID_t& out, AmfUeId id) {
  if (asn_uint642INTEGER(&out, id) != 0) throw std::bad_alloc();
}

// 9.3.3.5; the inverse of Reader::plmn(). As in set_number(), an impossible PLMN is left out.
void set_plmn(ngap_PLMNIdentity_t& out, const Plmn& plmn) {
  const bool two = plmn.mnc_digits == 2;
  if ((!two && plmn.mnc_digits != 3) || plmn.mcc > 999 || plmn.mnc > (two ? 99 : 999)) return;
  constexpr uint8_t kFiller = 0xF;
  const auto digit = [](unsigned number, unsigned unit) {
    return static_cast<uint8_t>(number / unit % 10);
  };
  const std::array<uint8_t, 6> digits = {digit(plmn.mcc, 100), digit(plmn.mcc, 10),
                                         digit(plmn.mcc, 1),   two ? kFiller : digit(plmn.mnc, 100),
                                         digit(plmn.mnc, 10),  digit(plmn.mnc, 1)};
  std::array<uint8_t, 3> octets{};
  for (size_t i = 0; i < octets.size(); ++i) {
    octets[i] = static_cast<uint8_t>(digits[2 * i + 1] << 4U | digits[2 * i]);
  }
  set_octets(out, octets);
}

void set_cause(ngap_Cause_t& out, NgapCause cause) {
  switch (cause.group) {
    case NgapCause::Group::RadioNetwork:
      asn1::choose(out, ngap_Cause_PR_radioNetwork, out.choice.radioNetwork) = cause.value;
      break;
    case NgapCause::Group::Transport:
      asn1::choose(out, ngap_Cause_PR_transport, out.choice.transport) = cause.value;
      break;
    case NgapCause::Group::Nas:
      asn1::choose(out, ngap_Cause_PR_nas, out.choice.nas) = cause.value;
      break;
    case NgapCause::Group::Protocol:
      asn1::choose(out, ngap_Cause_PR_protocol, out.choice.protocol) = cause.value;
      break;
    case NgapCause::Group::Misc:
      asn1::choose(out, ngap_Cause_PR_misc, out.choice.misc) = cause.value;
      break;
  }
}

void set_location(ngap_UserLocationInformation_t& out, const Location& location) {
  auto& nr = asn1::choose(out, ngap_UserLocationInformation_PR_userLocationInformationNR,
                          out.choice.userLocationInformationNR);
  set_plmn(nr.nR_CGI.pLMNIdentity, location.cell_plmn);
  set_bits(nr.nR_CGI.nRCellIdentity, location.nr_cell_identity, 36);
  set_plmn(nr.tAI.pLMNIdentity, location.tai.plmn);
  set_number(nr.tAI.tAC, location.tai.tac, 3);
}

void set_ies(ngap_CriticalityDiagnostics_t& out, const std::vector<IeDiagnostic>& ies) {
  if (ies.empty()) return;
  auto& list = asn1::emplace(out.iEsCriticalityDiagnostics);
  for (size_t i = 0; i < std::min(ies.size(), kMaxIeErrors); ++i) {
    auto& item = asn1::append(list);
    item.iECriticality = static_cast<long>(ies[i].criticality);
    item.iE_ID = ies[i].id;
    item.typeOfError = static_cast<long>(ies[i].error);
  }
}

void set_diagnostics(ngap_CriticalityDiagnostics_t& out, const CriticalityDiagnostics& in) {
  if (in.procedure) asn1::emplace(out.procedureCode) = static_cast<long>(*in.procedure);
  if (in.triggering_message) {
    asn1::emplace(out.triggeringMessage) = static_cast<long>(*in.triggering_message);
  }
  if (in.procedure_criticality) {
    asn1::emplace(out.procedureCriticality) = static_cast<long>(*in.procedure_criticality);
  }
  set_ies(out, in.ies);
}

void set_tunnel(ngap_UPTransportLayerInformation_t& out, const GtpTunnel& tunnel) {
  auto& gtp =
      asn1::choose(out, ngap_UPTransportLayerInformation_PR_gTPTunnel, out.choice.gTPTunnel);
  auto& address = gtp.transportLayerAddress;
  if (tunnel.peer.len == 4 || tunnel.peer.len == 16) {  // left out otherwise, as in set_number()
    address.buf = allocate(tunnel.peer.len);
    address.size = tunnel.peer.len;
    std::copy_n(tunnel.peer.bytes.begin(), tunnel.peer.len, address.buf);
  }
  set_number(gtp.gTP_TEID, tunnel.teid, 4);
}

void set_connections(ngap_UE_associatedLogicalNG_connectionList_t& out,
                     const std::vector<LogicalConnection>& connections) {
  for (const LogicalConnection& connection : connections) {
    auto& item = asn1::append(out);
    if (connection.amf) set_amf_id(asn1::emplace(item.aMF_UE_NGAP_ID), *connection.amf);
    if (connection.ran) asn1::emplace(item.rAN_UE_NGAP_ID) = *connection.ran;
  }
}

void set_areas(ngap_SupportedTAList_t& out, const std::vector<SupportedTa>& areas) {
  for (const SupportedTa& area : areas) {
    auto& ta = asn1::append(out);
    set_number(ta.tAC, area.tac, 3);
    for (const PlmnSlices& support : area.plmns) {
      auto& plmn = asn1::append(ta.broadcastPLMNList);
      set_plmn(plmn.pLMNIdentity, support.plmn);
      for (const Snssai& slice : support.slices) {
        auto& snssai = asn1::append(plmn.tAISliceSupportList).s_NSSAI;
        set_number(snssai.sST, slice.sst, 1);
        if (slice.has_sd) set_number(asn1::emplace(snssai.sD), slice.sd, 3);
      }
    }
  }
}

// 9.4.5: v32, v64, v128, v256. Another value stays outside the type and fails the encoding.
long paging_drx(uint16_t cycle_frames) {
  constexpr std::array<uint16_t, 4> kFrames = {32, 64, 128, 256};
  return std::find(kFrames.begin(), kFrames.end(), cycle_frames) - kFrames.begin();
}

bool is_printable_string(std::string_view text) {  // X.680 (02/2021) 41.4
  constexpr std::string_view kOther = " '()+,-./:=?";
  return std::all_of(text.begin(), text.end(), [&](char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
           kOther.find(c) != std::string_view::npos;
  });
}

template <class T>
Result<Bytes> encode_value(const T& value) {
  constexpr size_t kUsual = 4096;  // only a radio capability or a long NAS PDU is larger
  Bytes out(kUsual);
  auto size = asn1::encode_aper(value, out);
  if (!size && size.error().code == Errc::no_resource) {
    out.resize(kSctpMaxMessageBytes);
    size = asn1::encode_aper(value, out);
  }
  if (!size) return size.error();
  out.resize(size.value());
  return out;
}

// --- Messages ---------------------------------------------------------------------------------

class Encoder {
 public:
  explicit Encoder(ngap_NGAP_PDU_t& pdu) noexcept : pdu_(pdu) {}
  // Of the first part that could not be encoded.
  const std::optional<Error>& error() const noexcept { return error_; }

  void operator()(const NgSetupRequest& in);
  void operator()(const RanConfigurationUpdate& in);
  void operator()(const AmfConfigurationUpdateAcknowledge& in);
  void operator()(const AmfConfigurationUpdateFailure& in);
  void operator()(const NgReset& in);
  void operator()(const NgResetAcknowledge& in);
  void operator()(const ErrorIndication& in);
  void operator()(const InitialUeMessage& in);
  void operator()(const UplinkNasTransport& in);
  void operator()(const NasNonDeliveryIndication& in);
  void operator()(const InitialContextSetupResponse& in);
  void operator()(const InitialContextSetupFailure& in);
  void operator()(const UeContextReleaseRequest& in);
  void operator()(const UeContextReleaseComplete& in);
  void operator()(const UeContextModificationResponse& in);
  void operator()(const UeContextModificationFailure& in);
  void operator()(const PduSessionResourceSetupResponse& in);
  void operator()(const PduSessionResourceReleaseResponse& in);
  void operator()(const PduSessionResourceModifyResponse& in);
  void operator()(const PduSessionResourceNotify& in);
  void operator()(const UeRadioCapabilityInfoIndication& in);
  void operator()(const UeRadioCapabilityCheckResponse& in);

 private:
  template <class Transfer>
  void contain(const asn1::Ptr<Transfer>& transfer, OCTET_STRING_t& out);
  void setup_response(const SessionResult& session, const Findings& findings, OCTET_STRING_t& out);
  void modify_response(const SessionResult& session, const Findings& findings, OCTET_STRING_t& out);
  template <class Transfer>
  void unsuccessful(NgapCause cause, const std::vector<IeDiagnostic>& ies, OCTET_STRING_t& out);

  ngap_NGAP_PDU_t& pdu_;
  std::optional<Error> error_;
};

template <class Transfer>
void Encoder::contain(const asn1::Ptr<Transfer>& transfer, OCTET_STRING_t& out) {
  const auto octets = encode_value(*transfer);
  if (octets) {
    set_octets(out, octets.value());
  } else if (!error_) {
    error_ = octets.error();
  }
}

// The flows that failed in RRC and those that decode() refused.
std::vector<QosFlowCause> failed_flows(const SessionResult& session, const Findings& findings) {
  std::vector<QosFlowCause> flows = session.failed;
  for (const Findings::Flow& flow : findings.flows) {
    if (flow.session == session.id) flows.push_back({flow.qfi, flow.cause});
  }
  return flows;
}

void set_flows(ngap_QosFlowListWithCause_t*& out, const std::vector<QosFlowCause>& flows) {
  if (flows.empty()) return;
  auto& list = asn1::emplace(out);
  for (const QosFlowCause& flow : flows) {
    auto& item = asn1::append(list);
    item.qosFlowIdentifier = flow.qfi;
    set_cause(item.cause, flow.cause);
  }
}

void Encoder::setup_response(const SessionResult& session, const Findings& findings,
                             OCTET_STRING_t& out) {
  auto transfer = asn1::make<ngap_PDUSessionResourceSetupResponseTransfer_t>();
  auto& tunnel = transfer->dLQosFlowPerTNLInformation;
  set_tunnel(tunnel.uPTransportLayerInformation, session.dl);
  for (const Qfi qfi : session.flows) {
    asn1::append(tunnel.associatedQosFlowList).qosFlowIdentifier = qfi;
  }
  if (session.security_reported) {
    auto& result = asn1::emplace(transfer->securityResult);
    result.integrityProtectionResult = session.integrity_on
                                           ? ngap_IntegrityProtectionResult_performed
                                           : ngap_IntegrityProtectionResult_not_performed;
    result.confidentialityProtectionResult =
        session.confidentiality_on ? ngap_ConfidentialityProtectionResult_performed
                                   : ngap_ConfidentialityProtectionResult_not_performed;
  }
  set_flows(transfer->qosFlowFailedToSetupList, failed_flows(session, findings));
  contain(transfer, out);
}

void Encoder::modify_response(const SessionResult& session, const Findings& findings,
                              OCTET_STRING_t& out) {
  auto transfer = asn1::make<ngap_PDUSessionResourceModifyResponseTransfer_t>();
  if (!session.flows.empty()) {
    auto& list = asn1::emplace(transfer->qosFlowAddOrModifyResponseList);
    for (const Qfi qfi : session.flows) asn1::append(list).qosFlowIdentifier = qfi;
  }
  set_flows(transfer->qosFlowFailedToAddOrModifyList, failed_flows(session, findings));
  contain(transfer, out);
}

template <class Transfer>
void Encoder::unsuccessful(NgapCause cause, const std::vector<IeDiagnostic>& ies,
                           OCTET_STRING_t& out) {
  auto transfer = asn1::make<Transfer>();
  set_cause(transfer->cause, cause);
  if (!ies.empty()) set_ies(asn1::emplace(transfer->criticalityDiagnostics), ies);
  contain(transfer, out);
}

// Calls `add` for every session of `sessions` that is `ok` or, without `ok`, for every failed one
// and every one that decode() refused.
template <class Add>
void each_ok(const std::vector<SessionResult>& sessions, Add&& add) {
  for (const SessionResult& session : sessions) {
    if (session.ok) add(session);
  }
}
template <class Add>
void each_failed(const std::vector<SessionResult>& sessions, const Findings& findings, Add&& add) {
  for (const SessionResult& session : sessions) {
    if (!session.ok) add(session.id, session.cause, std::vector<IeDiagnostic>{});
  }
  for (const Findings::Session& session : findings.sessions) {
    add(session.id, session.cause, session.ies);
  }
}

// The list IE is made with its first item: an empty list violates the definition.
template <class MakeList>
class LazyList {
 public:
  explicit LazyList(MakeList make) : make_(std::move(make)) {}
  auto& append() {
    if (list_ == nullptr) list_ = &make_();
    return asn1::append(*list_);
  }

 private:
  MakeList make_;
  std::remove_reference_t<std::invoke_result_t<MakeList>>* list_ = nullptr;
};

void Encoder::operator()(const NgSetupRequest& in) {
  auto& out = GSTACK_NGAP_MESSAGE(pdu_, initiatingMessage, InitiatingMessage, NGSetup, reject,
                                  NGSetupRequest);
  auto& node = GSTACK_NGAP_IE(out, NGSetupRequestIEs, GlobalRANNodeID, reject, GlobalRANNodeID);
  auto& gnb = asn1::choose(node, ngap_GlobalRANNodeID_PR_globalGNB_ID, node.choice.globalGNB_ID);
  set_plmn(gnb.pLMNIdentity, in.plmn);
  auto& id = asn1::emplace(gnb.gNB_ID);
  set_bits(asn1::choose(id, ngap_GNB_ID_PR_gNB_ID, id.choice.gNB_ID), in.gnb_id, in.gnb_id_bits);
  // RANNodeName cannot hold every name, e.g. none with '_'.
  const bool plain = is_printable_string(in.ran_node_name);
  if (!in.ran_node_name.empty() && plain) {
    set_text(GSTACK_NGAP_IE(out, NGSetupRequestIEs, RANNodeName, ignore, RANNodeName),
             in.ran_node_name);
  }
  set_areas(GSTACK_NGAP_IE(out, NGSetupRequestIEs, SupportedTAList, reject, SupportedTAList),
            in.areas);
  GSTACK_NGAP_IE(out, NGSetupRequestIEs, DefaultPagingDRX, ignore, PagingDRX) =
      paging_drx(in.default_paging_cycle_frames);
  if (!plain) {
    auto& name =
        GSTACK_NGAP_IE(out, NGSetupRequestIEs, Extended_RANNodeName, ignore, Extended_RANNodeName);
    set_text(asn1::emplace(name.rANNodeNameUTF8String), in.ran_node_name);
  }
}

void Encoder::operator()(const RanConfigurationUpdate& in) {
  auto& out = GSTACK_NGAP_MESSAGE(pdu_, initiatingMessage, InitiatingMessage,
                                  RANConfigurationUpdate, reject, RANConfigurationUpdate);
  const bool plain = is_printable_string(in.ran_node_name);
  if (!in.ran_node_name.empty() && plain) {
    set_text(GSTACK_NGAP_IE(out, RANConfigurationUpdateIEs, RANNodeName, ignore, RANNodeName),
             in.ran_node_name);
  }
  if (!in.areas.empty()) {
    set_areas(
        GSTACK_NGAP_IE(out, RANConfigurationUpdateIEs, SupportedTAList, reject, SupportedTAList),
        in.areas);
  }
  if (in.default_paging_cycle_frames) {
    GSTACK_NGAP_IE(out, RANConfigurationUpdateIEs, DefaultPagingDRX, ignore, PagingDRX) =
        paging_drx(*in.default_paging_cycle_frames);
  }
  if (!plain) {
    auto& name = GSTACK_NGAP_IE(out, RANConfigurationUpdateIEs, Extended_RANNodeName, ignore,
                                Extended_RANNodeName);
    set_text(asn1::emplace(name.rANNodeNameUTF8String), in.ran_node_name);
  }
}

// Appends the Criticality Diagnostics of a response if there is something to report.
#define GSTACK_NGAP_FINDINGS(message, set, findings)                                            \
  do {                                                                                          \
    if (!(findings).ies.empty()) {                                                              \
      set_ies(                                                                                  \
          GSTACK_NGAP_IE(message, set, CriticalityDiagnostics, ignore, CriticalityDiagnostics), \
          (findings).ies);                                                                      \
    }                                                                                           \
  } while (false)
#define GSTACK_NGAP_LOCATION(message, set, location)                                              \
  do {                                                                                            \
    if (location) {                                                                               \
      set_location(                                                                               \
          GSTACK_NGAP_IE(message, set, UserLocationInformation, ignore, UserLocationInformation), \
          *(location));                                                                           \
    }                                                                                             \
  } while (false)

void Encoder::operator()(const AmfConfigurationUpdateAcknowledge& in) {
  auto& out =
      GSTACK_NGAP_MESSAGE(pdu_, successfulOutcome, SuccessfulOutcome, AMFConfigurationUpdate,
                          reject, AMFConfigurationUpdateAcknowledge);
  GSTACK_NGAP_FINDINGS(out, AMFConfigurationUpdateAcknowledgeIEs, in.findings);
}

void Encoder::operator()(const AmfConfigurationUpdateFailure& in) {
  auto& out = GSTACK_NGAP_MESSAGE(pdu_, unsuccessfulOutcome, UnsuccessfulOutcome,
                                  AMFConfigurationUpdate, reject, AMFConfigurationUpdateFailure);
  set_cause(GSTACK_NGAP_IE(out, AMFConfigurationUpdateFailureIEs, Cause, ignore, Cause), in.cause);
  GSTACK_NGAP_FINDINGS(out, AMFConfigurationUpdateFailureIEs, in.findings);
}

void Encoder::operator()(const NgReset& in) {
  auto& out =
      GSTACK_NGAP_MESSAGE(pdu_, initiatingMessage, InitiatingMessage, NGReset, reject, NGReset);
  set_cause(GSTACK_NGAP_IE(out, NGResetIEs, Cause, ignore, Cause), in.cause);
  auto& type = GSTACK_NGAP_IE(out, NGResetIEs, ResetType, reject, ResetType);
  if (in.connections.empty()) {
    asn1::choose(type, ngap_ResetType_PR_nG_Interface, type.choice.nG_Interface) =
        ngap_ResetAll_reset_all;
  } else {
    set_connections(
        asn1::choose(type, ngap_ResetType_PR_partOfNG_Interface, type.choice.partOfNG_Interface),
        in.connections);
  }
}

void Encoder::operator()(const NgResetAcknowledge& in) {
  auto& out = GSTACK_NGAP_MESSAGE(pdu_, successfulOutcome, SuccessfulOutcome, NGReset, reject,
                                  NGResetAcknowledge);
  if (!in.connections.empty()) {
    set_connections(
        GSTACK_NGAP_IE(out, NGResetAcknowledgeIEs, UE_associatedLogicalNG_connectionList, ignore,
                       UE_associatedLogicalNG_connectionList),
        in.connections);
  }
  GSTACK_NGAP_FINDINGS(out, NGResetAcknowledgeIEs, in.findings);
}

void Encoder::operator()(const ErrorIndication& in) {
  if (!in.cause && !in.diagnostics) {  // 8.7.5.2
    error_ = Error{Errc::invalid_argument, "ErrorIndication: neither cause nor diagnostics"};
    return;
  }
  auto& out = GSTACK_NGAP_MESSAGE(pdu_, initiatingMessage, InitiatingMessage, ErrorIndication,
                                  ignore, ErrorIndication);
  if (in.amf) {
    set_amf_id(GSTACK_NGAP_IE(out, ErrorIndicationIEs, AMF_UE_NGAP_ID, ignore, AMF_UE_NGAP_ID),
               *in.amf);
  }
  if (in.ran) {
    GSTACK_NGAP_IE(out, ErrorIndicationIEs, RAN_UE_NGAP_ID, ignore, RAN_UE_NGAP_ID) = *in.ran;
  }
  if (in.cause) {
    set_cause(GSTACK_NGAP_IE(out, ErrorIndicationIEs, Cause, ignore, Cause), *in.cause);
  }
  if (in.diagnostics) {
    set_diagnostics(GSTACK_NGAP_IE(out, ErrorIndicationIEs, CriticalityDiagnostics, ignore,
                                   CriticalityDiagnostics),
                    *in.diagnostics);
  }
}

void Encoder::operator()(const InitialUeMessage& in) {
  auto& out = GSTACK_NGAP_MESSAGE(pdu_, initiatingMessage, InitiatingMessage, InitialUEMessage,
                                  ignore, InitialUEMessage);
  GSTACK_NGAP_IE(out, InitialUEMessage_IEs, RAN_UE_NGAP_ID, reject, RAN_UE_NGAP_ID) = in.ran;
  set_octets(GSTACK_NGAP_IE(out, InitialUEMessage_IEs, NAS_PDU, reject, NAS_PDU), in.nas);
  set_location(GSTACK_NGAP_IE(out, InitialUEMessage_IEs, UserLocationInformation, reject,
                              UserLocationInformation),
               in.location);
  // The enumerators have the order of RRCEstablishmentCause (9.4.5).
  GSTACK_NGAP_IE(out, InitialUEMessage_IEs, RRCEstablishmentCause, ignore, RRCEstablishmentCause) =
      static_cast<long>(in.cause);
  if (in.tmsi) {
    auto& tmsi = GSTACK_NGAP_IE(out, InitialUEMessage_IEs, FiveG_S_TMSI, reject, FiveG_S_TMSI);
    set_bits(tmsi.aMFSetID, in.tmsi->amf_set, 10);
    set_bits(tmsi.aMFPointer, in.tmsi->amf_pointer, 6);
    set_number(tmsi.fiveG_TMSI, in.tmsi->tmsi, 4);
  }
  if (in.context_request) {
    GSTACK_NGAP_IE(out, InitialUEMessage_IEs, UEContextRequest, ignore, UEContextRequest) =
        ngap_UEContextRequest_requested;
  }
}

void Encoder::operator()(const UplinkNasTransport& in) {
  auto& out = GSTACK_NGAP_MESSAGE(pdu_, initiatingMessage, InitiatingMessage, UplinkNASTransport,
                                  ignore, UplinkNASTransport);
  GSTACK_NGAP_UE_IDS(out, UplinkNASTransport_IEs, reject, in.ue);
  set_octets(GSTACK_NGAP_IE(out, UplinkNASTransport_IEs, NAS_PDU, reject, NAS_PDU), in.nas);
  set_location(GSTACK_NGAP_IE(out, UplinkNASTransport_IEs, UserLocationInformation, ignore,
                              UserLocationInformation),
               in.location);
}

void Encoder::operator()(const NasNonDeliveryIndication& in) {
  auto& out = GSTACK_NGAP_MESSAGE(pdu_, initiatingMessage, InitiatingMessage,
                                  NASNonDeliveryIndication, ignore, NASNonDeliveryIndication);
  GSTACK_NGAP_UE_IDS(out, NASNonDeliveryIndication_IEs, reject, in.ue);
  set_octets(GSTACK_NGAP_IE(out, NASNonDeliveryIndication_IEs, NAS_PDU, ignore, NAS_PDU), in.nas);
  set_cause(GSTACK_NGAP_IE(out, NASNonDeliveryIndication_IEs, Cause, ignore, Cause), in.cause);
}

void Encoder::operator()(const InitialContextSetupResponse& in) {
  auto& out = GSTACK_NGAP_MESSAGE(pdu_, successfulOutcome, SuccessfulOutcome, InitialContextSetup,
                                  reject, InitialContextSetupResponse);
  GSTACK_NGAP_UE_IDS(out, InitialContextSetupResponseIEs, ignore, in.ue);
  LazyList done([&]() -> auto& {
    return GSTACK_NGAP_IE(out, InitialContextSetupResponseIEs, PDUSessionResourceSetupListCxtRes,
                          ignore, PDUSessionResourceSetupListCxtRes);
  });
  each_ok(in.sessions, [&](const SessionResult& session) {
    auto& item = done.append();
    item.pDUSessionID = session.id;
    setup_response(session, in.findings, item.pDUSessionResourceSetupResponseTransfer);
  });
  LazyList failed([&]() -> auto& {
    return GSTACK_NGAP_IE(out, InitialContextSetupResponseIEs,
                          PDUSessionResourceFailedToSetupListCxtRes, ignore,
                          PDUSessionResourceFailedToSetupListCxtRes);
  });
  each_failed(in.sessions, in.findings, [&](PduSessionId id, NgapCause cause, const auto& ies) {
    auto& item = failed.append();
    item.pDUSessionID = id;
    unsuccessful<ngap_PDUSessionResourceSetupUnsuccessfulTransfer_t>(
        cause, ies, item.pDUSessionResourceSetupUnsuccessfulTransfer);
  });
  GSTACK_NGAP_FINDINGS(out, InitialContextSetupResponseIEs, in.findings);
}

void Encoder::operator()(const InitialContextSetupFailure& in) {
  auto& out = GSTACK_NGAP_MESSAGE(pdu_, unsuccessfulOutcome, UnsuccessfulOutcome,
                                  InitialContextSetup, reject, InitialContextSetupFailure);
  GSTACK_NGAP_UE_IDS(out, InitialContextSetupFailureIEs, ignore, in.ue);
  LazyList failed([&]() -> auto& {
    return GSTACK_NGAP_IE(out, InitialContextSetupFailureIEs,
                          PDUSessionResourceFailedToSetupListCxtFail, ignore,
                          PDUSessionResourceFailedToSetupListCxtFail);
  });
  each_failed(in.sessions, in.findings, [&](PduSessionId id, NgapCause cause, const auto& ies) {
    auto& item = failed.append();
    item.pDUSessionID = id;
    unsuccessful<ngap_PDUSessionResourceSetupUnsuccessfulTransfer_t>(
        cause, ies, item.pDUSessionResourceSetupUnsuccessfulTransfer);
  });
  set_cause(GSTACK_NGAP_IE(out, InitialContextSetupFailureIEs, Cause, ignore, Cause), in.cause);
  GSTACK_NGAP_FINDINGS(out, InitialContextSetupFailureIEs, in.findings);
}

void Encoder::operator()(const UeContextReleaseRequest& in) {
  auto& out = GSTACK_NGAP_MESSAGE(pdu_, initiatingMessage, InitiatingMessage,
                                  UEContextReleaseRequest, ignore, UEContextReleaseRequest);
  GSTACK_NGAP_UE_IDS(out, UEContextReleaseRequest_IEs, reject, in.ue);
  LazyList sessions([&]() -> auto& {
    return GSTACK_NGAP_IE(out, UEContextReleaseRequest_IEs, PDUSessionResourceListCxtRelReq, reject,
                          PDUSessionResourceListCxtRelReq);
  });
  for (const PduSessionId id : in.sessions) sessions.append().pDUSessionID = id;
  set_cause(GSTACK_NGAP_IE(out, UEContextReleaseRequest_IEs, Cause, ignore, Cause), in.cause);
}

void Encoder::operator()(const UeContextReleaseComplete& in) {
  auto& out = GSTACK_NGAP_MESSAGE(pdu_, successfulOutcome, SuccessfulOutcome, UEContextRelease,
                                  reject, UEContextReleaseComplete);
  GSTACK_NGAP_UE_IDS(out, UEContextReleaseComplete_IEs, ignore, in.ue);
  GSTACK_NGAP_LOCATION(out, UEContextReleaseComplete_IEs, in.location);
  LazyList sessions([&]() -> auto& {
    return GSTACK_NGAP_IE(out, UEContextReleaseComplete_IEs, PDUSessionResourceListCxtRelCpl,
                          reject, PDUSessionResourceListCxtRelCpl);
  });
  for (const PduSessionId id : in.sessions) sessions.append().pDUSessionID = id;
  GSTACK_NGAP_FINDINGS(out, UEContextReleaseComplete_IEs, in.findings);
}

void Encoder::operator()(const UeContextModificationResponse& in) {
  auto& out = GSTACK_NGAP_MESSAGE(pdu_, successfulOutcome, SuccessfulOutcome, UEContextModification,
                                  reject, UEContextModificationResponse);
  GSTACK_NGAP_UE_IDS(out, UEContextModificationResponseIEs, ignore, in.ue);
  GSTACK_NGAP_FINDINGS(out, UEContextModificationResponseIEs, in.findings);
}

void Encoder::operator()(const UeContextModificationFailure& in) {
  auto& out = GSTACK_NGAP_MESSAGE(pdu_, unsuccessfulOutcome, UnsuccessfulOutcome,
                                  UEContextModification, reject, UEContextModificationFailure);
  GSTACK_NGAP_UE_IDS(out, UEContextModificationFailureIEs, ignore, in.ue);
  set_cause(GSTACK_NGAP_IE(out, UEContextModificationFailureIEs, Cause, ignore, Cause), in.cause);
  GSTACK_NGAP_FINDINGS(out, UEContextModificationFailureIEs, in.findings);
}

void Encoder::operator()(const PduSessionResourceSetupResponse& in) {
  auto& out = GSTACK_NGAP_MESSAGE(pdu_, successfulOutcome, SuccessfulOutcome,
                                  PDUSessionResourceSetup, reject, PDUSessionResourceSetupResponse);
  GSTACK_NGAP_UE_IDS(out, PDUSessionResourceSetupResponseIEs, ignore, in.ue);
  LazyList done([&]() -> auto& {
    return GSTACK_NGAP_IE(out, PDUSessionResourceSetupResponseIEs, PDUSessionResourceSetupListSURes,
                          ignore, PDUSessionResourceSetupListSURes);
  });
  each_ok(in.sessions, [&](const SessionResult& session) {
    auto& item = done.append();
    item.pDUSessionID = session.id;
    setup_response(session, in.findings, item.pDUSessionResourceSetupResponseTransfer);
  });
  LazyList failed([&]() -> auto& {
    return GSTACK_NGAP_IE(out, PDUSessionResourceSetupResponseIEs,
                          PDUSessionResourceFailedToSetupListSURes, ignore,
                          PDUSessionResourceFailedToSetupListSURes);
  });
  each_failed(in.sessions, in.findings, [&](PduSessionId id, NgapCause cause, const auto& ies) {
    auto& item = failed.append();
    item.pDUSessionID = id;
    unsuccessful<ngap_PDUSessionResourceSetupUnsuccessfulTransfer_t>(
        cause, ies, item.pDUSessionResourceSetupUnsuccessfulTransfer);
  });
  GSTACK_NGAP_FINDINGS(out, PDUSessionResourceSetupResponseIEs, in.findings);
  GSTACK_NGAP_LOCATION(out, PDUSessionResourceSetupResponseIEs, in.location);
}

void Encoder::operator()(const PduSessionResourceReleaseResponse& in) {
  auto& out =
      GSTACK_NGAP_MESSAGE(pdu_, successfulOutcome, SuccessfulOutcome, PDUSessionResourceRelease,
                          reject, PDUSessionResourceReleaseResponse);
  GSTACK_NGAP_UE_IDS(out, PDUSessionResourceReleaseResponseIEs, ignore, in.ue);
  auto& list = GSTACK_NGAP_IE(out, PDUSessionResourceReleaseResponseIEs,
                              PDUSessionResourceReleasedListRelRes, ignore,
                              PDUSessionResourceReleasedListRelRes);
  for (const PduSessionId id : in.sessions) {
    auto& item = asn1::append(list);
    item.pDUSessionID = id;
    contain(asn1::make<ngap_PDUSessionResourceReleaseResponseTransfer_t>(),
            item.pDUSessionResourceReleaseResponseTransfer);
  }
  GSTACK_NGAP_LOCATION(out, PDUSessionResourceReleaseResponseIEs, in.location);
  GSTACK_NGAP_FINDINGS(out, PDUSessionResourceReleaseResponseIEs, in.findings);
}

void Encoder::operator()(const PduSessionResourceModifyResponse& in) {
  auto& out =
      GSTACK_NGAP_MESSAGE(pdu_, successfulOutcome, SuccessfulOutcome, PDUSessionResourceModify,
                          reject, PDUSessionResourceModifyResponse);
  GSTACK_NGAP_UE_IDS(out, PDUSessionResourceModifyResponseIEs, ignore, in.ue);
  LazyList done([&]() -> auto& {
    return GSTACK_NGAP_IE(out, PDUSessionResourceModifyResponseIEs,
                          PDUSessionResourceModifyListModRes, ignore,
                          PDUSessionResourceModifyListModRes);
  });
  each_ok(in.sessions, [&](const SessionResult& session) {
    auto& item = done.append();
    item.pDUSessionID = session.id;
    modify_response(session, in.findings, item.pDUSessionResourceModifyResponseTransfer);
  });
  LazyList failed([&]() -> auto& {
    return GSTACK_NGAP_IE(out, PDUSessionResourceModifyResponseIEs,
                          PDUSessionResourceFailedToModifyListModRes, ignore,
                          PDUSessionResourceFailedToModifyListModRes);
  });
  each_failed(in.sessions, in.findings, [&](PduSessionId id, NgapCause cause, const auto& ies) {
    auto& item = failed.append();
    item.pDUSessionID = id;
    unsuccessful<ngap_PDUSessionResourceModifyUnsuccessfulTransfer_t>(
        cause, ies, item.pDUSessionResourceModifyUnsuccessfulTransfer);
  });
  GSTACK_NGAP_LOCATION(out, PDUSessionResourceModifyResponseIEs, in.location);
  GSTACK_NGAP_FINDINGS(out, PDUSessionResourceModifyResponseIEs, in.findings);
}

void Encoder::operator()(const PduSessionResourceNotify& in) {
  auto& out = GSTACK_NGAP_MESSAGE(pdu_, initiatingMessage, InitiatingMessage,
                                  PDUSessionResourceNotify, ignore, PDUSessionResourceNotify);
  GSTACK_NGAP_UE_IDS(out, PDUSessionResourceNotifyIEs, reject, in.ue);
  LazyList changed([&]() -> auto& {
    return GSTACK_NGAP_IE(out, PDUSessionResourceNotifyIEs, PDUSessionResourceNotifyList, reject,
                          PDUSessionResourceNotifyList);
  });
  for (const SessionNotify& session : in.sessions) {
    if (session.session_released) continue;
    auto transfer = asn1::make<ngap_PDUSessionResourceNotifyTransfer_t>();
    if (!session.flows.empty()) {
      auto& flows = asn1::emplace(transfer->qosFlowNotifyList);
      for (const auto& [qfi, fulfilled] : session.flows) {
        auto& flow = asn1::append(flows);
        flow.qosFlowIdentifier = qfi;
        flow.notificationCause =
            fulfilled ? ngap_NotificationCause_fulfilled : ngap_NotificationCause_not_fulfilled;
      }
    }
    set_flows(transfer->qosFlowReleasedList, session.released);
    auto& item = changed.append();
    item.pDUSessionID = session.id;
    contain(transfer, item.pDUSessionResourceNotifyTransfer);
  }
  LazyList released([&]() -> auto& {
    return GSTACK_NGAP_IE(out, PDUSessionResourceNotifyIEs, PDUSessionResourceReleasedListNot,
                          ignore, PDUSessionResourceReleasedListNot);
  });
  for (const SessionNotify& session : in.sessions) {
    if (!session.session_released) continue;
    auto transfer = asn1::make<ngap_PDUSessionResourceNotifyReleasedTransfer_t>();
    set_cause(transfer->cause, *session.session_released);
    auto& item = released.append();
    item.pDUSessionID = session.id;
    contain(transfer, item.pDUSessionResourceNotifyReleasedTransfer);
  }
  GSTACK_NGAP_LOCATION(out, PDUSessionResourceNotifyIEs, in.location);
}

void Encoder::operator()(const UeRadioCapabilityInfoIndication& in) {
  auto& out =
      GSTACK_NGAP_MESSAGE(pdu_, initiatingMessage, InitiatingMessage,
                          UERadioCapabilityInfoIndication, ignore, UERadioCapabilityInfoIndication);
  GSTACK_NGAP_UE_IDS(out, UERadioCapabilityInfoIndicationIEs, reject, in.ue);
  set_octets(GSTACK_NGAP_IE(out, UERadioCapabilityInfoIndicationIEs, UERadioCapability, ignore,
                            UERadioCapability),
             in.radio_capability);
}

void Encoder::operator()(const UeRadioCapabilityCheckResponse& in) {
  auto& out = GSTACK_NGAP_MESSAGE(pdu_, successfulOutcome, SuccessfulOutcome,
                                  UERadioCapabilityCheck, reject, UERadioCapabilityCheckResponse);
  GSTACK_NGAP_UE_IDS(out, UERadioCapabilityCheckResponseIEs, ignore, in.ue);
  GSTACK_NGAP_IE(out, UERadioCapabilityCheckResponseIEs, IMSVoiceSupportIndicator, reject,
                 IMSVoiceSupportIndicator) = in.ims_voice_supported
                                                 ? ngap_IMSVoiceSupportIndicator_supported
                                                 : ngap_IMSVoiceSupportIndicator_not_supported;
  GSTACK_NGAP_FINDINGS(out, UERadioCapabilityCheckResponseIEs, in.findings);
}

}  // namespace

Result<Bytes> encode(const UplinkMessage& message) {
  auto pdu = asn1::make<ngap_NGAP_PDU_t>();
  Encoder encoder(*pdu);
  std::visit(encoder, message);
  if (encoder.error()) return *encoder.error();
  return encode_value(*pdu);
}

}  // namespace gstack::ran::ngap
