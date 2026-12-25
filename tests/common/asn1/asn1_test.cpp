#include "common/asn1/asn1.h"

#include <NULL.h>
#include <gtest/gtest.h>
#include <ngap_BroadcastPLMNItem.h>
#include <ngap_Cause.h>
#include <ngap_CauseRadioNetwork.h>
#include <ngap_GNB-ID.h>
#include <ngap_GlobalGNB-ID.h>
#include <ngap_GlobalRANNodeID.h>
#include <ngap_InitiatingMessage.h>
#include <ngap_NonDynamic5QIDescriptor.h>
#include <ngap_PDUSessionUsageReport.h>
#include <ngap_ProtocolExtensionContainer.h>
#include <ngap_ProtocolExtensionField.h>
#include <ngap_ProtocolIE-Field.h>
#include <ngap_QosFlowLevelQosParameters.h>
#include <ngap_QosFlowSetupRequestItem.h>
#include <ngap_SecondaryRATUsageInformation.h>
#include <ngap_SliceSupportItem.h>
#include <ngap_SuccessfulOutcome.h>
#include <ngap_SupportedTAItem.h>
#include <ngap_SupportedTAList.h>
#include <ngap_VolumeTimedReport-Item.h>
#include <rrc_DownlinkConfigCommonSIB.h>
#include <rrc_EventTriggerConfig.h>
#include <rrc_MIB.h>
#include <rrc_MeasConfig.h>
#include <rrc_RRCReconfiguration-IEs.h>
#include <rrc_RRCReconfiguration.h>
#include <rrc_RRCSetup-IEs.h>
#include <rrc_RRCSetup.h>
#include <rrc_ReportConfigNR.h>
#include <rrc_ReportConfigToAddMod.h>
#include <rrc_ReportConfigToAddModList.h>
#include <rrc_SCS-SpecificCarrier.h>
#include <rrc_SIB1.h>
#include <rrc_ServingCellConfigCommonSIB.h>
#include <rrc_TDD-UL-DL-ConfigCommon.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <string>
#include <string_view>
#include <type_traits>

#include "tests/common/asn1/vectors.h"
#include "tests/common/memory_search.h"

namespace gstack::asn1 {
namespace {

using test::Octets;
using test::vector_octets;

std::string_view text(const OCTET_STRING_t& string) {
  return {reinterpret_cast<const char*>(string.buf), string.size};
}

void assign(OCTET_STRING_t& string, std::string_view octets) {
  ASSERT_EQ(OCTET_STRING_fromBuf(&string, octets.data(), static_cast<int>(octets.size())), 0);
}

// Sets a BIT STRING to the `bits` low-order bits of `value`. asn1c frees the buffer with free().
void assign_bits(BIT_STRING_t& string, uint32_t value, unsigned bits) {
  const unsigned unused = (8 - bits % 8) % 8;
  string.size = (bits + unused) / 8;
  string.bits_unused = static_cast<int>(unused);
  string.buf = static_cast<uint8_t*>(std::malloc(string.size));
  ASSERT_NE(string.buf, nullptr);
  value <<= unused;
  for (size_t i = string.size; i-- > 0; value >>= 8) string.buf[i] = static_cast<uint8_t>(value);
}

template <class T>
Octets encoded(Result<size_t> (*encode)(const T&, std::span<uint8_t>), const T& message) {
  Octets out(1024);
  const auto size = encode(message, out);
  EXPECT_TRUE(size) << size.error().message;
  out.resize(size ? size.value() : 0);
  return out;
}

Ptr<rrc_BCCH_BCH_Message_t> make_mib() {
  auto message = make<rrc_BCCH_BCH_Message_t>();
  auto& type = message->message;
  rrc_MIB_t& mib = choose(type, rrc_BCCH_BCH_MessageType_PR_mib, type.choice.mib);
  assign_bits(mib.systemFrameNumber, 37, 6);
  mib.subCarrierSpacingCommon = rrc_MIB__subCarrierSpacingCommon_scs30or120;
  mib.ssb_SubcarrierOffset = 6;
  mib.dmrs_TypeA_Position = rrc_MIB__dmrs_TypeA_Position_pos2;
  mib.pdcch_ConfigSIB1.controlResourceSetZero = 10;
  mib.pdcch_ConfigSIB1.searchSpaceZero = 0;
  mib.cellBarred = rrc_MIB__cellBarred_notBarred;
  mib.intraFreqReselection = rrc_MIB__intraFreqReselection_allowed;
  assign_bits(mib.spare, 0, 1);
  return message;
}

static_assert(std::is_nothrow_move_constructible_v<Ptr<rrc_MIB_t>>);
static_assert(!std::is_copy_constructible_v<Ptr<rrc_MIB_t>>);
static_assert(sizeof(Ptr<rrc_MIB_t>) == sizeof(void*));

// The caller decides about unknown values; there is no default.
template <class T>
concept DecodesWithoutDecision = requires(std::span<const uint8_t> in) {
  decode_uper<T>(in);
}
|| requires(std::span<const uint8_t> in) { decode_uper<T>(in, {}); }
|| requires(std::span<const uint8_t> in) { decode_uper<T>(in, nullptr); }
|| requires(std::span<const uint8_t> in) { decode_aper<T>(in); }
|| requires(std::span<const uint8_t> in) { decode_aper<T>(in, {}); }
|| requires(std::span<const uint8_t> in) { decode_aper<T>(in, nullptr); };
static_assert(!DecodesWithoutDecision<ngap_NGAP_PDU_t>);

TEST(Asn1, EncodesMibBitByBit) {
  // CHOICE index 0, SFN 100101, SCS 1, k_SSB 0110, DMRS 0, CORESET0 1010, search space 0000,
  // cellBarred 1, intraFreqReselection 0, spare 0 (TS 38.331 V17.18.0 6.2.2, X.691 UNALIGNED).
  const Octets expected = {0b0'100101'1, 0b0110'0'101, 0b0'0000'1'0'0};
  EXPECT_EQ(encoded(encode_uper<rrc_BCCH_BCH_Message_t>, *make_mib()), expected);
  EXPECT_EQ(expected, vector_octets("mib"));
}

TEST(Asn1, DecodesFieldsOfSib1) {
  const auto message =
      decode_uper<rrc_BCCH_DL_SCH_Message_t>(vector_octets("sib1_40mhz"), kRejectUnknown);
  ASSERT_TRUE(message) << message.error().message;
  const auto& type = message.value()->message;
  ASSERT_EQ(type.present, rrc_BCCH_DL_SCH_MessageType_PR_c1);
  ASSERT_EQ(type.choice.c1->present,
            rrc_BCCH_DL_SCH_MessageType__c1_PR_systemInformationBlockType1);
  const rrc_SIB1_t& sib1 = *type.choice.c1->choice.systemInformationBlockType1;
  ASSERT_NE(sib1.cellSelectionInfo, nullptr);
  EXPECT_EQ(sib1.cellSelectionInfo->q_RxLevMin, -65);
  ASSERT_NE(sib1.servingCellConfigCommon, nullptr);
  const auto& cell = *sib1.servingCellConfigCommon;
  EXPECT_EQ(cell.ss_PBCH_BlockPower, -31);
  const auto& frequency = cell.downlinkConfigCommon->frequencyInfoDL;
  EXPECT_EQ(frequency.offsetToPointA, 86);
  ASSERT_EQ(frequency.scs_SpecificCarrierList.list.count, 1);
  EXPECT_EQ(frequency.scs_SpecificCarrierList.list.array[0]->carrierBandwidth, 106);
  ASSERT_NE(cell.tdd_UL_DL_ConfigurationCommon, nullptr);
  EXPECT_EQ(cell.tdd_UL_DL_ConfigurationCommon->pattern1.nrofDownlinkSlots, 7);
  EXPECT_EQ(cell.tdd_UL_DL_ConfigurationCommon->pattern1.nrofUplinkSymbols, 4);
}

// Adds an IE and returns its value, e.g. add_ie(request, 82, ngap_Criticality_ignore,
// ngap_NGSetupRequestIEs__value_PR_RANNodeName, &Alternatives::RANNodeName).
template <class Field>
auto& add_ie(ngap_NGSetupRequest_t& request, long id, long criticality,
             ngap_NGSetupRequestIEs__value_PR type,
             Field decltype(ngap_NGSetupRequestIEs__value::choice)::*alternative) {
  auto& ie = append(request.protocolIEs);
  ie.id = id;
  ie.criticality = criticality;
  return choose(ie.value, type, ie.value.choice.*alternative);
}

ngap_NGSetupRequest_t& make_ng_setup_request(ngap_NGAP_PDU_t& pdu) {
  auto& initiating = choose(pdu, ngap_NGAP_PDU_PR_initiatingMessage, pdu.choice.initiatingMessage);
  initiating.procedureCode = 21;
  initiating.criticality = ngap_Criticality_reject;
  return choose(initiating.value, ngap_InitiatingMessage__value_PR_NGSetupRequest,
                initiating.value.choice.NGSetupRequest);
}

TEST(Asn1, BuildsNgSetupRequest) {
  using Alternatives = decltype(ngap_NGSetupRequestIEs__value::choice);
  constexpr std::string_view kPlmn("\x00\xf1\x10", 3);
  auto pdu = make<ngap_NGAP_PDU_t>();
  auto& request = make_ng_setup_request(*pdu);

  auto& node =
      add_ie(request, 27, ngap_Criticality_reject, ngap_NGSetupRequestIEs__value_PR_GlobalRANNodeID,
             &Alternatives::GlobalRANNodeID);
  auto& gnb = choose(node, ngap_GlobalRANNodeID_PR_globalGNB_ID, node.choice.globalGNB_ID);
  assign(gnb.pLMNIdentity, kPlmn);
  auto& gnb_id = emplace(gnb.gNB_ID);
  assign_bits(choose(gnb_id, ngap_GNB_ID_PR_gNB_ID, gnb_id.choice.gNB_ID), 1, 24);

  assign(add_ie(request, 82, ngap_Criticality_ignore, ngap_NGSetupRequestIEs__value_PR_RANNodeName,
                &Alternatives::RANNodeName),
         "gstack-gnb");

  auto& areas =
      add_ie(request, 102, ngap_Criticality_reject,
             ngap_NGSetupRequestIEs__value_PR_SupportedTAList, &Alternatives::SupportedTAList);
  auto& area = append(areas);
  assign(area.tAC, std::string_view("\0\0\1", 3));
  auto& plmn = append(area.broadcastPLMNList);
  assign(plmn.pLMNIdentity, kPlmn);
  assign(append(plmn.tAISliceSupportList).s_NSSAI.sST, "\1");

  add_ie(request, 21, ngap_Criticality_ignore, ngap_NGSetupRequestIEs__value_PR_PagingDRX,
         &Alternatives::PagingDRX) = ngap_PagingDRX_v128;

  EXPECT_EQ(encoded(encode_aper<ngap_NGAP_PDU_t>, *pdu), vector_octets("ng_setup_request"));
}

TEST(Asn1, EncodeRejectsInvalidMessages) {
  Octets out(64);

  const auto empty = make<rrc_BCCH_BCH_Message_t>();
  auto result = encode_uper(*empty, out);
  ASSERT_FALSE(result);
  EXPECT_EQ(result.error().code, Errc::invalid_argument);

  auto out_of_range = make_mib();
  out_of_range->message.choice.mib->ssb_SubcarrierOffset = 16;
  result = encode_uper(*out_of_range, out);
  ASSERT_FALSE(result);
  EXPECT_EQ(result.error().code, Errc::invalid_argument);
  EXPECT_NE(result.error().message.find("rrc_MIB.c"), std::string::npos) << result.error().message;
  EXPECT_FALSE(check_uper(*out_of_range));
  EXPECT_TRUE(check_uper(*make_mib()));

  auto unknown_value = make_mib();
  unknown_value->message.choice.mib->cellBarred = 2;
  EXPECT_FALSE(check_uper(*unknown_value));

  auto no_name = make<ngap_Extended_RANNodeName_t>();
  assign(emplace(no_name->rANNodeNameUTF8String), "");
  EXPECT_FALSE(check_aper(*no_name));
}

TEST(Asn1, ChecksContainedMessage) {
  Octets setup = vector_octets("rrc_setup");
  const Octets cell_group = vector_octets("cell_group_setup");
  ASSERT_TRUE(decode_uper<rrc_DL_CCCH_Message_t>(setup, kRejectUnknown));
  auto message = decode_uper<rrc_DL_CCCH_Message_t>(setup, kRejectUnknown);
  auto& contained =
      message.value()
          ->message.choice.c1->choice.rrcSetup->criticalExtensions.choice.rrcSetup->masterCellGroup;
  ASSERT_TRUE(std::equal(cell_group.begin(), cell_group.end(), contained.buf,
                         contained.buf + contained.size));
  std::memset(contained.buf, 0xff, contained.size);
  EXPECT_FALSE(check_uper(*message.value()));

  // The same damage on the wire: the octet string is not octet-aligned in UPER.
  const auto bit = [](const Octets& octets, size_t i) { return octets[i / 8] >> (7 - i % 8) & 1; };
  size_t start = 0;
  const auto matches = [&](size_t at) {
    for (size_t i = 0; i < 8 * cell_group.size(); ++i) {
      if (bit(setup, at + i) != bit(cell_group, i)) return false;
    }
    return true;
  };
  while (!matches(start)) ASSERT_LE(++start + 8 * cell_group.size(), 8 * setup.size());
  for (size_t i = start; i < start + 8 * cell_group.size(); ++i) {
    setup[i / 8] = static_cast<uint8_t>(setup[i / 8] | 0x80U >> (i % 8));
  }
  UnknownValues unknown;
  const auto damaged = decode_uper<rrc_DL_CCCH_Message_t>(setup, unknown);
  ASSERT_FALSE(damaged);
  EXPECT_EQ(damaged.error().code, Errc::parse_error);
  EXPECT_NE(damaged.error().message.find("CellGroupConfig"), std::string::npos)
      << damaged.error().message;
}

TEST(Asn1, RejectsOutOfRangeValueOnTheWire) {
  // physCellId is INTEGER (0..1007) in 10 bits, behind 2 CHOICE bits, 1 CHOICE bit and the 16 bits
  // of c-RNTI (TS 38.331 V17.18.0 6.2.2).
  Octets octets = vector_octets("rrc_reestablishment_request");
  for (size_t bit = 19; bit < 29; ++bit) {
    octets[bit / 8] = static_cast<uint8_t>(octets[bit / 8] | 0x80U >> (bit % 8));
  }
  UnknownValues unknown;
  const auto message = decode_uper<rrc_UL_CCCH_Message_t>(octets, unknown);
  ASSERT_FALSE(message);
  EXPECT_EQ(message.error().code, Errc::parse_error);
}

TEST(Asn1, AcceptsCapabilityOfALaterRelease) {
  const auto capability =
      decode_uper<rrc_UE_NR_Capability_t>(vector_octets("capability_rel18"), kRejectUnknown);
  ASSERT_TRUE(capability) << capability.error().message;
  // rel18 is the value after rel17: spare5 of this release.
  EXPECT_EQ(capability.value()->accessStratumRelease, rrc_AccessStratumRelease_rel17 + 1);
  EXPECT_NE(capability.value()->nonCriticalExtension, nullptr);

  const auto information = decode_uper<rrc_UL_DCCH_Message_t>(
      vector_octets("capability_information_rel18"), kRejectUnknown);
  EXPECT_TRUE(information) << information.error().message;
}

TEST(Asn1, AcceptsLaterExtensionInAContainer) {
  const auto capability = decode_uper<rrc_UE_NR_Capability_t>(
      vector_octets("capability_late_extension"), kRejectUnknown);
  ASSERT_TRUE(capability) << capability.error().message;
  EXPECT_NE(capability.value()->lateNonCriticalExtension, nullptr);
  // Only a received message may hold what this release cannot interpret.
  EXPECT_FALSE(check_uper(*capability.value()));
}

TEST(Asn1, SkipsUnknownChoiceAlternative) {
  UnknownValues unknown;
  const auto message =
      decode_uper<rrc_DL_DCCH_Message_t>(vector_octets("reconfiguration_unknown_event"), unknown);
  ASSERT_TRUE(message) << message.error().message;
  const auto& reconfiguration = *message.value()->message.choice.c1->choice.rrcReconfiguration;
  const auto& ies = *reconfiguration.criticalExtensions.choice.rrcReconfiguration;
  ASSERT_NE(ies.measConfig, nullptr);
  ASSERT_NE(ies.measConfig->reportConfigToAddModList, nullptr);
  ASSERT_EQ(ies.measConfig->reportConfigToAddModList->list.count, 1);
  const auto& report = ies.measConfig->reportConfigToAddModList->list.array[0]->reportConfig;
  ASSERT_EQ(report.present, rrc_ReportConfigToAddMod__reportConfig_PR_reportConfigNR);
  const auto& type = report.choice.reportConfigNR->reportType;
  ASSERT_EQ(type.present, rrc_ReportConfigNR__reportType_PR_eventTriggered);
  EXPECT_EQ(type.choice.eventTriggered->eventId.present,
            rrc_EventTriggerConfig__eventId_PR_NOTHING);
  EXPECT_EQ(unknown.size(), 1U);
  EXPECT_TRUE(is_unknown(unknown, type.choice.eventTriggered->eventId));
  EXPECT_FALSE(is_unknown(unknown, type.choice.eventTriggered->maxReportCells));
  EXPECT_EQ(type.choice.eventTriggered->maxReportCells, 1);
}

TEST(Asn1, KeepsUnknownNgapInformationElement) {
  const Octets octets = vector_octets("ng_setup_response_unknown_ie");
  const auto pdu = decode_aper<ngap_NGAP_PDU_t>(octets, kRejectUnknown);
  ASSERT_TRUE(pdu) << pdu.error().message;
  const auto& ies =
      pdu.value()->choice.successfulOutcome->value.choice.NGSetupResponse->protocolIEs.list;
  ASSERT_EQ(ies.count, 5);
  EXPECT_EQ(text(*ies.array[0]->value.choice.AMFName), "gstack-amf");
  EXPECT_EQ(ies.array[4]->id, 404);
  EXPECT_EQ(ies.array[4]->criticality, ngap_Criticality_ignore);
  EXPECT_EQ(ies.array[4]->value.present, ngap_NGSetupResponseIEs__value_PR_asn1cUnknown);
  EXPECT_EQ(encoded(encode_aper<ngap_NGAP_PDU_t>, *pdu.value()), octets);
}

TEST(Asn1, KeepsUnknownNgapCause) {
  const Octets octets = vector_octets("release_command_unknown_cause");
  UnknownValues unknown;
  const auto pdu = decode_aper<ngap_NGAP_PDU_t>(octets, unknown);
  ASSERT_TRUE(pdu) << pdu.error().message;
  const auto& ies =
      pdu.value()->choice.initiatingMessage->value.choice.UEContextReleaseCommand->protocolIEs.list;
  ASSERT_EQ(ies.count, 2);
  const auto& cause = *ies.array[1]->value.choice.Cause;
  ASSERT_EQ(cause.present, ngap_Cause_PR_radioNetwork);
  EXPECT_GT(cause.choice.radioNetwork,
            ngap_CauseRadioNetwork_misaligned_association_for_multicast_unicast);
  EXPECT_EQ(unknown.size(), 1U);
  EXPECT_TRUE(is_unknown(unknown, cause.choice.radioNetwork));
  EXPECT_EQ(encoded(encode_aper<ngap_NGAP_PDU_t>, *pdu.value()), octets);
}

// AMFName and AMFNameVisibleString are SIZE (1..150, ...) and AMFNameUTF8String the same in
// characters; the message holds 151, 200 and 151 (TS 38.413 V17.15.0 9.4.5).
TEST(Asn1, ReportsNamesLongerThanTheRoot) {
  UnknownValues unknown;
  const auto pdu =
      decode_aper<ngap_NGAP_PDU_t>(vector_octets("ng_setup_response_long_names"), unknown);
  ASSERT_TRUE(pdu) << pdu.error().message;
  const auto& ies =
      pdu.value()->choice.successfulOutcome->value.choice.NGSetupResponse->protocolIEs.list;
  ASSERT_EQ(ies.count, 5);
  const auto& name = *ies.array[0]->value.choice.AMFName;
  const auto& extended = *ies.array[4]->value.choice.Extended_AMFName;
  EXPECT_EQ(text(name), std::string(151, 'a'));
  EXPECT_EQ(text(*extended.aMFNameVisibleString), std::string(200, 'v'));
  EXPECT_EQ(extended.aMFNameUTF8String->size, 302U);
  EXPECT_EQ(unknown.size(), 3U);
  EXPECT_TRUE(is_unknown(unknown, name));
  EXPECT_TRUE(is_unknown(unknown, *extended.aMFNameVisibleString));
  EXPECT_TRUE(is_unknown(unknown, *extended.aMFNameUTF8String));
  EXPECT_FALSE(is_unknown(unknown, *ies.array[2]->value.choice.RelativeAMFCapacity));
  // We never send such a value.
  EXPECT_FALSE(check_aper(*pdu.value()));
}

TEST(Asn1, ReportsNumbersOutsideTheRoot) {
  UnknownValues unknown;
  const auto transfer = decode_aper<ngap_PDUSessionResourceSetupRequestTransfer_t>(
      vector_octets("setup_transfer_values_outside_root"), unknown);
  ASSERT_TRUE(transfer) << transfer.error().message;
  const auto& ies = transfer.value()->protocolIEs.list;
  ASSERT_EQ(ies.count, 4);
  const auto& bit_rate = *ies.array[0]->value.choice.PDUSessionAggregateMaximumBitRate;
  uint64_t downlink = 0;
  ASSERT_EQ(asn_INTEGER2uint64(&bit_rate.pDUSessionAggregateMaximumBitRateDL, &downlink), 0);
  EXPECT_EQ(downlink, 4'000'000'000'001U);
  const auto& flow = *ies.array[3]->value.choice.QosFlowSetupRequestList->list.array[0];
  const auto& qos = *flow.qosFlowLevelQosParameters->qosCharacteristics.choice.nonDynamic5QI;
  EXPECT_EQ(qos.fiveQI, 256);
  EXPECT_EQ(*qos.priorityLevelQos, 128);
  EXPECT_EQ(unknown.size(), 4U);
  EXPECT_TRUE(is_unknown(unknown, bit_rate.pDUSessionAggregateMaximumBitRateDL));
  EXPECT_TRUE(is_unknown(unknown, bit_rate.pDUSessionAggregateMaximumBitRateUL));
  EXPECT_TRUE(is_unknown(unknown, qos.fiveQI));
  EXPECT_TRUE(is_unknown(unknown, *qos.priorityLevelQos));
  EXPECT_FALSE(is_unknown(unknown, flow.qosFlowIdentifier));
  EXPECT_FALSE(check_aper(*transfer.value()));
}

// The contained transfer is accepted with the message; its values are reported when it is decoded.
TEST(Asn1, ReportsOnlyValuesOfTheMessageItself) {
  UnknownValues unknown;
  const auto pdu =
      decode_aper<ngap_NGAP_PDU_t>(vector_octets("context_setup_values_outside_root"), unknown);
  ASSERT_TRUE(pdu) << pdu.error().message;
  const auto& ies =
      pdu.value()
          ->choice.initiatingMessage->value.choice.InitialContextSetupRequest->protocolIEs.list;
  ASSERT_EQ(ies.count, 8);
  const auto& security = *ies.array[6]->value.choice.UESecurityCapabilities;
  EXPECT_EQ(security.nRencryptionAlgorithms.size, 3U);
  EXPECT_EQ(security.nRencryptionAlgorithms.bits_unused, 7);
  ASSERT_EQ(unknown.size(), 1U);
  EXPECT_TRUE(is_unknown(unknown, security.nRencryptionAlgorithms));
}

// Without the extension bit a length or a number outside the root is a transfer syntax error.
TEST(Asn1, RejectsValueOutsideTheRootWithoutExtensionBit) {
  // Extended-AMFName: extension bit 0, optional fields 100, SIZE extension bit 0, length - 1 in
  // 8 bits, padding, characters (X.691 ALIGNED).
  const auto name = [](size_t length) {
    const size_t bits = 0b0100'0U << 11U | (length - 1) << 3U;
    Octets octets = {static_cast<uint8_t>(bits >> 8U), static_cast<uint8_t>(bits)};
    octets.insert(octets.end(), length, 'a');
    return octets;
  };
  EXPECT_EQ(name(10)[0], vector_octets("extended_amf_name_visible")[0]);
  EXPECT_EQ(name(10)[1], vector_octets("extended_amf_name_visible")[1]);
  UnknownValues unknown;
  EXPECT_TRUE(decode_aper<ngap_Extended_AMFName_t>(name(150), unknown));
  EXPECT_FALSE(decode_aper<ngap_Extended_AMFName_t>(name(151), unknown));
  EXPECT_FALSE(decode_aper<ngap_Extended_AMFName_t>(name(200), unknown));
  EXPECT_TRUE(unknown.empty());
}

// The addresses in the report would point into the released message.
TEST(Asn1, FailureLeavesNoReport) {
  // Extended-AMFName: both names present, SIZE extension bit 1, padding; a visible string of 151
  // characters, a report; a UTF-8 string of one octet 80, a violation.
  Octets octets = {0b0110'1000, 0x80, 151};
  octets.insert(octets.end(), 151, 'v');
  Octets damaged = octets;
  octets.insert(octets.end(), {0x01, 'a'});
  damaged.insert(damaged.end(), {0x01, 0x80});
  UnknownValues unknown;
  EXPECT_TRUE(decode_aper<ngap_Extended_AMFName_t>(octets, unknown));
  EXPECT_EQ(unknown.size(), 1U);
  EXPECT_FALSE(decode_aper<ngap_Extended_AMFName_t>(damaged, unknown));
  EXPECT_TRUE(unknown.empty());
}

TEST(Asn1, RejectsMalformedUtf8) {
  // Extended-RANNodeName with only rANNodeNameUTF8String: 0010, padding, length, octets.
  const auto decode = [](std::initializer_list<uint8_t> name) {
    Octets octets = {0x20, static_cast<uint8_t>(name.size())};
    octets.insert(octets.end(), name);
    UnknownValues unknown;
    return static_cast<bool>(decode_aper<ngap_Extended_RANNodeName_t>(octets, unknown));
  };
  EXPECT_TRUE(decode({'a', 0xc4, 0x9f, 0xe2, 0x82, 0xac, 0xf4, 0x8f, 0xbf, 0xbf}));
  // RFC 3629, 3: surrogates, values above U+10FFFF, sequences of five octets, overlong forms.
  EXPECT_FALSE(decode({0xed, 0xa0, 0x80}));
  EXPECT_FALSE(decode({0xf4, 0x90, 0x80, 0x80}));
  EXPECT_FALSE(decode({0xf8, 0x88, 0x80, 0x80, 0x80}));
  EXPECT_FALSE(decode({0xc0, 0x80}));
  EXPECT_FALSE(decode({0x80}));
  EXPECT_FALSE(decode({0xe2, 0x82}));
}

TEST(Asn1, DecodesLargestUsageCount) {
  const auto transfer = decode_aper<ngap_PDUSessionResourceReleaseResponseTransfer_t>(
      vector_octets("release_response_usage_large"), kRejectUnknown);
  ASSERT_TRUE(transfer) << transfer.error().message;
  const auto& extensions = *transfer.value()->iE_Extensions;
  const auto& usage = *extensions.list.array[0]->extensionValue.choice.SecondaryRATUsageInformation;
  const auto& report = *usage.pDUSessionUsageReport->pDUSessionTimedReportList.list.array[0];
  uint64_t uplink = 0;
  uint64_t downlink = 0;
  ASSERT_EQ(asn_INTEGER2uint64(&report.usageCountUL, &uplink), 0);
  ASSERT_EQ(asn_INTEGER2uint64(&report.usageCountDL, &downlink), 0);
  EXPECT_EQ(uplink, uint64_t{1} << 63U);
  EXPECT_EQ(downlink, UINT64_MAX);
}

// The generated headers must not change the macros of the including file.
static_assert(SIZE_MAX == std::numeric_limits<size_t>::max());

struct NoContent {
  NULL_t value;
};

}  // namespace

// A type whose encoding has no bits: NULL.
template <>
struct TypeTraits<NoContent> {
  static const asn_TYPE_descriptor_t& descriptor() noexcept { return asn_DEF_NULL; }
};

namespace {

// A complete encoding without bits is one zero octet (X.691 (02/2021) 11.1).
TEST(Asn1, EncodingHasAtLeastOneOctet) {
  const auto message = make<NoContent>();
  Octets out = {0xff, 0xff};
  for (const auto encode : {encode_uper<NoContent>, encode_aper<NoContent>}) {
    out.assign(2, 0xff);
    const auto size = encode(*message, out);
    ASSERT_TRUE(size) << size.error().message;
    EXPECT_EQ(size.value(), 1U);
    EXPECT_EQ(out, (Octets{0x00, 0xff}));
    const auto none = encode(*message, {});
    ASSERT_FALSE(none);
    EXPECT_EQ(none.error().code, Errc::no_resource);
  }
  EXPECT_TRUE(decode_uper<NoContent>(Octets{0x00}, kRejectUnknown));
  EXPECT_FALSE(decode_uper<NoContent>({}, kRejectUnknown));
}

TEST(Asn1, AssignmentMistakesAbort) {
  auto message = make_mib();
  auto& type = message->message;
  EXPECT_DEATH(emplace(type.choice.mib), "already set");
  EXPECT_DEATH(choose(type, rrc_BCCH_BCH_MessageType_PR_mib, type.choice.mib), "already chosen");
  auto other = make<rrc_BCCH_BCH_Message_t>();
  EXPECT_DEATH(choose(other->message, rrc_BCCH_BCH_MessageType_PR_mib, type.choice.mib),
               "not of this CHOICE");
}

TEST(Asn1, OwnershipMovesWithThePointer) {
  Ptr<rrc_BCCH_BCH_Message_t> first = make_mib();
  Ptr<rrc_BCCH_BCH_Message_t> second = std::move(first);
  EXPECT_EQ(first, nullptr);
  ASSERT_NE(second, nullptr);
  second = make_mib();  // releases the first message with all its members
  rrc_BCCH_BCH_Message_t* raw = second.release();
  EXPECT_EQ(second, nullptr);
  second.reset(raw);
  second.reset();
  EXPECT_EQ(second, nullptr);
}

// LeakSanitizer reports what is lost: `present` alone tells the message what to release.
TEST(Asn1, PartlyBuiltMessageIsReleased) {
  using Alternatives = decltype(ngap_NGSetupRequestIEs__value::choice);
  auto pdu = make<ngap_NGAP_PDU_t>();
  auto& request = make_ng_setup_request(*pdu);
  for (int i = 0; i < 20; ++i) {
    assign(add_ie(request, 82, ngap_Criticality_ignore,
                  ngap_NGSetupRequestIEs__value_PR_RANNodeName, &Alternatives::RANNodeName),
           "gstack-gnb");
  }
  EXPECT_EQ(request.protocolIEs.list.count, 20);
  EXPECT_EQ(request.protocolIEs.list.array[0]->value.present,
            ngap_NGSetupRequestIEs__value_PR_RANNodeName);
}

// X.691 11.9: the length in front of an open type or an OCTET STRING, in fragments from 16K on
Octets with_length(std::span<const uint8_t> contents) {
  constexpr size_t kFragment = 16384;
  Octets out;
  while (contents.size() >= kFragment) {
    const size_t count = std::min<size_t>(contents.size() / kFragment, 4);
    out.push_back(static_cast<uint8_t>(0xC0 | count));
    const auto fragments = contents.first(count * kFragment);
    out.insert(out.end(), fragments.begin(), fragments.end());
    contents = contents.subspan(count * kFragment);
  }
  if (contents.size() >= 128) out.push_back(static_cast<uint8_t>(0x80 | contents.size() >> 8));
  out.push_back(static_cast<uint8_t>(contents.size()));
  out.insert(out.end(), contents.begin(), contents.end());
  return out;
}

// K_gNB is in the BIT STRING of the message, in the open type of its IE and in the one of the whole
// message. With a UE radio capability behind it the latter grows while it is read.
TEST(Asn1, FreedMemoryHoldsNoKey) {
  constexpr size_t kHeader = 3, kLength = 2, kKey = gstack::test::HiddenSecret::kSize;
  const Octets request = vector_octets("initial_context_setup_request");  // ends with the key
  Octets message(request.begin() + kHeader + kLength, request.end());
  ++message.at(2);                                // the number of IEs
  message.insert(message.end(), {0, 117, 0x40});  // UERadioCapability, ignore
  const Octets capability = with_length(with_length(Octets(40'000)));
  message.insert(message.end(), capability.begin(), capability.end());
  Octets longer(request.begin(), request.begin() + kHeader);
  const Octets contents = with_length(message);
  longer.insert(longer.end(), contents.begin(), contents.end());

  uint8_t seed = 0;
  for (Octets octets : {request, longer}) {
    SCOPED_TRACE(octets.size());
    const gstack::test::HiddenSecret key(++seed);
    const auto place =
        std::search(octets.begin(), octets.end(), request.end() - kKey, request.end());
    ASSERT_NE(place, octets.end());
    key.reveal({&*place, kKey});
    {
      const auto pdu = decode_aper<ngap_NGAP_PDU_t>(octets, kRejectUnknown);
      gstack::test::HiddenSecret::wipe(octets);
      ASSERT_TRUE(pdu) << pdu.error().message;
      EXPECT_GE(key.traces(), 1U) << "the search does not find what must be there";
    }
    EXPECT_EQ(key.traces(), 0U);
  }
}

TEST(Asn1, RandomInputNeverSucceedsWithoutMessage) {
  UnknownValues unknown;
  EXPECT_FALSE(decode_uper<rrc_UL_DCCH_Message_t>({}, unknown));
  EXPECT_FALSE(decode_aper<ngap_NGAP_PDU_t>({}, unknown));
  const std::array<uint8_t, 64> ones = [] {
    std::array<uint8_t, 64> octets{};
    octets.fill(0xff);
    return octets;
  }();
  EXPECT_FALSE(decode_uper<rrc_UE_NR_Capability_t>(ones, unknown));
  EXPECT_FALSE(decode_aper<ngap_NGAP_PDU_t>(ones, unknown));
}

}  // namespace
}  // namespace gstack::asn1
