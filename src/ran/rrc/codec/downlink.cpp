#include "ran/rrc/codec/downlink.h"

#include <rrc_DL-CCCH-Message.h>
#include <rrc_DL-DCCH-Message.h>
#include <rrc_DLInformationTransfer-IEs.h>
#include <rrc_DLInformationTransfer.h>
#include <rrc_FreqBandInformation.h>
#include <rrc_FreqBandInformationNR.h>
#include <rrc_FreqBandList.h>
#include <rrc_MasterKeyUpdate.h>
#include <rrc_RRCReconfiguration-IEs.h>
#include <rrc_RRCReconfiguration-v1530-IEs.h>
#include <rrc_RRCReconfiguration.h>
#include <rrc_RRCReestablishment-IEs.h>
#include <rrc_RRCReestablishment.h>
#include <rrc_RRCReject-IEs.h>
#include <rrc_RRCReject.h>
#include <rrc_RRCRelease-IEs.h>
#include <rrc_RRCRelease.h>
#include <rrc_RRCSetup-IEs.h>
#include <rrc_RRCSetup.h>
#include <rrc_SRB-ToAddMod.h>
#include <rrc_SRB-ToAddModList.h>
#include <rrc_SecurityModeCommand-IEs.h>
#include <rrc_SecurityModeCommand.h>
#include <rrc_UE-CapabilityRAT-Request.h>
#include <rrc_UE-CapabilityRequestFilterNR.h>
#include <rrc_UECapabilityEnquiry-IEs.h>
#include <rrc_UECapabilityEnquiry-v1560-IEs.h>
#include <rrc_UECapabilityEnquiry-v1610-IEs.h>
#include <rrc_UECapabilityEnquiry.h>

#include <type_traits>

#include "ran/rrc/codec/cell_group.h"
#include "ran/rrc/codec/fields.h"
#include "ran/rrc/codec/radio_bearer.h"

namespace gstack::ran::rrc {
namespace {

using asn1::append;
using asn1::choose;
using asn1::emplace;

// The messages of the class c1
using DlCcch = decltype(std::remove_pointer_t<
                        decltype(decltype(rrc_DL_CCCH_MessageType_t::choice)::c1)>::choice);
using DlDcch = decltype(std::remove_pointer_t<
                        decltype(decltype(rrc_DL_DCCH_MessageType_t::choice)::c1)>::choice);

// Selects a message, e.g. (pdu, rrc_DL_DCCH_MessageType__c1_PR_rrcRelease, &DlDcch::rrcRelease).
template <class Message, class Kind, class Body, class C1>
Body& start(Message& message, Kind kind, Body* C1::*body) {
  auto& c1 = choose(message.message, static_cast<decltype(message.message.present)>(1),
                    message.message.choice.c1);
  return choose(c1, kind, c1.choice.*body);
}
// Its contents: the first alternative of criticalExtensions
template <class Extensions, class Contents>
auto& contents(Extensions& extensions, Contents& alternative) {
  return choose(extensions, static_cast<decltype(extensions.present)>(1), alternative);
}

}  // namespace

Result<Bytes> encode_setup(uint8_t transaction, const CellConfig& cell, const UeL2Config& config) {
  const auto message = asn1::make<rrc_DL_CCCH_Message_t>();
  auto& body = start(*message, rrc_DL_CCCH_MessageType__c1_PR_rrcSetup, &DlCcch::rrcSetup);
  body.rrc_TransactionIdentifier = transaction;
  auto& setup = contents(body.criticalExtensions, body.criticalExtensions.choice.rrcSetup);
  append(emplace(emplace(setup.radioBearerConfig).srb_ToAddModList)).srb_Identity = 1;
  Faults faults;
  const auto group = asn1::make<rrc_CellGroupConfig_t>();
  set_cell_group(*group, cell, config, faults);
  if (!faults) set_container(setup.masterCellGroup, *group, faults);
  return to_octets(*message, faults);
}

Result<Bytes> encode_reject(uint8_t wait_s) {
  const auto message = asn1::make<rrc_DL_CCCH_Message_t>();
  auto& body = start(*message, rrc_DL_CCCH_MessageType__c1_PR_rrcReject, &DlCcch::rrcReject);
  auto& reject = contents(body.criticalExtensions, body.criticalExtensions.choice.rrcReject);
  set(reject.waitTime, wait_s);  // always included (TS 38.331 V17.18.0 6.2.2)
  return to_octets(*message);
}

Result<Bytes> encode_reestablishment(uint8_t transaction, uint8_t next_hop_chaining_count) {
  const auto message = asn1::make<rrc_DL_DCCH_Message_t>();
  auto& body = start(*message, rrc_DL_DCCH_MessageType__c1_PR_rrcReestablishment,
                     &DlDcch::rrcReestablishment);
  body.rrc_TransactionIdentifier = transaction;
  auto& reestablishment =
      contents(body.criticalExtensions, body.criticalExtensions.choice.rrcReestablishment);
  reestablishment.nextHopChainingCount = next_hop_chaining_count;
  return to_octets(*message);
}

Result<Bytes> encode_security_mode_command(uint8_t transaction, SecurityAlgorithms security) {
  const auto message = asn1::make<rrc_DL_DCCH_Message_t>();
  auto& body = start(*message, rrc_DL_DCCH_MessageType__c1_PR_securityModeCommand,
                     &DlDcch::securityModeCommand);
  body.rrc_TransactionIdentifier = transaction;
  auto& command =
      contents(body.criticalExtensions, body.criticalExtensions.choice.securityModeCommand);
  auto& algorithms = command.securityConfigSMC.securityAlgorithmConfig;
  algorithms.cipheringAlgorithm = static_cast<long>(security.nea);
  set(algorithms.integrityProtAlgorithm, static_cast<long>(security.nia));
  return to_octets(*message);
}

Result<Bytes> encode_capability_enquiry(uint8_t transaction, uint16_t band) {
  const auto message = asn1::make<rrc_DL_DCCH_Message_t>();
  auto& body = start(*message, rrc_DL_DCCH_MessageType__c1_PR_ueCapabilityEnquiry,
                     &DlDcch::ueCapabilityEnquiry);
  body.rrc_TransactionIdentifier = transaction;
  auto& enquiry =
      contents(body.criticalExtensions, body.criticalExtensions.choice.ueCapabilityEnquiry);
  Faults faults;
  auto& request = append(enquiry.ue_CapabilityRAT_RequestList);
  request.rat_Type = rrc_RAT_Type_nr;
  const auto filter = asn1::make<rrc_UE_CapabilityRequestFilterNR_t>();
  auto& band_information = append(emplace(filter->frequencyBandListFilter));
  choose(band_information, rrc_FreqBandInformation_PR_bandInformationNR,
         band_information.choice.bandInformationNR)
      .bandNR = band;
  set_container(emplace(request.capabilityRequestFilter), *filter, faults);
  const auto extension = asn1::make<rrc_UECapabilityEnquiry_v1560_IEs_t>();
  set(emplace(extension->nonCriticalExtension).rrc_SegAllowed_r16,
      rrc_UECapabilityEnquiry_v1610_IEs__rrc_SegAllowed_r16_enabled);
  set_container(emplace(enquiry.ue_CapabilityEnquiryExt), *extension, faults);
  return to_octets(*message, faults);
}

Result<Bytes> encode_reconfiguration(const CellConfig& cell, const Reconfiguration& message) {
  const bool sync = message.occasion == Reconfiguration::Occasion::KeyRefresh;
  Faults faults;
  if (sync != message.refresh.has_value()) faults.report("refresh", "belongs to a key refresh");
  if (sync && !message.nas.empty()) {  // Cond nonHO
    faults.report("nas", "not in a reconfiguration with sync");
  }
  if (faults) return faults.result().error();

  const auto pdu = asn1::make<rrc_DL_DCCH_Message_t>();
  auto& body =
      start(*pdu, rrc_DL_DCCH_MessageType__c1_PR_rrcReconfiguration, &DlDcch::rrcReconfiguration);
  body.rrc_TransactionIdentifier = message.transaction;
  auto& reconfiguration =
      contents(body.criticalExtensions, body.criticalExtensions.choice.rrcReconfiguration);

  auto bearers = asn1::make<rrc_RadioBearerConfig_t>();
  if (set_radio_bearers(*bearers, message, faults)) {
    reconfiguration.radioBearerConfig = bearers.release();
  }
  const auto group = asn1::make<rrc_CellGroupConfig_t>();
  const bool group_changes = set_cell_group(*group, cell, message, faults);
  if (faults) return faults.result().error();

  if (group_changes || !message.nas.empty()) {
    auto& v1530 = emplace(reconfiguration.nonCriticalExtension);
    if (group_changes) set_container(emplace(v1530.masterCellGroup), *group, faults);
    if (!message.nas.empty()) {
      auto& list = emplace(v1530.dedicatedNAS_MessageList);
      for (const Bytes& nas : message.nas) set_octets(append(list), nas);
    }
    if (sync) {
      auto& key = emplace(v1530.masterKeyUpdate);
      key.keySetChangeIndicator = message.refresh->key_set_change ? 1 : 0;
      key.nextHopChainingCount = message.refresh->next_hop_chaining_count;
    }
  }
  return to_octets(*pdu, faults);
}

Result<Bytes> encode_information_transfer(uint8_t transaction, std::span<const uint8_t> nas) {
  const auto message = asn1::make<rrc_DL_DCCH_Message_t>();
  auto& body = start(*message, rrc_DL_DCCH_MessageType__c1_PR_dlInformationTransfer,
                     &DlDcch::dlInformationTransfer);
  body.rrc_TransactionIdentifier = transaction;
  auto& transfer =
      contents(body.criticalExtensions, body.criticalExtensions.choice.dlInformationTransfer);
  set_octets(emplace(transfer.dedicatedNAS_Message), nas);
  return to_octets(*message);
}

Result<Bytes> encode_release(uint8_t transaction) {
  const auto message = asn1::make<rrc_DL_DCCH_Message_t>();
  auto& body = start(*message, rrc_DL_DCCH_MessageType__c1_PR_rrcRelease, &DlDcch::rrcRelease);
  body.rrc_TransactionIdentifier = transaction;
  contents(body.criticalExtensions, body.criticalExtensions.choice.rrcRelease);
  return to_octets(*message);
}

}  // namespace gstack::ran::rrc
