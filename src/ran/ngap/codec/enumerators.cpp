#include <ngap_CauseProtocol.h>
#include <ngap_CauseRadioNetwork.h>
#include <ngap_ConfidentialityProtectionIndication.h>
#include <ngap_Criticality.h>
#include <ngap_IntegrityProtectionIndication.h>
#include <ngap_OverloadAction.h>
#include <ngap_PDUSessionType.h>
#include <ngap_ProcedureCode.h>
#include <ngap_RRCEstablishmentCause.h>
#include <ngap_TriggeringMessage.h>
#include <ngap_TypeOfError.h>

#include "ran/ngap/codec/messages.h"

// The codec casts between our enumerators and those of the generated code; this keeps them equal.
namespace gstack::ran::ngap {
namespace {

template <class Ours>
constexpr bool same(Ours ours, long generated) {
  return static_cast<long>(ours) == generated;
}

static_assert(same(Procedure::AmfConfigurationUpdate,
                   ngap_ProcedureCode_id_AMFConfigurationUpdate));
static_assert(same(Procedure::AmfStatusIndication, ngap_ProcedureCode_id_AMFStatusIndication));
static_assert(same(Procedure::DownlinkNasTransport, ngap_ProcedureCode_id_DownlinkNASTransport));
static_assert(same(Procedure::ErrorIndication, ngap_ProcedureCode_id_ErrorIndication));
static_assert(same(Procedure::InitialContextSetup, ngap_ProcedureCode_id_InitialContextSetup));
static_assert(same(Procedure::InitialUeMessage, ngap_ProcedureCode_id_InitialUEMessage));
static_assert(same(Procedure::NasNonDeliveryIndication,
                   ngap_ProcedureCode_id_NASNonDeliveryIndication));
static_assert(same(Procedure::NgReset, ngap_ProcedureCode_id_NGReset));
static_assert(same(Procedure::NgSetup, ngap_ProcedureCode_id_NGSetup));
static_assert(same(Procedure::OverloadStart, ngap_ProcedureCode_id_OverloadStart));
static_assert(same(Procedure::OverloadStop, ngap_ProcedureCode_id_OverloadStop));
static_assert(same(Procedure::Paging, ngap_ProcedureCode_id_Paging));
static_assert(same(Procedure::PduSessionResourceModify,
                   ngap_ProcedureCode_id_PDUSessionResourceModify));
static_assert(same(Procedure::PduSessionResourceRelease,
                   ngap_ProcedureCode_id_PDUSessionResourceRelease));
static_assert(same(Procedure::PduSessionResourceSetup,
                   ngap_ProcedureCode_id_PDUSessionResourceSetup));
static_assert(same(Procedure::PduSessionResourceNotify,
                   ngap_ProcedureCode_id_PDUSessionResourceNotify));
static_assert(same(Procedure::RanConfigurationUpdate,
                   ngap_ProcedureCode_id_RANConfigurationUpdate));
static_assert(same(Procedure::UeContextModification, ngap_ProcedureCode_id_UEContextModification));
static_assert(same(Procedure::UeContextRelease, ngap_ProcedureCode_id_UEContextRelease));
static_assert(same(Procedure::UeContextReleaseRequest,
                   ngap_ProcedureCode_id_UEContextReleaseRequest));
static_assert(same(Procedure::UeRadioCapabilityCheck,
                   ngap_ProcedureCode_id_UERadioCapabilityCheck));
static_assert(same(Procedure::UeRadioCapabilityInfoIndication,
                   ngap_ProcedureCode_id_UERadioCapabilityInfoIndication));
static_assert(same(Procedure::UplinkNasTransport, ngap_ProcedureCode_id_UplinkNASTransport));

static_assert(same(TriggeringMessage::Initiating, ngap_TriggeringMessage_initiating_message));
static_assert(same(TriggeringMessage::SuccessfulOutcome,
                   ngap_TriggeringMessage_successful_outcome));
static_assert(same(TriggeringMessage::UnsuccessfulOutcome,
                   ngap_TriggeringMessage_unsuccessful_outcome));
static_assert(same(Criticality::Reject, ngap_Criticality_reject));
static_assert(same(Criticality::Ignore, ngap_Criticality_ignore));
static_assert(same(Criticality::Notify, ngap_Criticality_notify));
static_assert(same(IeError::NotUnderstood, ngap_TypeOfError_not_understood));
static_assert(same(IeError::Missing, ngap_TypeOfError_missing));

static_assert(same(ProtocolCause::TransferSyntaxError, ngap_CauseProtocol_transfer_syntax_error));
static_assert(same(ProtocolCause::AbstractSyntaxErrorReject,
                   ngap_CauseProtocol_abstract_syntax_error_reject));
static_assert(same(ProtocolCause::AbstractSyntaxErrorIgnoreAndNotify,
                   ngap_CauseProtocol_abstract_syntax_error_ignore_and_notify));
static_assert(same(ProtocolCause::MessageNotCompatibleWithReceiverState,
                   ngap_CauseProtocol_message_not_compatible_with_receiver_state));
static_assert(same(ProtocolCause::SemanticError, ngap_CauseProtocol_semantic_error));
static_assert(same(ProtocolCause::FalselyConstructedMessage,
                   ngap_CauseProtocol_abstract_syntax_error_falsely_constructed_message));
static_assert(same(ProtocolCause::Unspecified, ngap_CauseProtocol_unspecified));
static_assert(kUnknownLocalUeNgapId.value == ngap_CauseRadioNetwork_unknown_local_UE_NGAP_ID);
static_assert(kInconsistentRemoteUeNgapId.value ==
              ngap_CauseRadioNetwork_inconsistent_remote_UE_NGAP_ID);

// ran/api/ngap.h
static_assert(same(RadioNetworkCause::Unspecified, ngap_CauseRadioNetwork_unspecified));
static_assert(same(RadioNetworkCause::ReleaseDueToNgranReason,
                   ngap_CauseRadioNetwork_release_due_to_ngran_generated_reason));
static_assert(same(RadioNetworkCause::UserInactivity, ngap_CauseRadioNetwork_user_inactivity));
static_assert(same(RadioNetworkCause::RadioConnectionWithUeLost,
                   ngap_CauseRadioNetwork_radio_connection_with_ue_lost));
static_assert(same(RadioNetworkCause::RadioResourcesNotAvailable,
                   ngap_CauseRadioNetwork_radio_resources_not_available));
static_assert(same(RadioNetworkCause::InvalidQosCombination,
                   ngap_CauseRadioNetwork_invalid_qos_combination));
static_assert(same(RadioNetworkCause::FailureInRadioInterfaceProcedure,
                   ngap_CauseRadioNetwork_failure_in_radio_interface_procedure));
static_assert(same(RadioNetworkCause::UnknownPduSessionId,
                   ngap_CauseRadioNetwork_unknown_PDU_session_ID));
static_assert(same(RadioNetworkCause::UnknownQosFlowId, ngap_CauseRadioNetwork_unkown_qos_flow_ID));
static_assert(same(RadioNetworkCause::MultiplePduSessionIdInstances,
                   ngap_CauseRadioNetwork_multiple_PDU_session_ID_instances));
static_assert(same(RadioNetworkCause::MultipleQosFlowIdInstances,
                   ngap_CauseRadioNetwork_multiple_qos_flow_ID_instances));
static_assert(
    same(RadioNetworkCause::AlgorithmsNotSupported,
         ngap_CauseRadioNetwork_encryption_and_or_integrity_protection_algorithms_not_supported));
static_assert(same(RadioNetworkCause::NotSupported5qi,
                   ngap_CauseRadioNetwork_not_supported_5QI_value));
static_assert(same(RadioNetworkCause::UpIntegrityNotPossible,
                   ngap_CauseRadioNetwork_up_integrity_protection_not_possible));
static_assert(same(RadioNetworkCause::UpConfidentialityNotPossible,
                   ngap_CauseRadioNetwork_up_confidentiality_protection_not_possible));
static_assert(same(RadioNetworkCause::SliceNotSupported,
                   ngap_CauseRadioNetwork_slice_not_supported));
static_assert(same(RadioNetworkCause::ReleaseDueToPreemption,
                   ngap_CauseRadioNetwork_release_due_to_pre_emption));
static_assert(same(EstablishmentCause::Emergency, ngap_RRCEstablishmentCause_emergency));
static_assert(same(EstablishmentCause::HighPriorityAccess,
                   ngap_RRCEstablishmentCause_highPriorityAccess));
static_assert(same(EstablishmentCause::MtAccess, ngap_RRCEstablishmentCause_mt_Access));
static_assert(same(EstablishmentCause::MoSignalling, ngap_RRCEstablishmentCause_mo_Signalling));
static_assert(same(EstablishmentCause::MoData, ngap_RRCEstablishmentCause_mo_Data));
static_assert(same(EstablishmentCause::MoVoiceCall, ngap_RRCEstablishmentCause_mo_VoiceCall));
static_assert(same(EstablishmentCause::MoVideoCall, ngap_RRCEstablishmentCause_mo_VideoCall));
static_assert(same(EstablishmentCause::MoSms, ngap_RRCEstablishmentCause_mo_SMS));
static_assert(same(EstablishmentCause::MpsPriorityAccess,
                   ngap_RRCEstablishmentCause_mps_PriorityAccess));
static_assert(same(EstablishmentCause::McsPriorityAccess,
                   ngap_RRCEstablishmentCause_mcs_PriorityAccess));
static_assert(same(PduSessionType::Ipv4, ngap_PDUSessionType_ipv4));
static_assert(same(PduSessionType::Ipv6, ngap_PDUSessionType_ipv6));
static_assert(same(PduSessionType::Ipv4v6, ngap_PDUSessionType_ipv4v6));
static_assert(same(UpPolicy::Required, ngap_IntegrityProtectionIndication_required));
static_assert(same(UpPolicy::Preferred, ngap_IntegrityProtectionIndication_preferred));
static_assert(same(UpPolicy::NotNeeded, ngap_IntegrityProtectionIndication_not_needed));
static_assert(same(UpPolicy::Required, ngap_ConfidentialityProtectionIndication_required));
static_assert(same(UpPolicy::Preferred, ngap_ConfidentialityProtectionIndication_preferred));
static_assert(same(UpPolicy::NotNeeded, ngap_ConfidentialityProtectionIndication_not_needed));

}  // namespace
}  // namespace gstack::ran::ngap
