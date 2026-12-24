#include "ran/ngap/codec/transfers.h"

#include <ngap_PDUSessionResourceModifyRequestTransfer.h>
#include <ngap_PDUSessionResourceSetupRequestTransfer.h>
#include <ngap_ProtocolExtensionContainer.h>
#include <ngap_ProtocolIE-Container.h>
#include <ngap_ProtocolIE-Field.h>
#include <ngap_QosFlowAddOrModifyRequestItem.h>
#include <ngap_QosFlowAddOrModifyRequestList.h>
#include <ngap_QosFlowListWithCause.h>
#include <ngap_QosFlowSetupRequestItem.h>
#include <ngap_QosFlowSetupRequestList.h>
#include <ngap_QosFlowWithCauseItem.h>
#include <ngap_UL-NGU-UP-TNLModifyItem.h>
#include <ngap_UL-NGU-UP-TNLModifyList.h>

#include <algorithm>
#include <optional>
#include <vector>

#include "ran/ngap/codec/reader.h"

namespace gstack::ran::ngap {
namespace {

using Refused = std::vector<QosFlowCause>;

template <class List>
bool lists(const List& list, ngap_QosFlowIdentifier_t qfi, size_t times = 1) {
  const auto flows = items(list);
  return std::count_if(flows.begin(), flows.end(), [&](const auto* item) {
           return item->qosFlowIdentifier == qfi;
         }) >= static_cast<ptrdiff_t>(times);
}

constexpr NgapCause kRepeated = cause_of(RadioNetworkCause::MultipleQosFlowIdInstances);

// A flow that is in the list more than once is reported once.
void refuse(Qfi qfi, NgapCause cause, Refused& refused) {
  const bool again = std::any_of(refused.begin(), refused.end(),
                                 [&](const QosFlowCause& flow) { return flow.qfi == qfi; });
  if (!again) refused.push_back({qfi, cause});
}

// Reads the parameters of a flow and puts it into one of the lists. They are read for a repeated
// flow too: what is wrong in them counts for the list (10.3.1). Returns false if the list cannot be
// used.
bool read_flow(Reader& read, const ngap_QosFlowLevelQosParameters_t& in, QosFlowSetup flow,
               bool repeated, std::vector<QosFlowSetup>& flows, Refused& refused) {
  std::optional<NgapCause> cause;
  if (!read.qos(in, flow, cause)) return false;
  if (repeated) cause = kRepeated;
  if (cause) {
    refuse(flow.qfi, *cause, refused);
  } else {
    flows.push_back(flow);
  }
  return true;
}

bool read_flows(Reader& read, const ngap_QosFlowSetupRequestList_t& in,
                std::vector<QosFlowSetup>& flows, Refused& refused) {
  flows.clear();
  refused.clear();
  for (const auto* item : items(in)) {
    read.extensions(item->iE_Extensions);
    QosFlowSetup flow{};
    if (!read.qfi(item->qosFlowIdentifier, flow.qfi)) return false;
    if (!read_flow(read, *item->qosFlowLevelQosParameters, flow,
                   lists(in, item->qosFlowIdentifier, 2), flows, refused)) {
      return false;
    }
  }
  return true;
}

// Adds a finished transfer to the notes, or refuses its session.
std::optional<Findings::Session> finish(PduSessionId id, const Faults& faults,
                                        std::optional<NgapCause> failure, const Refused& refused,
                                        TransferNotes& notes) {
  const auto& ignored = faults.ignored();
  notes.ignored.insert(notes.ignored.end(), ignored.begin(), ignored.end());
  if (faults.rejected()) return Findings::Session{id, faults.cause(), faults.reported()};
  auto& reported = notes.findings.ies;
  reported.insert(reported.end(), faults.reported().begin(), faults.reported().end());
  if (failure) return Findings::Session{id, *failure, {}};
  for (const QosFlowCause& flow : refused) {
    notes.findings.flows.push_back({id, flow.qfi, flow.cause});
  }
  return std::nullopt;
}

Findings::Session undecodable(PduSessionId id) {
  return {id, cause_of(ProtocolCause::TransferSyntaxError), {}};
}

}  // namespace

std::optional<Findings::Session> read_transfer(const OCTET_STRING_t& in, SessionSetup& out,
                                               TransferNotes& notes) {
  asn1::UnknownValues unknown;
  const auto transfer =
      asn1::decode_aper<ngap_PDUSessionResourceSetupRequestTransfer_t>({in.buf, in.size}, unknown);
  if (!transfer) return undecodable(out.id);
  Faults faults;
  Reader read(unknown, faults);
  Refused refused;
  read_ies(transfer.value()->protocolIEs,
           ngap_PDUSessionResourceSetupRequestTransferIEs__value_PR_asn1cUnknown,
           {{ngap_ProtocolIE_ID_id_UL_NGU_UP_TNLInformation, Criticality::Reject},
            {ngap_ProtocolIE_ID_id_PDUSessionType, Criticality::Reject},
            {ngap_ProtocolIE_ID_id_QosFlowSetupRequestList, Criticality::Reject}},
           faults, [&](const auto& ie) {
             const auto& value = ie.value.choice;
             switch (ie.id) {
               case ngap_ProtocolIE_ID_id_PDUSessionAggregateMaximumBitRate:
                 return read.ambr(*value.PDUSessionAggregateMaximumBitRate, out.ambr);
               case ngap_ProtocolIE_ID_id_UL_NGU_UP_TNLInformation:
                 return read.tunnel(*value.UPTransportLayerInformation, out.ul);
               case ngap_ProtocolIE_ID_id_PDUSessionType:
                 // ipv4, ipv6, ipv4v6; Ethernet and Unstructured are not supported.
                 if (!read.known(*value.PDUSessionType) ||
                     *value.PDUSessionType > ngap_PDUSessionType_ipv4v6) {
                   return false;
                 }
                 out.type = static_cast<PduSessionType>(*value.PDUSessionType);
                 return true;
               case ngap_ProtocolIE_ID_id_SecurityIndication:
                 return read.security_policy(*value.SecurityIndication, out.security);
               case ngap_ProtocolIE_ID_id_QosFlowSetupRequestList:
                 return read_flows(read, *value.QosFlowSetupRequestList, out.flows, refused);
               // Understood without effect: a second tunnel is an offer (8.2.1.2), the gNB has one
               // N3 network, and the third one is for handover only (9.3.4.1).
               case ngap_ProtocolIE_ID_id_AdditionalUL_NGU_UP_TNLInformation:
               case ngap_ProtocolIE_ID_id_NetworkInstance:
               case ngap_ProtocolIE_ID_id_DataForwardingNotPossible:
                 return true;
               default:
                 return false;
             }
           });

  std::optional<NgapCause> failure;
  const bool non_gbr = std::any_of(out.flows.begin(), out.flows.end(),
                                   [](const QosFlowSetup& flow) { return !flow.qos.gbr; });
  if (out.flows.empty() && !refused.empty()) {
    failure = refused.front().cause;
  } else if (non_gbr && !out.ambr) {  // 8.2.1.4
    failure = cause_of(RadioNetworkCause::InvalidQosCombination);
  }
  if (!non_gbr) out.ambr.reset();  // ignored (9.3.4.1)
  return finish(out.id, faults, failure, refused, notes);
}

std::optional<Findings::Session> read_transfer(const OCTET_STRING_t& in, SessionModify& out,
                                               std::vector<Qfi>& flows_without_qos,
                                               TransferNotes& notes) {
  asn1::UnknownValues unknown;
  const auto transfer =
      asn1::decode_aper<ngap_PDUSessionResourceModifyRequestTransfer_t>({in.buf, in.size}, unknown);
  if (!transfer) return undecodable(out.id);
  Faults faults;
  Reader read(unknown, faults);
  const ngap_QosFlowAddOrModifyRequestList_t* add = nullptr;
  const ngap_QosFlowListWithCause_t* release = nullptr;
  Refused refused;

  // Both lists are there when this runs: a flow in both is not released (8.2.3.4).
  const auto read_add = [&] {
    for (const auto* item : items(*add)) {
      read.extensions(item->iE_Extensions);
      QosFlowSetup flow{};
      if (!read.qfi(item->qosFlowIdentifier, flow.qfi)) return false;
      const bool repeated = lists(*add, item->qosFlowIdentifier, 2) ||
                            (release != nullptr && lists(*release, item->qosFlowIdentifier));
      if (item->qosFlowLevelQosParameters != nullptr) {
        if (!read_flow(read, *item->qosFlowLevelQosParameters, flow, repeated, out.add_or_modify,
                       refused)) {
          return false;
        }
      } else if (repeated) {
        refuse(flow.qfi, kRepeated, refused);
      } else {
        flows_without_qos.push_back(flow.qfi);
      }
    }
    return true;
  };
  const auto read_release = [&] {
    for (const auto* item : items(*release)) {
      read.extensions(item->iE_Extensions);
      QosFlowCause flow{0, cause_of(RadioNetworkCause::Unspecified)};
      if (!read.qfi(item->qosFlowIdentifier, flow.qfi)) return false;
      read.cause(item->cause, flow.cause);
      const bool again =
          std::any_of(out.release.begin(), out.release.end(),
                      [&](const QosFlowCause& other) { return other.qfi == flow.qfi; });
      if (!again && (add == nullptr || !lists(*add, item->qosFlowIdentifier))) {
        out.release.push_back(flow);
      }
    }
    return true;
  };

  const auto& container = transfer.value()->protocolIEs;
  for (const auto* ie : items(container)) {
    if (ie->id == ngap_ProtocolIE_ID_id_QosFlowAddOrModifyRequestList) {
      add = ie->value.choice.QosFlowAddOrModifyRequestList;
    } else if (ie->id == ngap_ProtocolIE_ID_id_QosFlowToReleaseList) {
      release = ie->value.choice.QosFlowListWithCause;
    }
  }
  read_ies(container, ngap_PDUSessionResourceModifyRequestTransferIEs__value_PR_asn1cUnknown, {},
           faults, [&](const auto& ie) {
             const auto& value = ie.value.choice;
             switch (ie.id) {
               case ngap_ProtocolIE_ID_id_PDUSessionAggregateMaximumBitRate:
                 return read.ambr(*value.PDUSessionAggregateMaximumBitRate, out.ambr);
               case ngap_ProtocolIE_ID_id_UL_NGU_UP_TNLModifyList: {
                 // Each item is for the tunnel with this DL end, and a session has one.
                 const auto tunnels = items(*value.UL_NGU_UP_TNLModifyList);
                 if (tunnels.size() != 1) return false;
                 read.extensions(tunnels.front()->iE_Extensions);
                 GtpTunnel ul{}, dl{};
                 if (!read.tunnel(tunnels.front()->uL_NGU_UP_TNLInformation, ul) ||
                     !read.tunnel(tunnels.front()->dL_NGU_UP_TNLInformation, dl)) {
                   return false;
                 }
                 out.ul = ul;
                 return true;
               }
               case ngap_ProtocolIE_ID_id_QosFlowAddOrModifyRequestList:
                 if (read_add()) return true;
                 out.add_or_modify.clear();
                 flows_without_qos.clear();
                 refused.clear();
                 return false;
               case ngap_ProtocolIE_ID_id_QosFlowToReleaseList:
                 if (read_release()) return true;
                 out.release.clear();
                 return false;
               case ngap_ProtocolIE_ID_id_SecurityIndication:
                 return read.security_policy(*value.SecurityIndication, out.security);
               // As in a setup.
               case ngap_ProtocolIE_ID_id_AdditionalUL_NGU_UP_TNLInformation:
               case ngap_ProtocolIE_ID_id_NetworkInstance:
                 return true;
               default:
                 return false;
             }
           });

  // Nothing of the request is left (8.2.3.2).
  std::optional<NgapCause> failure;
  if (!refused.empty() && !out.ambr && !out.ul && !out.security && out.add_or_modify.empty() &&
      out.release.empty() && flows_without_qos.empty()) {
    failure = refused.front().cause;
  }
  return finish(out.id, faults, failure, refused, notes);
}

}  // namespace gstack::ran::ngap
