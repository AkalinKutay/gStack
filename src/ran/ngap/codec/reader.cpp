#include "ran/ngap/codec/reader.h"

#include <INTEGER.h>
#include <ngap_AllowedNSSAI-Item.h>
#include <ngap_CriticalityDiagnostics-IE-Item.h>
#include <ngap_CriticalityDiagnostics-IE-List.h>
#include <ngap_Dynamic5QIDescriptor.h>
#include <ngap_GBR-QosInformation.h>
#include <ngap_GTPTunnel.h>
#include <ngap_NonDynamic5QIDescriptor.h>
#include <ngap_PLMNSupportItem.h>
#include <ngap_ProtocolExtensionContainer.h>
#include <ngap_ProtocolIE-Field.h>
#include <ngap_ServedGUAMIItem.h>
#include <ngap_SliceSupportItem.h>

#include <algorithm>
#include <array>
#include <limits>

#include "ran/ngap/codec/five_qi.h"

namespace gstack::ran::ngap {
namespace {

constexpr size_t kPlmnOctets = 3;
constexpr uint32_t kNoSd = 0xFFFFFF;  // "no SD value": TS 23.003 V17.11.0 28.4.2

uint16_t an_pdb_ms(uint32_t pdb_ms, uint16_t cn_pdb_ms) {
  // A budget that the core uses up still leaves the shortest one.
  if (pdb_ms <= cn_pdb_ms) return 1;
  return static_cast<uint16_t>(
      std::min<uint32_t>(pdb_ms - cn_pdb_ms, std::numeric_limits<uint16_t>::max()));
}

// An INTEGER with a unit, which may be outside the root of its constraint.
bool quantity(long in, uint16_t& out) {
  if (in < 0 || in > std::numeric_limits<uint16_t>::max()) return false;
  out = static_cast<uint16_t>(in);
  return true;
}

}  // namespace

Bytes octets(const OCTET_STRING_t& in) { return {in.buf, in.buf + in.size}; }

uint64_t number(const OCTET_STRING_t& in) noexcept {
  GSTACK_ASSERT(in.size <= sizeof(uint64_t));
  uint64_t value = 0;
  for (size_t i = 0; i < in.size; ++i) value = value << 8U | in.buf[i];
  return value;
}

uint64_t number(const BIT_STRING_t& in, size_t bits) noexcept {
  GSTACK_ASSERT(bits <= 64);
  const size_t held = in.size * 8 - static_cast<size_t>(in.bits_unused);
  uint64_t value = 0;
  for (size_t i = 0; i < bits; ++i) {
    const uint64_t bit = i < held ? unsigned{in.buf[i / 8]} >> (7 - i % 8) & 1U : 0;
    value = value << 1U | bit;
  }
  return value;
}

// 9.3.3.5: two digits per octet, the first one in the low bits, in the order MCC, filler, MNC or,
// with three digits, MCC, MNC. NAS puts the third digit of the MNC elsewhere.
bool Reader::plmn(const ngap_PLMNIdentity_t& in, Plmn& out) {
  GSTACK_ASSERT(in.size == kPlmnOctets);
  std::array<unsigned, 2 * kPlmnOctets> digits{};
  for (size_t i = 0; i < digits.size(); ++i) {
    const unsigned octet = in.buf[i / 2];
    digits[i] = i % 2 == 0 ? octet & 0xFU : octet >> 4U;
  }
  constexpr unsigned kFiller = 0xF;
  const bool two = digits[3] == kFiller;
  if (two) digits[3] = 0;
  if (std::any_of(digits.begin(), digits.end(), [](unsigned digit) { return digit > 9; })) {
    return false;
  }
  out.mcc = static_cast<uint16_t>(100 * digits[0] + 10 * digits[1] + digits[2]);
  out.mnc = static_cast<uint16_t>(100 * digits[3] + 10 * digits[4] + digits[5]);
  out.mnc_digits = two ? 2 : 3;
  return true;
}

bool Reader::snssai(const ngap_S_NSSAI_t& in, Snssai& out) {
  extensions(in.iE_Extensions);
  out.sst = static_cast<uint8_t>(number(in.sST));
  out.sd = in.sD != nullptr ? static_cast<uint32_t>(number(*in.sD)) : kNoSd;
  out.has_sd = out.sd != kNoSd;
  if (!out.has_sd) out.sd = 0;
  return true;
}

bool Reader::guami(const ngap_GUAMI_t& in, Guami& out) {
  extensions(in.iE_Extensions);
  out.region = static_cast<uint8_t>(number(in.aMFRegionID, 8));
  out.set = static_cast<uint16_t>(number(in.aMFSetID, 10));
  out.pointer = static_cast<uint8_t>(number(in.aMFPointer, 6));
  return plmn(in.pLMNIdentity, out.plmn);
}

bool Reader::guamis(const ngap_ServedGUAMIList_t& in, std::vector<Guami>& out) {
  out.clear();
  for (int i = 0; i < in.list.count; ++i) {
    const auto& item = *in.list.array[i];
    extensions(item.iE_Extensions);
    if (!guami(item.gUAMI, out.emplace_back())) return false;
  }
  return true;
}

bool Reader::plmns(const ngap_PLMNSupportList_t& in, std::vector<PlmnSlices>& out) {
  out.clear();
  for (int i = 0; i < in.list.count; ++i) {
    const auto& item = *in.list.array[i];
    extensions(item.iE_Extensions);
    PlmnSlices& support = out.emplace_back();
    if (!plmn(item.pLMNIdentity, support.plmn)) return false;
    for (int j = 0; j < item.sliceSupportList.list.count; ++j) {
      const auto& slice = *item.sliceSupportList.list.array[j];
      extensions(slice.iE_Extensions);
      if (!snssai(slice.s_NSSAI, support.slices.emplace_back())) return false;
    }
  }
  return true;
}

bool Reader::allowed_nssai(const ngap_AllowedNSSAI_t& in) {
  for (int i = 0; i < in.list.count; ++i) {
    const auto& item = *in.list.array[i];
    extensions(item.iE_Extensions);
    Snssai slice{};
    if (!snssai(item.s_NSSAI, slice)) return false;
  }
  return true;
}

bool Reader::tai(const ngap_TAI_t& in, Tai& out) {
  extensions(in.iE_Extensions);
  out.tac = static_cast<uint32_t>(number(in.tAC));
  return plmn(in.pLMNIdentity, out.plmn);
}

bool Reader::s_tmsi(const ngap_FiveG_S_TMSI_t& in, FiveGSTmsi& out) {
  extensions(in.iE_Extensions);
  out.amf_set = static_cast<uint16_t>(number(in.aMFSetID, 10));
  out.amf_pointer = static_cast<uint8_t>(number(in.aMFPointer, 6));
  out.tmsi = static_cast<uint32_t>(number(in.fiveG_TMSI));
  return true;
}

bool Reader::cause(const ngap_Cause_t& in, NgapCause& out) {
  const auto set = [&](NgapCause::Group group, const long& value) {
    if (!known(value)) return false;
    out = {group, static_cast<uint8_t>(value)};
    return true;
  };
  switch (in.present) {
    case ngap_Cause_PR_radioNetwork:
      return set(NgapCause::Group::RadioNetwork, in.choice.radioNetwork);
    case ngap_Cause_PR_transport:
      return set(NgapCause::Group::Transport, in.choice.transport);
    case ngap_Cause_PR_nas:
      return set(NgapCause::Group::Nas, in.choice.nas);
    case ngap_Cause_PR_protocol:
      return set(NgapCause::Group::Protocol, in.choice.protocol);
    case ngap_Cause_PR_misc:
      return set(NgapCause::Group::Misc, in.choice.misc);
    case ngap_Cause_PR_choice_Extensions:
      return choice_extension(*in.choice.choice_Extensions);
    default:
      return false;
  }
}

bool Reader::time_to_wait(const ngap_TimeToWait_t& in, uint8_t& seconds) {
  constexpr std::array<uint8_t, 6> kSeconds = {1, 2, 5, 10, 20, 60};  // 9.4.5
  if (!known(in)) return false;
  seconds = kSeconds.at(static_cast<size_t>(in));
  return true;
}

bool Reader::paging_drx(const ngap_PagingDRX_t& in, uint16_t& frames) {
  if (!known(in)) return false;
  frames = static_cast<uint16_t>(32U << static_cast<unsigned>(in));  // v32, v64, v128, v256
  return true;
}

bool Reader::overload(const ngap_OverloadResponse_t& in, uint8_t& action) {
  if (in.present == ngap_OverloadResponse_PR_choice_Extensions) {
    return choice_extension(*in.choice.choice_Extensions);
  }
  if (in.present != ngap_OverloadResponse_PR_overloadAction || !known(in.choice.overloadAction)) {
    return false;
  }
  action = static_cast<uint8_t>(in.choice.overloadAction);
  return true;
}

bool Reader::diagnostics(const ngap_CriticalityDiagnostics_t& in, CriticalityDiagnostics& out) {
  extensions(in.iE_Extensions);
  out = {};
  if (in.procedureCode != nullptr) out.procedure = static_cast<Procedure>(*in.procedureCode);
  if (in.triggeringMessage != nullptr) {
    out.triggering_message = static_cast<TriggeringMessage>(*in.triggeringMessage);
  }
  if (in.procedureCriticality != nullptr) {
    out.procedure_criticality = static_cast<Criticality>(*in.procedureCriticality);
  }
  if (in.iEsCriticalityDiagnostics == nullptr) return true;
  const auto& list = in.iEsCriticalityDiagnostics->list;
  for (int i = 0; i < list.count; ++i) {
    const auto& item = *list.array[i];
    extensions(item.iE_Extensions);
    if (!known(item.typeOfError)) return false;
    out.ies.push_back({static_cast<uint16_t>(item.iE_ID),
                       static_cast<Criticality>(item.iECriticality),
                       static_cast<IeError>(item.typeOfError)});
  }
  return true;
}

bool Reader::bit_rate(const ngap_BitRate_t& in, uint64_t& out) {
  return asn_INTEGER2uint64(&in, &out) == 0;
}

bool Reader::ambr(const ngap_UEAggregateMaximumBitRate_t& in, std::optional<Ambr>& out) {
  extensions(in.iE_Extensions);
  Ambr value{};
  if (!bit_rate(in.uEAggregateMaximumBitRateDL, value.dl) ||
      !bit_rate(in.uEAggregateMaximumBitRateUL, value.ul)) {
    return false;
  }
  out = value;
  return true;
}

bool Reader::ambr(const ngap_PDUSessionAggregateMaximumBitRate_t& in, std::optional<Ambr>& out) {
  extensions(in.iE_Extensions);
  Ambr value{};
  if (!bit_rate(in.pDUSessionAggregateMaximumBitRateDL, value.dl) ||
      !bit_rate(in.pDUSessionAggregateMaximumBitRateUL, value.ul)) {
    return false;
  }
  out = value;
  return true;
}

// Bits behind the 16 of the root are algorithms of a later release.
bool Reader::security_capabilities(const ngap_UESecurityCapabilities_t& in,
                                   UeSecurityCapabilities& out) {
  extensions(in.iE_Extensions);
  out.nea_mask = static_cast<uint16_t>(number(in.nRencryptionAlgorithms, 16));
  out.nia_mask = static_cast<uint16_t>(number(in.nRintegrityProtectionAlgorithms, 16));
  return true;
}

bool Reader::max_integrity_rate(const ngap_MaximumIntegrityProtectedDataRate_t& in,
                                uint32_t& kbps) {
  if (!known(in)) return false;
  kbps = in == ngap_MaximumIntegrityProtectedDataRate_bitrate64kbs ? 64 : 0;
  return true;
}

bool Reader::security_policy(const ngap_SecurityIndication_t& in,
                             std::optional<SecurityPolicy>& out) {
  // The enumerators of UpPolicy have the order of both types (9.4.5).
  extensions(in.iE_Extensions, {ngap_ProtocolIE_ID_id_MaximumIntegrityProtectedDataRate_DL});
  if (!known(in.integrityProtectionIndication) || !known(in.confidentialityProtectionIndication)) {
    return false;
  }
  SecurityPolicy policy{};
  policy.integrity = static_cast<UpPolicy>(in.integrityProtectionIndication);
  policy.confidentiality = static_cast<UpPolicy>(in.confidentialityProtectionIndication);
  if (in.maximumIntegrityProtectedDataRate_UL != nullptr &&
      !max_integrity_rate(*in.maximumIntegrityProtectedDataRate_UL, policy.max_integrity_kbps_ul)) {
    return false;
  }
  policy.max_integrity_kbps_dl = policy.max_integrity_kbps_ul;  // if DL is absent (9.3.1.27)
  if (in.iE_Extensions != nullptr) {
    for (int i = 0; i < in.iE_Extensions->list.count; ++i) {
      const auto& ie = *in.iE_Extensions->list.array[i];
      if (ie.id == ngap_ProtocolIE_ID_id_MaximumIntegrityProtectedDataRate_DL &&
          !max_integrity_rate(*ie.extensionValue.choice.MaximumIntegrityProtectedDataRate,
                              policy.max_integrity_kbps_dl)) {
        faults_.not_understood(ie.id, ie.criticality);
      }
    }
  }
  out = policy;
  return true;
}

// TS 38.414 V17.0.0 5.3: IPv4, IPv6, or IPv4 in front of IPv6; of the two IPv4 is used.
bool Reader::tunnel(const ngap_UPTransportLayerInformation_t& in, GtpTunnel& out) {
  constexpr size_t kIpv4 = 4, kIpv6 = 16;
  if (in.present == ngap_UPTransportLayerInformation_PR_choice_Extensions) {
    return choice_extension(*in.choice.choice_Extensions);
  }
  if (in.present != ngap_UPTransportLayerInformation_PR_gTPTunnel) return false;
  const auto& tunnel = *in.choice.gTPTunnel;
  extensions(tunnel.iE_Extensions);
  const auto& address = tunnel.transportLayerAddress;
  if (address.bits_unused != 0 ||
      (address.size != kIpv4 && address.size != kIpv6 && address.size != kIpv4 + kIpv6)) {
    return false;
  }
  out = {};
  out.peer.len = address.size == kIpv6 ? kIpv6 : kIpv4;
  std::copy_n(address.buf, out.peer.len, out.peer.bytes.begin());
  out.teid = static_cast<uint32_t>(number(tunnel.gTP_TEID));
  return true;
}

bool Reader::qfi(const ngap_QosFlowIdentifier_t& in, Qfi& out) {
  if (!known(in)) return false;
  out = static_cast<Qfi>(in);
  return true;
}

// 9.3.1.18. The dynamic CN PDB and the Extended Packet Delay Budget are not used; their criticality
// is ignore.
bool Reader::dynamic_qos(const ngap_Dynamic5QIDescriptor& in, bool gbr, FlowQos& out,
                         std::optional<NgapCause>& refused) {
  extensions(in.iE_Extensions);
  extensions(in.packetErrorRate.iE_Extensions);
  if (!known(in.priorityLevelQos) || !known(in.packetErrorRate.pERScalar) ||
      !known(in.packetErrorRate.pERExponent) || (in.fiveQI != nullptr && !known(*in.fiveQI)) ||
      (in.delayCritical != nullptr && !known(*in.delayCritical))) {
    return false;
  }
  const bool delay_critical =
      in.delayCritical != nullptr && *in.delayCritical == ngap_DelayCritical_delay_critical;
  if (delay_critical && in.maximumDataBurstVolume == nullptr) {  // 8.2.1.4, 8.2.3.4
    refused = cause_of(RadioNetworkCause::InvalidQosCombination);
  }
  uint16_t half_ms = 0;
  if (!quantity(in.packetDelayBudget, half_ms)) return false;
  out = {};
  out.five_qi = in.fiveQI != nullptr ? static_cast<uint8_t>(*in.fiveQI) : 0;
  out.priority_level = static_cast<uint8_t>(in.priorityLevelQos);
  out.gbr = gbr;
  out.an_pdb_ms = an_pdb_ms(half_ms / 2U, delay_critical ? kDelayCriticalCnPdbMs : kCnPdbMs);
  out.averaging_ms = gbr ? kDefaultAveragingWindowMs : 0;
  out.per_scalar = static_cast<uint8_t>(in.packetErrorRate.pERScalar);
  out.per_exponent = static_cast<uint8_t>(in.packetErrorRate.pERExponent);
  return !gbr || in.averagingWindow == nullptr || quantity(*in.averagingWindow, out.averaging_ms);
}

bool Reader::qos(const ngap_QosFlowLevelQosParameters_t& in, QosFlowSetup& out,
                 std::optional<NgapCause>& refused) {
  extensions(in.iE_Extensions);
  const auto& arp = in.allocationAndRetentionPriority;
  extensions(arp.iE_Extensions);
  if (!known(arp.pre_emptionCapability) || !known(arp.pre_emptionVulnerability)) return false;
  out.arp.priority = static_cast<uint8_t>(arp.priorityLevelARP);
  out.arp.can_preempt =
      arp.pre_emptionCapability == ngap_Pre_emptionCapability_may_trigger_pre_emption;
  out.arp.preemptable = arp.pre_emptionVulnerability == ngap_Pre_emptionVulnerability_pre_emptable;

  const auto& characteristics = in.qosCharacteristics;
  const auto* gbr = in.gBR_QosInformation;
  switch (characteristics.present) {
    case ngap_QosCharacteristics_PR_nonDynamic5QI: {
      const auto& descriptor = *characteristics.choice.nonDynamic5QI;
      extensions(descriptor.iE_Extensions);
      if (!known(descriptor.fiveQI) ||
          (descriptor.priorityLevelQos != nullptr && !known(*descriptor.priorityLevelQos))) {
        return false;
      }
      const auto standardized = standardized_qos(static_cast<uint8_t>(descriptor.fiveQI));
      if (!standardized) {
        refused = cause_of(RadioNetworkCause::NotSupported5qi);
        return true;
      }
      out.qos = *standardized;
      if (descriptor.priorityLevelQos != nullptr) {
        out.qos.priority_level = static_cast<uint8_t>(*descriptor.priorityLevelQos);
      }
      if (out.qos.gbr && descriptor.averagingWindow != nullptr &&
          !quantity(*descriptor.averagingWindow, out.qos.averaging_ms)) {
        return false;
      }
      if (out.qos.gbr && gbr == nullptr) {  // 8.2.1.4, 8.2.3.4
        refused = cause_of(RadioNetworkCause::InvalidQosCombination);
      }
      break;
    }
    case ngap_QosCharacteristics_PR_dynamic5QI:
      // Nothing else tells the resource type of a dynamic 5QI (9.3.1.12).
      if (!dynamic_qos(*characteristics.choice.dynamic5QI, gbr != nullptr, out.qos, refused)) {
        return false;
      }
      break;
    case ngap_QosCharacteristics_PR_choice_Extensions:
      return choice_extension(*characteristics.choice.choice_Extensions);
    default:
      return false;
  }
  if (!out.qos.gbr || gbr == nullptr) return true;  // the IE is ignored without a GBR flow
  extensions(gbr->iE_Extensions);
  if (gbr->notificationControl != nullptr && !known(*gbr->notificationControl)) return false;
  out.qos.notification_control = gbr->notificationControl != nullptr;
  return bit_rate(gbr->guaranteedFlowBitRateDL, out.qos.gfbr_dl) &&
         bit_rate(gbr->guaranteedFlowBitRateUL, out.qos.gfbr_ul) &&
         bit_rate(gbr->maximumFlowBitRateDL, out.qos.mfbr_dl) &&
         bit_rate(gbr->maximumFlowBitRateUL, out.qos.mfbr_ul);
}

}  // namespace gstack::ran::ngap
