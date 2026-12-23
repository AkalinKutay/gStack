#pragma once

#include <ngap_Extended-AMFName.h>
#include <ngap_Extended-RANNodeName.h>
#include <ngap_NGAP-PDU.h>
#include <ngap_PDUSessionResourceModifyRequestTransfer.h>
#include <ngap_PDUSessionResourceModifyResponseTransfer.h>
#include <ngap_PDUSessionResourceModifyUnsuccessfulTransfer.h>
#include <ngap_PDUSessionResourceNotifyReleasedTransfer.h>
#include <ngap_PDUSessionResourceNotifyTransfer.h>
#include <ngap_PDUSessionResourceReleaseCommandTransfer.h>
#include <ngap_PDUSessionResourceReleaseResponseTransfer.h>
#include <ngap_PDUSessionResourceSetupRequestTransfer.h>
#include <ngap_PDUSessionResourceSetupResponseTransfer.h>
#include <ngap_PDUSessionResourceSetupUnsuccessfulTransfer.h>
#include <rrc_BCCH-BCH-Message.h>
#include <rrc_BCCH-DL-SCH-Message.h>
#include <rrc_CellGroupConfig.h>
#include <rrc_DL-CCCH-Message.h>
#include <rrc_DL-DCCH-Message.h>
#include <rrc_PCCH-Message.h>
#include <rrc_UE-CapabilityRequestFilterNR.h>
#include <rrc_UE-NR-Capability.h>
#include <rrc_UL-CCCH-Message.h>
#include <rrc_UL-DCCH-Message.h>

#include <array>
#include <span>
#include <string_view>
#include <vector>

#include "common/asn1/asn1.h"

namespace gstack::asn1::test {

using Octets = std::vector<uint8_t>;

// One message type behind a uniform interface; `type` is the ASN.1 name used in tests/vectors.
struct Codec {
  std::string_view type;
  std::string_view syntax;
  Result<void> (*decode)(std::span<const uint8_t> in, UnknownValues& unknown);
  Result<void> (*decode_known)(std::span<const uint8_t> in);  // rejects unknown values
  // Decodes `in` and encodes the result into `out`; unknown values reach the encoder.
  Result<size_t> (*recode)(std::span<const uint8_t> in, std::span<uint8_t> out);
};

template <class T>
constexpr Codec rrc_codec(std::string_view type) {
  return {type, "uper",
          [](std::span<const uint8_t> in, UnknownValues& unknown) -> Result<void> {
            const auto message = decode_uper<T>(in, unknown);
            if (!message) return message.error();
            return {};
          },
          [](std::span<const uint8_t> in) -> Result<void> {
            const auto message = decode_uper<T>(in, kRejectUnknown);
            if (!message) return message.error();
            return {};
          },
          [](std::span<const uint8_t> in, std::span<uint8_t> out) -> Result<size_t> {
            UnknownValues unknown;
            const auto message = decode_uper<T>(in, unknown);
            if (!message) return message.error();
            return encode_uper(*message.value(), out);
          }};
}

template <class T>
constexpr Codec ngap_codec(std::string_view type) {
  return {type, "aper",
          [](std::span<const uint8_t> in, UnknownValues& unknown) -> Result<void> {
            const auto message = decode_aper<T>(in, unknown);
            if (!message) return message.error();
            return {};
          },
          [](std::span<const uint8_t> in) -> Result<void> {
            const auto message = decode_aper<T>(in, kRejectUnknown);
            if (!message) return message.error();
            return {};
          },
          [](std::span<const uint8_t> in, std::span<uint8_t> out) -> Result<size_t> {
            UnknownValues unknown;
            const auto message = decode_aper<T>(in, unknown);
            if (!message) return message.error();
            return encode_aper(*message.value(), out);
          }};
}

inline constexpr std::array kRrcCodecs = {
    rrc_codec<rrc_BCCH_BCH_Message_t>("BCCH-BCH-Message"),
    rrc_codec<rrc_BCCH_DL_SCH_Message_t>("BCCH-DL-SCH-Message"),
    rrc_codec<rrc_PCCH_Message_t>("PCCH-Message"),
    rrc_codec<rrc_DL_CCCH_Message_t>("DL-CCCH-Message"),
    rrc_codec<rrc_DL_DCCH_Message_t>("DL-DCCH-Message"),
    rrc_codec<rrc_UL_CCCH_Message_t>("UL-CCCH-Message"),
    rrc_codec<rrc_UL_DCCH_Message_t>("UL-DCCH-Message"),
    rrc_codec<rrc_CellGroupConfig_t>("CellGroupConfig"),
    rrc_codec<rrc_UE_NR_Capability_t>("UE-NR-Capability"),
    rrc_codec<rrc_UE_CapabilityRequestFilterNR_t>("UE-CapabilityRequestFilterNR"),
};

inline constexpr std::array kNgapCodecs = {
    ngap_codec<ngap_NGAP_PDU_t>("NGAP-PDU"),
    ngap_codec<ngap_Extended_AMFName_t>("Extended-AMFName"),
    ngap_codec<ngap_Extended_RANNodeName_t>("Extended-RANNodeName"),
    ngap_codec<ngap_PDUSessionResourceSetupRequestTransfer_t>(
        "PDUSessionResourceSetupRequestTransfer"),
    ngap_codec<ngap_PDUSessionResourceSetupResponseTransfer_t>(
        "PDUSessionResourceSetupResponseTransfer"),
    ngap_codec<ngap_PDUSessionResourceSetupUnsuccessfulTransfer_t>(
        "PDUSessionResourceSetupUnsuccessfulTransfer"),
    ngap_codec<ngap_PDUSessionResourceModifyRequestTransfer_t>(
        "PDUSessionResourceModifyRequestTransfer"),
    ngap_codec<ngap_PDUSessionResourceModifyResponseTransfer_t>(
        "PDUSessionResourceModifyResponseTransfer"),
    ngap_codec<ngap_PDUSessionResourceModifyUnsuccessfulTransfer_t>(
        "PDUSessionResourceModifyUnsuccessfulTransfer"),
    ngap_codec<ngap_PDUSessionResourceReleaseCommandTransfer_t>(
        "PDUSessionResourceReleaseCommandTransfer"),
    ngap_codec<ngap_PDUSessionResourceReleaseResponseTransfer_t>(
        "PDUSessionResourceReleaseResponseTransfer"),
    ngap_codec<ngap_PDUSessionResourceNotifyTransfer_t>("PDUSessionResourceNotifyTransfer"),
    ngap_codec<ngap_PDUSessionResourceNotifyReleasedTransfer_t>(
        "PDUSessionResourceNotifyReleasedTransfer"),
};

}  // namespace gstack::asn1::test
