#include "tests/ran/rrc_ue/uplink.h"

#include <rrc_CounterCheckResponse-IEs.h>
#include <rrc_CounterCheckResponse.h>
#include <rrc_FailureInformation-IEs.h>
#include <rrc_FailureInformation.h>
#include <rrc_RRCReconfigurationComplete-IEs.h>
#include <rrc_RRCReconfigurationComplete.h>
#include <rrc_RRCReestablishmentComplete-IEs.h>
#include <rrc_RRCReestablishmentComplete.h>
#include <rrc_RRCReestablishmentRequest-IEs.h>
#include <rrc_RRCReestablishmentRequest.h>
#include <rrc_RRCResumeRequest-IEs.h>
#include <rrc_RRCResumeRequest.h>
#include <rrc_RRCSetupComplete-IEs.h>
#include <rrc_RRCSetupComplete.h>
#include <rrc_RRCSetupRequest-IEs.h>
#include <rrc_RRCSetupRequest.h>
#include <rrc_RegisteredAMF.h>
#include <rrc_SecurityModeComplete-IEs.h>
#include <rrc_SecurityModeComplete.h>
#include <rrc_SecurityModeFailure-IEs.h>
#include <rrc_SecurityModeFailure.h>
#include <rrc_UE-CapabilityRAT-Container.h>
#include <rrc_UE-CapabilityRAT-ContainerList.h>
#include <rrc_UECapabilityInformation-IEs.h>
#include <rrc_UECapabilityInformation.h>
#include <rrc_UL-CCCH-Message.h>
#include <rrc_UL-DCCH-Message.h>
#include <rrc_ULDedicatedMessageSegment-r16-IEs.h>
#include <rrc_ULDedicatedMessageSegment-r16.h>
#include <rrc_ULInformationTransfer-IEs.h>
#include <rrc_ULInformationTransfer.h>

#include <algorithm>
#include <stdexcept>
#include <type_traits>

#include "common/asn1/asn1.h"
#include "ran/rrc/codec/fields.h"

namespace gstack::ran::rrc::test {
namespace {

using asn1::choose;
using asn1::emplace;

template <class Message>
Bytes finish(const Message& message) {
  Result<Bytes> octets = to_octets(message, 200'000);
  if (!octets) throw std::runtime_error(octets.error().message);
  return octets.value();
}

using C1 = std::remove_pointer_t<decltype(decltype(rrc_UL_DCCH_MessageType_t::choice)::c1)>;
using Kind = decltype(C1::present);

// A message of UL-DCCH with a transaction and the IEs that `fill` writes
template <class Body, class Fill>
Bytes dcch(Kind kind, Body* decltype(C1::choice)::*body, Fill fill) {
  const auto pdu = asn1::make<rrc_UL_DCCH_Message_t>();
  auto& c1 = choose(pdu->message, rrc_UL_DCCH_MessageType_PR_c1, pdu->message.choice.c1);
  fill(choose(c1, kind, c1.choice.*body));
  return finish(*pdu);
}

template <class Body, class Ies>
auto& ies_of(Body& body, Ies& ies) {
  return choose(body.criticalExtensions, static_cast<decltype(body.criticalExtensions.present)>(1),
                ies);
}

auto& ccch(rrc_UL_CCCH_Message_t& pdu) {
  return choose(pdu.message, rrc_UL_CCCH_MessageType_PR_c1, pdu.message.choice.c1);
}

}  // namespace

Bytes setup_request(uint64_t s_tmsi_part1, long cause) {
  const auto pdu = asn1::make<rrc_UL_CCCH_Message_t>();
  auto& c1 = ccch(*pdu);
  auto& ies = choose(c1, rrc_UL_CCCH_MessageType__c1_PR_rrcSetupRequest, c1.choice.rrcSetupRequest)
                  .rrcSetupRequest;
  set_bits(choose(ies.ue_Identity, rrc_InitialUE_Identity_PR_ng_5G_S_TMSI_Part1,
                  ies.ue_Identity.choice.ng_5G_S_TMSI_Part1),
           s_tmsi_part1, 39);
  ies.establishmentCause = cause;
  set_bits(ies.spare, 0, 1);
  return finish(*pdu);
}

Bytes setup_request_random(uint64_t value, long cause) {
  const auto pdu = asn1::make<rrc_UL_CCCH_Message_t>();
  auto& c1 = ccch(*pdu);
  auto& ies = choose(c1, rrc_UL_CCCH_MessageType__c1_PR_rrcSetupRequest, c1.choice.rrcSetupRequest)
                  .rrcSetupRequest;
  set_bits(choose(ies.ue_Identity, rrc_InitialUE_Identity_PR_randomValue,
                  ies.ue_Identity.choice.randomValue),
           value, 39);
  ies.establishmentCause = cause;
  set_bits(ies.spare, 0, 1);
  return finish(*pdu);
}

Bytes resume_request(long cause) {
  const auto pdu = asn1::make<rrc_UL_CCCH_Message_t>();
  auto& c1 = ccch(*pdu);
  auto& ies =
      choose(c1, rrc_UL_CCCH_MessageType__c1_PR_rrcResumeRequest, c1.choice.rrcResumeRequest)
          .rrcResumeRequest;
  set_bits(ies.resumeIdentity, 5, 24);
  set_bits(ies.resumeMAC_I, 6, 16);
  ies.resumeCause = cause;
  set_bits(ies.spare, 0, 1);
  return finish(*pdu);
}

Bytes reestablishment_request(Rnti c_rnti, uint16_t pci, uint16_t short_mac_i, long cause) {
  const auto pdu = asn1::make<rrc_UL_CCCH_Message_t>();
  auto& c1 = ccch(*pdu);
  auto& ies = choose(c1, rrc_UL_CCCH_MessageType__c1_PR_rrcReestablishmentRequest,
                     c1.choice.rrcReestablishmentRequest)
                  .rrcReestablishmentRequest;
  ies.ue_Identity.c_RNTI = c_rnti;
  ies.ue_Identity.physCellId = pci;
  set_bits(ies.ue_Identity.shortMAC_I, short_mac_i, 16);
  ies.reestablishmentCause = cause;
  set_bits(ies.spare, 0, 1);
  return finish(*pdu);
}

Bytes setup_complete(uint8_t transaction, const Bytes& nas, long selected_plmn,
                     std::optional<uint16_t> s_tmsi_part2, std::optional<uint32_t> amf_identifier) {
  return dcch(
      rrc_UL_DCCH_MessageType__c1_PR_rrcSetupComplete, &decltype(C1::choice)::rrcSetupComplete,
      [&](rrc_RRCSetupComplete_t& body) {
        body.rrc_TransactionIdentifier = transaction;
        auto& ies = ies_of(body, body.criticalExtensions.choice.rrcSetupComplete);
        ies.selectedPLMN_Identity = selected_plmn;
        set_octets(ies.dedicatedNAS_Message, nas);
        if (amf_identifier) {
          set_bits(emplace(ies.registeredAMF).amf_Identifier, *amf_identifier, 24);
        }
        if (s_tmsi_part2) {
          auto& value = emplace(ies.ng_5G_S_TMSI_Value);
          set_bits(choose(value, rrc_RRCSetupComplete_IEs__ng_5G_S_TMSI_Value_PR_ng_5G_S_TMSI_Part2,
                          value.choice.ng_5G_S_TMSI_Part2),
                   *s_tmsi_part2, 9);
        }
      });
}

Bytes reconfiguration_complete(uint8_t transaction) {
  return dcch(rrc_UL_DCCH_MessageType__c1_PR_rrcReconfigurationComplete,
              &decltype(C1::choice)::rrcReconfigurationComplete, [&](auto& body) {
                body.rrc_TransactionIdentifier = transaction;
                ies_of(body, body.criticalExtensions.choice.rrcReconfigurationComplete);
              });
}
Bytes reestablishment_complete(uint8_t transaction) {
  return dcch(rrc_UL_DCCH_MessageType__c1_PR_rrcReestablishmentComplete,
              &decltype(C1::choice)::rrcReestablishmentComplete, [&](auto& body) {
                body.rrc_TransactionIdentifier = transaction;
                ies_of(body, body.criticalExtensions.choice.rrcReestablishmentComplete);
              });
}
Bytes security_mode_complete(uint8_t transaction) {
  return dcch(rrc_UL_DCCH_MessageType__c1_PR_securityModeComplete,
              &decltype(C1::choice)::securityModeComplete, [&](auto& body) {
                body.rrc_TransactionIdentifier = transaction;
                ies_of(body, body.criticalExtensions.choice.securityModeComplete);
              });
}
Bytes security_mode_failure(uint8_t transaction) {
  return dcch(rrc_UL_DCCH_MessageType__c1_PR_securityModeFailure,
              &decltype(C1::choice)::securityModeFailure, [&](auto& body) {
                body.rrc_TransactionIdentifier = transaction;
                ies_of(body, body.criticalExtensions.choice.securityModeFailure);
              });
}
Bytes information_transfer(const Bytes& nas) {
  return dcch(rrc_UL_DCCH_MessageType__c1_PR_ulInformationTransfer,
              &decltype(C1::choice)::ulInformationTransfer, [&](auto& body) {
                auto& ies = ies_of(body, body.criticalExtensions.choice.ulInformationTransfer);
                set_octets(emplace(ies.dedicatedNAS_Message), nas);
              });
}
Bytes capability_information(uint8_t transaction, const Bytes& capability) {
  return dcch(rrc_UL_DCCH_MessageType__c1_PR_ueCapabilityInformation,
              &decltype(C1::choice)::ueCapabilityInformation, [&](auto& body) {
                body.rrc_TransactionIdentifier = transaction;
                auto& ies = ies_of(body, body.criticalExtensions.choice.ueCapabilityInformation);
                auto& list = emplace(ies.ue_CapabilityRAT_ContainerList);
                if (capability.empty()) return;
                auto& item = asn1::append(list);
                item.rat_Type = 0;  // nr
                set_octets(item.ue_CapabilityRAT_Container, capability);
              });
}
Bytes counter_check_response(uint8_t transaction) {
  return dcch(rrc_UL_DCCH_MessageType__c1_PR_counterCheckResponse,
              &decltype(C1::choice)::counterCheckResponse, [&](auto& body) {
                body.rrc_TransactionIdentifier = transaction;
                ies_of(body, body.criticalExtensions.choice.counterCheckResponse);
              });
}
Bytes failure_information() {
  return dcch(rrc_UL_DCCH_MessageType__c1_PR_failureInformation,
              &decltype(C1::choice)::failureInformation,
              [&](auto& body) { ies_of(body, body.criticalExtensions.choice.failureInformation); });
}

Bytes message_segment(uint8_t number, bool last, const Bytes& part) {
  const auto pdu = asn1::make<rrc_UL_DCCH_Message_t>();
  auto& extension = choose(pdu->message, rrc_UL_DCCH_MessageType_PR_messageClassExtension,
                           pdu->message.choice.messageClassExtension);
  auto& c2 =
      choose(extension, rrc_UL_DCCH_MessageType__messageClassExtension_PR_c2, extension.choice.c2);
  auto& body = choose(
      c2, rrc_UL_DCCH_MessageType__messageClassExtension__c2_PR_ulDedicatedMessageSegment_r16,
      c2.choice.ulDedicatedMessageSegment_r16);
  auto& ies = ies_of(body, body.criticalExtensions.choice.ulDedicatedMessageSegment_r16);
  ies.segmentNumber_r16 = number;
  set_octets(ies.rrc_MessageSegmentContainer_r16, part);
  ies.rrc_MessageSegmentType_r16 = last ? 1 : 0;
  return finish(*pdu);
}

std::vector<Bytes> in_segments(const Bytes& message, size_t octets) {
  std::vector<Bytes> segments;
  for (size_t at = 0; at < message.size(); at += octets) {
    const size_t end = std::min(message.size(), at + octets);
    segments.push_back(message_segment(
        static_cast<uint8_t>(segments.size()), end == message.size(),
        {message.begin() + static_cast<long>(at), message.begin() + static_cast<long>(end)}));
  }
  return segments;
}

}  // namespace gstack::ran::rrc::test
