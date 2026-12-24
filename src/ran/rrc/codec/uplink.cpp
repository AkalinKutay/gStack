#include "ran/rrc/codec/uplink.h"

#include <rrc_RRCReconfigurationComplete.h>
#include <rrc_RRCReestablishmentComplete.h>
#include <rrc_RRCReestablishmentRequest.h>
#include <rrc_RRCResumeRequest.h>
#include <rrc_RRCSetupComplete-IEs.h>
#include <rrc_RRCSetupComplete.h>
#include <rrc_RRCSetupRequest.h>
#include <rrc_RegisteredAMF.h>
#include <rrc_S-NSSAI.h>
#include <rrc_SecurityModeComplete.h>
#include <rrc_SecurityModeFailure.h>
#include <rrc_UECapabilityInformation-IEs.h>
#include <rrc_UECapabilityInformation.h>
#include <rrc_UL-CCCH-Message.h>
#include <rrc_UL-DCCH-Message.h>
#include <rrc_ULDedicatedMessageSegment-r16-IEs.h>
#include <rrc_ULDedicatedMessageSegment-r16.h>
#include <rrc_ULInformationTransfer-IEs.h>
#include <rrc_ULInformationTransfer.h>

#include <optional>
#include <type_traits>
#include <utility>
#include <vector>

#include "ran/rrc/codec/fields.h"
#include "ran/rrc/codec/rat_container.h"

namespace gstack::ran::rrc {
namespace {

Error unsupported(const char* what) { return Error{Errc::unsupported, what}; }

// The gNB has only the first alternative of criticalExtensions; the other one is of the future.
template <class Extensions, class Contents>
const Contents* known(const Extensions& extensions, const Contents* first) {
  return static_cast<int>(extensions.present) == 1 ? first : nullptr;
}

// Both start with the ten causes of EstablishmentCause, but rna-Update stands between them in
// ResumeCause.
std::optional<EstablishmentCause> establishment_cause(long value) {
  if (value < rrc_EstablishmentCause_emergency ||
      value > rrc_EstablishmentCause_mcs_PriorityAccess) {
    return std::nullopt;
  }
  return static_cast<EstablishmentCause>(value);
}
std::optional<EstablishmentCause> resume_cause(long value) {
  if (value == rrc_ResumeCause_rna_Update || value > rrc_ResumeCause_mcs_PriorityAccess) {
    return std::nullopt;
  }
  return establishment_cause(value > rrc_ResumeCause_rna_Update ? value - 1 : value);
}

FiveGSTmsi s_tmsi_from(uint64_t bits) {
  return {.amf_set = static_cast<uint16_t>(bits >> 38 & 0x3FF),
          .amf_pointer = static_cast<uint8_t>(bits >> 32 & 0x3F),
          .tmsi = static_cast<uint32_t>(bits)};
}

// nullopt: without mcc, which only the entries of a list may lack
std::optional<Plmn> plmn_from(const rrc_PLMN_Identity_t& in) {
  if (in.mcc == nullptr) return std::nullopt;
  Plmn plmn{};
  for (const long* const digit : items(*in.mcc)) {
    plmn.mcc = static_cast<uint16_t>(10L * plmn.mcc + *digit);
  }
  for (const long* const digit : items(in.mnc)) {
    plmn.mnc = static_cast<uint16_t>(10L * plmn.mnc + *digit);
  }
  plmn.mnc_digits = static_cast<uint8_t>(in.mnc.list.count);
  return plmn;
}

Result<UlDcchMessage> setup_complete(const rrc_RRCSetupComplete_t& in) {
  const auto* const ies =
      known(in.criticalExtensions, in.criticalExtensions.choice.rrcSetupComplete);
  if (ies == nullptr) return unsupported("RRCSetupComplete: critical extension");
  SetupComplete out{.transaction = static_cast<uint8_t>(in.rrc_TransactionIdentifier),
                    .selected_plmn = static_cast<uint8_t>(ies->selectedPLMN_Identity),
                    .registered_amf = std::nullopt,
                    .mapped_guami = ies->guami_Type != nullptr &&
                                    *ies->guami_Type == rrc_RRCSetupComplete_IEs__guami_Type_mapped,
                    .slices = {},
                    .s_tmsi = std::nullopt,
                    .s_tmsi_high = std::nullopt,
                    .nas = to_bytes(ies->dedicatedNAS_Message)};
  if (const auto* const amf = ies->registeredAMF; amf != nullptr) {
    // AMF-Identifier: region 8, set 10, pointer 6 bits (TS 23.003 V17.11.0 2.10.1)
    const uint64_t identifier = bits_of(amf->amf_Identifier);
    auto& registered = out.registered_amf.emplace();
    if (amf->plmn_Identity != nullptr) registered.plmn = plmn_from(*amf->plmn_Identity);
    registered.region = static_cast<uint8_t>(identifier >> 16);
    registered.set = static_cast<uint16_t>(identifier >> 6 & 0x3FF);
    registered.pointer = static_cast<uint8_t>(identifier & 0x3F);
  }
  if (ies->s_NSSAI_List != nullptr) {
    for (const rrc_S_NSSAI_t* const item : items(*ies->s_NSSAI_List)) {
      const rrc_S_NSSAI_t& slice = *item;
      if (slice.present == rrc_S_NSSAI_PR_sst) {
        out.slices.push_back(
            {.sst = static_cast<uint8_t>(bits_of(slice.choice.sst)), .has_sd = false, .sd = 0});
      } else if (slice.present == rrc_S_NSSAI_PR_sst_SD) {
        const uint64_t bits = bits_of(slice.choice.sst_SD);
        out.slices.push_back({.sst = static_cast<uint8_t>(bits >> 24),
                              .has_sd = true,
                              .sd = static_cast<uint32_t>(bits & 0xFFFFFF)});
      }
    }
  }
  if (const auto* const tmsi = ies->ng_5G_S_TMSI_Value; tmsi != nullptr) {
    if (tmsi->present == rrc_RRCSetupComplete_IEs__ng_5G_S_TMSI_Value_PR_ng_5G_S_TMSI) {
      out.s_tmsi = s_tmsi_from(bits_of(tmsi->choice.ng_5G_S_TMSI));
    } else if (tmsi->present ==
               rrc_RRCSetupComplete_IEs__ng_5G_S_TMSI_Value_PR_ng_5G_S_TMSI_Part2) {
      out.s_tmsi_high = static_cast<uint16_t>(bits_of(tmsi->choice.ng_5G_S_TMSI_Part2));
    }
  }
  return UlDcchMessage{std::move(out)};
}

Result<UlDcchMessage> capability_information(const rrc_UECapabilityInformation_t& in) {
  const auto* const ies =
      known(in.criticalExtensions, in.criticalExtensions.choice.ueCapabilityInformation);
  if (ies == nullptr) return unsupported("UECapabilityInformation: critical extension");
  const auto* const rats = ies->ue_CapabilityRAT_ContainerList;
  return UlDcchMessage{CapabilityInformation{
      .transaction = static_cast<uint8_t>(in.rrc_TransactionIdentifier),
      .rats = rats != nullptr ? rat_capabilities(*rats) : std::vector<RatCapability>{}}};
}

Result<UlDcchMessage> information_transfer(const rrc_ULInformationTransfer_t& in) {
  const auto* const ies =
      known(in.criticalExtensions, in.criticalExtensions.choice.ulInformationTransfer);
  if (ies == nullptr) return unsupported("ULInformationTransfer: critical extension");
  if (ies->dedicatedNAS_Message == nullptr) {
    return unsupported("ULInformationTransfer: without a NAS message");
  }
  return UlDcchMessage{UlInformationTransfer{to_bytes(*ies->dedicatedNAS_Message)}};
}

Result<UlDcchMessage> message_segment(const rrc_ULDedicatedMessageSegment_r16_t& in) {
  const auto* const ies =
      known(in.criticalExtensions, in.criticalExtensions.choice.ulDedicatedMessageSegment_r16);
  if (ies == nullptr) return unsupported("ULDedicatedMessageSegment: critical extension");
  return UlDcchMessage{UlMessageSegment{
      .number = static_cast<uint8_t>(ies->segmentNumber_r16),
      .last = ies->rrc_MessageSegmentType_r16 ==
              rrc_ULDedicatedMessageSegment_r16_IEs__rrc_MessageSegmentType_r16_lastSegment,
      .container = to_bytes(ies->rrc_MessageSegmentContainer_r16)}};
}

// Messages whose contents do not matter: only what they answer
template <class Out, class In>
Result<UlDcchMessage> answer(const In& in) {
  if (static_cast<int>(in.criticalExtensions.present) != 1) {
    return unsupported("a critical extension of a later release");
  }
  return UlDcchMessage{Out{static_cast<uint8_t>(in.rrc_TransactionIdentifier)}};
}

using C1 = std::remove_pointer_t<decltype(decltype(rrc_UL_DCCH_MessageType_t::choice)::c1)>;

Result<UlDcchMessage> decode_c1(const C1& c1) {
  switch (c1.present) {
    case rrc_UL_DCCH_MessageType__c1_PR_rrcReconfigurationComplete:
      return answer<ReconfigurationComplete>(*c1.choice.rrcReconfigurationComplete);
    case rrc_UL_DCCH_MessageType__c1_PR_rrcSetupComplete:
      return setup_complete(*c1.choice.rrcSetupComplete);
    case rrc_UL_DCCH_MessageType__c1_PR_rrcReestablishmentComplete:
      return answer<ReestablishmentComplete>(*c1.choice.rrcReestablishmentComplete);
    case rrc_UL_DCCH_MessageType__c1_PR_securityModeComplete:
      return answer<SecurityModeComplete>(*c1.choice.securityModeComplete);
    case rrc_UL_DCCH_MessageType__c1_PR_securityModeFailure:
      return answer<SecurityModeFailure>(*c1.choice.securityModeFailure);
    case rrc_UL_DCCH_MessageType__c1_PR_ulInformationTransfer:
      return information_transfer(*c1.choice.ulInformationTransfer);
    case rrc_UL_DCCH_MessageType__c1_PR_ueCapabilityInformation:
      return capability_information(*c1.choice.ueCapabilityInformation);
    // Nothing that the gNB configures makes a UE send these.
    case rrc_UL_DCCH_MessageType__c1_PR_measurementReport:
      return unsupported("MeasurementReport");
    case rrc_UL_DCCH_MessageType__c1_PR_counterCheckResponse:
      return unsupported("CounterCheckResponse");
    case rrc_UL_DCCH_MessageType__c1_PR_rrcResumeComplete:
      return unsupported("RRCResumeComplete");
    case rrc_UL_DCCH_MessageType__c1_PR_ueAssistanceInformation:
      return unsupported("UEAssistanceInformation");
    case rrc_UL_DCCH_MessageType__c1_PR_failureInformation:
      return unsupported("FailureInformation");
    default:
      return unsupported("UL-DCCH: another message of c1");
  }
}

}  // namespace

Result<UlCcchMessage> decode_ul_ccch(std::span<const uint8_t> pdu) {
  asn1::UnknownValues unknown;
  const auto message = asn1::decode_uper<rrc_UL_CCCH_Message_t>(pdu, unknown);
  if (!message) return message.error();
  const auto& type = message.value()->message;
  if (type.present != rrc_UL_CCCH_MessageType_PR_c1) {
    return unsupported("UL-CCCH: message class extension");
  }
  const auto& c1 = *type.choice.c1;
  switch (c1.present) {
    case rrc_UL_CCCH_MessageType__c1_PR_rrcSetupRequest: {
      const auto& request = c1.choice.rrcSetupRequest->rrcSetupRequest;
      const auto& identity = request.ue_Identity;
      const bool part = identity.present == rrc_InitialUE_Identity_PR_ng_5G_S_TMSI_Part1;
      return UlCcchMessage{SetupRequest{
          .has_s_tmsi_part = part,
          .identity =
              bits_of(part ? identity.choice.ng_5G_S_TMSI_Part1 : identity.choice.randomValue),
          .cause = establishment_cause(request.establishmentCause)}};
    }
    case rrc_UL_CCCH_MessageType__c1_PR_rrcReestablishmentRequest: {
      const auto& request = c1.choice.rrcReestablishmentRequest->rrcReestablishmentRequest;
      using Cause = ReestablishmentRequest::Cause;
      Cause cause = Cause::OtherFailure;  // also the spare value
      if (request.reestablishmentCause == rrc_ReestablishmentCause_reconfigurationFailure) {
        cause = Cause::ReconfigurationFailure;
      } else if (request.reestablishmentCause == rrc_ReestablishmentCause_handoverFailure) {
        cause = Cause::HandoverFailure;
      }
      return UlCcchMessage{ReestablishmentRequest{
          .cause = cause,
          .c_rnti = static_cast<Rnti>(request.ue_Identity.c_RNTI),
          .phys_cell_id = static_cast<uint16_t>(request.ue_Identity.physCellId),
          .short_mac_i = static_cast<uint16_t>(bits_of(request.ue_Identity.shortMAC_I))}};
    }
    case rrc_UL_CCCH_MessageType__c1_PR_rrcResumeRequest:
      return UlCcchMessage{ResumeRequest{
          .cause = resume_cause(c1.choice.rrcResumeRequest->rrcResumeRequest.resumeCause)}};
    default:
      return unsupported("RRCSystemInfoRequest");
  }
}

Result<UlDcchMessage> decode_ul_dcch(std::span<const uint8_t> pdu) {
  asn1::UnknownValues unknown;
  const auto message = asn1::decode_uper<rrc_UL_DCCH_Message_t>(pdu, unknown);
  if (!message) return message.error();
  const auto& type = message.value()->message;
  if (type.present == rrc_UL_DCCH_MessageType_PR_c1) return decode_c1(*type.choice.c1);
  if (type.present == rrc_UL_DCCH_MessageType_PR_messageClassExtension) {
    const auto& extension = *type.choice.messageClassExtension;
    if (extension.present == rrc_UL_DCCH_MessageType__messageClassExtension_PR_c2 &&
        extension.choice.c2->present ==
            rrc_UL_DCCH_MessageType__messageClassExtension__c2_PR_ulDedicatedMessageSegment_r16) {
      return message_segment(*extension.choice.c2->choice.ulDedicatedMessageSegment_r16);
    }
  }
  return unsupported("UL-DCCH: message class extension");
}

std::optional<FiveGSTmsi> s_tmsi_of(const SetupRequest& request, const SetupComplete& complete) {
  if (complete.s_tmsi) return complete.s_tmsi;
  if (!request.has_s_tmsi_part || !complete.s_tmsi_high) return std::nullopt;
  return s_tmsi_from(uint64_t{*complete.s_tmsi_high} << 39 | request.identity);
}

}  // namespace gstack::ran::rrc
