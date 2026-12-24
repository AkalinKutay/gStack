#pragma once

#include <ngap_AllowedNSSAI.h>
#include <ngap_Cause.h>
#include <ngap_CriticalityDiagnostics.h>
#include <ngap_FiveG-S-TMSI.h>
#include <ngap_GUAMI.h>
#include <ngap_OverloadResponse.h>
#include <ngap_PDUSessionAggregateMaximumBitRate.h>
#include <ngap_PLMNSupportList.h>
#include <ngap_PagingDRX.h>
#include <ngap_ProtocolExtensionField.h>
#include <ngap_QosFlowIdentifier.h>
#include <ngap_QosFlowLevelQosParameters.h>
#include <ngap_SecurityIndication.h>
#include <ngap_ServedGUAMIList.h>
#include <ngap_TAI.h>
#include <ngap_TimeToWait.h>
#include <ngap_UEAggregateMaximumBitRate.h>
#include <ngap_UESecurityCapabilities.h>
#include <ngap_UPTransportLayerInformation.h>

#include <algorithm>
#include <initializer_list>
#include <optional>
#include <vector>

#include "common/asn1/asn1.h"
#include "ran/ngap/codec/faults.h"
#include "ran/ngap/codec/messages.h"

namespace gstack::ran::ngap {

Bytes octets(const OCTET_STRING_t& in);
uint64_t number(const OCTET_STRING_t& in) noexcept;             // big-endian, up to 8 octets
uint64_t number(const BIT_STRING_t& in, size_t bits) noexcept;  // the first bits; short: 0 behind

// Reads values of decoded messages. false: the IE around the value cannot be used and is handled by
// its criticality (TS 38.413 V17.15.0 10.3.2), because the value
//  - belongs to a later release (UnknownValues) and is a code or an identifier. A quantity or a
//    text outside the root of its constraint is used if it fits into the type of the field.
//  - means something that the gNB does not support.
// Fields that the gNB has no use for are not looked at. An extension IE inside the value has a
// criticality of its own, which goes to `faults`.
class Reader {
 public:
  Reader(const asn1::UnknownValues& unknown, Faults& faults) noexcept
      : unknown_(unknown), faults_(faults) {}

  template <class Field>
  bool known(const Field& field) const {
    return !asn1::is_unknown(unknown_, field);
  }
  // Every IE of an extension container except those in `read`, which the caller handles.
  template <class Container>
  void extensions(const Container* container,
                  std::initializer_list<ngap_ProtocolIE_ID_t> read = {}) {
    if (container == nullptr) return;
    for (int i = 0; i < container->list.count; ++i) {
      const auto& ie = *container->list.array[i];
      if (std::find(read.begin(), read.end(), ie.id) == read.end()) {
        faults_.not_understood(ie.id, ie.criticality);
      }
    }
  }
  // The alternative choice-Extensions of a CHOICE: this release puts nothing there.
  template <class SingleContainer>
  bool choice_extension(const SingleContainer& ie) {
    faults_.not_understood(ie.id, ie.criticality);
    return false;
  }

  bool plmn(const ngap_PLMNIdentity_t& in, Plmn& out);
  bool snssai(const ngap_S_NSSAI_t& in, Snssai& out);
  bool guami(const ngap_GUAMI_t& in, Guami& out);
  bool guamis(const ngap_ServedGUAMIList_t& in, std::vector<Guami>& out);
  bool plmns(const ngap_PLMNSupportList_t& in, std::vector<PlmnSlices>& out);
  bool allowed_nssai(const ngap_AllowedNSSAI_t& in);
  bool tai(const ngap_TAI_t& in, Tai& out);
  bool s_tmsi(const ngap_FiveG_S_TMSI_t& in, FiveGSTmsi& out);
  bool cause(const ngap_Cause_t& in, NgapCause& out);
  bool time_to_wait(const ngap_TimeToWait_t& in, uint8_t& seconds);
  bool paging_drx(const ngap_PagingDRX_t& in, uint16_t& frames);
  bool overload(const ngap_OverloadResponse_t& in, uint8_t& action);
  bool diagnostics(const ngap_CriticalityDiagnostics_t& in, CriticalityDiagnostics& out);

  bool bit_rate(const ngap_BitRate_t& in, uint64_t& out);
  bool ambr(const ngap_UEAggregateMaximumBitRate_t& in, std::optional<Ambr>& out);
  bool ambr(const ngap_PDUSessionAggregateMaximumBitRate_t& in, std::optional<Ambr>& out);
  bool security_capabilities(const ngap_UESecurityCapabilities_t& in, UeSecurityCapabilities& out);
  bool security_policy(const ngap_SecurityIndication_t& in, std::optional<SecurityPolicy>& out);
  bool tunnel(const ngap_UPTransportLayerInformation_t& in, GtpTunnel& out);
  bool qfi(const ngap_QosFlowIdentifier_t& in, Qfi& out);
  // `refused`: the flow cannot be set up, for this reason (8.2.1.4, 8.2.3.4).
  bool qos(const ngap_QosFlowLevelQosParameters_t& in, QosFlowSetup& out,
           std::optional<NgapCause>& refused);

 private:
  bool dynamic_qos(const ngap_Dynamic5QIDescriptor& in, bool gbr, FlowQos& out,
                   std::optional<NgapCause>& refused);
  bool max_integrity_rate(const ngap_MaximumIntegrityProtectedDataRate_t& in, uint32_t& kbps);

  const asn1::UnknownValues& unknown_;
  Faults& faults_;
};

}  // namespace gstack::ran::ngap
