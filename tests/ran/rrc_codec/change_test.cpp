#include <gtest/gtest.h>
#include <rrc_BWP-DownlinkDedicated.h>
#include <rrc_BWP-UplinkDedicated.h>
#include <rrc_CSI-MeasConfig.h>
#include <rrc_CellGroupConfig.h>
#include <rrc_DL-DCCH-Message.h>
#include <rrc_DRB-ToAddMod.h>
#include <rrc_DRB-ToAddModList.h>
#include <rrc_DRB-ToReleaseList.h>
#include <rrc_LogicalChannelConfig.h>
#include <rrc_MAC-CellGroupConfig.h>
#include <rrc_PDCCH-Config.h>
#include <rrc_PDCP-Config.h>
#include <rrc_PDSCH-Config.h>
#include <rrc_PUCCH-Config.h>
#include <rrc_PUCCH-Resource.h>
#include <rrc_PUCCH-ResourceSet.h>
#include <rrc_PUSCH-Config.h>
#include <rrc_RLC-BearerConfig.h>
#include <rrc_RLC-Config.h>
#include <rrc_RRCReconfiguration-IEs.h>
#include <rrc_RRCReconfiguration-v1530-IEs.h>
#include <rrc_RRCReconfiguration.h>
#include <rrc_RadioBearerConfig.h>
#include <rrc_SRB-ToAddMod.h>
#include <rrc_SRB-ToAddModList.h>
#include <rrc_SRS-Config.h>
#include <rrc_SchedulingRequestConfig.h>
#include <rrc_SearchSpace.h>
#include <rrc_ServingCellConfig.h>
#include <rrc_SetupRelease.h>
#include <rrc_SpCellConfig.h>
#include <rrc_UplinkConfig.h>

#include <stdexcept>
#include <string>
#include <utility>

#include "common/asn1/asn1.h"
#include "ran/rrc/codec/downlink.h"
#include "tests/ran/rrc_codec/support.h"

// What an RRCReconfiguration has and does not have for a change, read back with the decoder that
// tests/common/asn1 checks against pycrate. The conditions are those of TS 38.331 V17.18.0 6.3.2.
namespace gstack::ran::rrc::test {
namespace {

using Occasion = Reconfiguration::Occasion;

template <class T>
const T& there(const T* field) {
  if (field == nullptr) throw std::runtime_error("the field is absent");
  return *field;
}

struct Decoded {
  explicit Decoded(const Result<Bytes>& octets) {
    if (!octets) throw std::runtime_error(octets.error().message);
    message =
        asn1::decode_uper<rrc_DL_DCCH_Message_t>(octets.value(), asn1::kRejectUnknown).value();
    ies = message->message.choice.c1->choice.rrcReconfiguration->criticalExtensions.choice
              .rrcReconfiguration;
    v1530 = ies->nonCriticalExtension;
    if (v1530 != nullptr && v1530->masterCellGroup != nullptr) {
      group = asn1::decode_uper<rrc_CellGroupConfig_t>(
                  {v1530->masterCellGroup->buf, v1530->masterCellGroup->size}, asn1::kRejectUnknown)
                  .value();
    }
  }
  const rrc_ServingCellConfig_t& cell() const {
    return there(there(there(group.get()).spCellConfig).spCellConfigDedicated);
  }
  const rrc_BWP_DownlinkDedicated_t& downlink() const { return there(cell().initialDownlinkBWP); }
  const rrc_BWP_UplinkDedicated_t& uplink() const {
    return there(there(cell().uplinkConfig).initialUplinkBWP);
  }
  const rrc_PUCCH_Config_t& pucch() const {
    return there(there(uplink().pucch_Config).choice.setup);
  }

  asn1::Ptr<rrc_DL_DCCH_Message_t> message;
  asn1::Ptr<rrc_CellGroupConfig_t> group;
  const rrc_RRCReconfiguration_IEs_t* ies = nullptr;
  const rrc_RRCReconfiguration_v1530_IEs_t* v1530 = nullptr;
};

Change connected() {
  Change change(make_test_cell(20));
  change.connect();
  return change;
}

TEST(RrcChange, NothingChangesNothingIsSent) {
  Change change = connected();
  const Decoded empty(change.encode());
  EXPECT_EQ(empty.ies->radioBearerConfig, nullptr);
  EXPECT_EQ(empty.v1530, nullptr);
  // What only MAC uses does not reach the UE.
  change.l2_after.sched.ambr_dl = 1'000'000;
  change.l2_after.channels[2].qos.gfbr_dl = 1000;
  change.l2_after.channels[2].epoch = 7;
  EXPECT_EQ(Decoded(change.encode()).v1530, nullptr);
  change.nas.push_back({1, 2, 3});
  const Decoded nas(change.encode());
  ASSERT_NE(nas.v1530, nullptr);
  EXPECT_EQ(nas.v1530->masterCellGroup, nullptr);
  EXPECT_EQ(nas.v1530->dedicatedNAS_MessageList->list.count, 1);
}

TEST(RrcChange, OnlyTheChangedBearerParameters) {
  Change change = connected();
  change.l2_after.channels[2].priority = 9;
  const Decoded channel(change.encode());
  EXPECT_EQ(channel.ies->radioBearerConfig, nullptr);
  ASSERT_EQ(channel.group->rlc_BearerToAddModList->list.count, 1);
  const rrc_RLC_BearerConfig_t& bearer = *channel.group->rlc_BearerToAddModList->list.array[0];
  EXPECT_EQ(bearer.logicalChannelIdentity, 4);
  EXPECT_EQ(bearer.servedRadioBearer, nullptr);  // Cond LCH-SetupOnly
  EXPECT_EQ(bearer.reestablishRLC, nullptr);
  EXPECT_EQ(bearer.rlc_Config, nullptr);
  EXPECT_EQ(bearer.mac_LogicalChannelConfig->ul_SpecificParameters->priority, 9);
  EXPECT_EQ(channel.group->mac_CellGroupConfig, nullptr);
  EXPECT_EQ(channel.group->physicalCellGroupConfig, nullptr);
  EXPECT_EQ(channel.group->spCellConfig, nullptr);

  change = connected();
  change.l2_after.channels[2].rlc.t_status_prohibit_ms = 20;
  const Decoded rlc(change.encode());
  const rrc_RLC_BearerConfig_t& timers = *rlc.group->rlc_BearerToAddModList->list.array[0];
  EXPECT_EQ(timers.mac_LogicalChannelConfig, nullptr);
  EXPECT_EQ(timers.rlc_Config->choice.am->ul_AM_RLC.sn_FieldLength, nullptr);  // Cond Reestab
  EXPECT_EQ(timers.rlc_Config->choice.am->dl_AM_RLC.sn_FieldLength, nullptr);

  change = connected();
  change.occasion = Occasion::AfterReestablishment;
  change.l2_after.channels[2].rlc.sn_bits = 12;
  const Decoded sn(change.encode());
  for (int i = 0; i < 3; ++i) {
    const rrc_RLC_BearerConfig_t& item = *sn.group->rlc_BearerToAddModList->list.array[i];
    EXPECT_EQ(item.rlc_Config != nullptr, item.logicalChannelIdentity == 4);
    if (item.rlc_Config != nullptr) {
      EXPECT_EQ(*item.rlc_Config->choice.am->ul_AM_RLC.sn_FieldLength, rrc_SN_FieldLengthAM_size12);
    }
  }
}

// After a re-establishment SRB1 has the default configuration; what differs from it is sent.
TEST(RrcChange, Srb1AfterReestablishment) {
  Change change = connected();
  change.occasion = Occasion::AfterReestablishment;
  for (UeL2Config* const l2 : {&change.l2_before, &change.l2_after}) {
    l2->channels[0].rlc.max_retx_threshold = 32;
  }
  const Decoded decoded(change.encode());
  const rrc_RLC_BearerConfig_t& srb1 = *decoded.group->rlc_BearerToAddModList->list.array[0];
  EXPECT_EQ(srb1.logicalChannelIdentity, 1);
  EXPECT_EQ(srb1.reestablishRLC, nullptr);
  ASSERT_NE(srb1.rlc_Config, nullptr);
  EXPECT_EQ(srb1.rlc_Config->choice.am->ul_AM_RLC.sn_FieldLength, nullptr);
  ASSERT_NE(srb1.mac_LogicalChannelConfig, nullptr);
  EXPECT_NE(srb1.mac_LogicalChannelConfig->ul_SpecificParameters->schedulingRequestID, nullptr);
}

TEST(RrcChange, MacTimers) {
  Change change = connected();
  change.l2_after.sched.phr_periodic_ms = 200;
  const Decoded phr(change.encode());
  const rrc_MAC_CellGroupConfig_t& mac = *phr.group->mac_CellGroupConfig;
  EXPECT_NE(mac.phr_Config, nullptr);
  EXPECT_EQ(mac.bsr_Config, nullptr);
  EXPECT_EQ(mac.tag_Config, nullptr);
  EXPECT_EQ(mac.schedulingRequestConfig, nullptr);
  EXPECT_EQ(mac.drx_Config, nullptr);
  EXPECT_EQ(mac.skipUplinkTxDynamic, 0);
}

// Taking SR, CSI and SRS away releases each of them, and what hangs on them changes.
TEST(RrcChange, UlResourcesAreReleased) {
  Change change = connected();
  change.l2_after.sr.enabled = false;
  change.l2_after.csi.enabled = false;
  change.l2_after.srs.enabled = false;
  const Decoded decoded(change.encode());
  const auto& mac = *decoded.group->mac_CellGroupConfig;
  EXPECT_EQ(mac.schedulingRequestConfig->schedulingRequestToAddModList, nullptr);
  EXPECT_EQ(mac.schedulingRequestConfig->schedulingRequestToReleaseList->list.count, 1);
  EXPECT_EQ(decoded.group->rlc_BearerToAddModList->list.count, 3);  // without schedulingRequestID
  const auto& csi = there(there(decoded.cell().csi_MeasConfig).choice.setup);
  EXPECT_EQ(csi.csi_ReportConfigToReleaseList->list.count, 1);
  EXPECT_EQ(csi.nzp_CSI_RS_ResourceToAddModList, nullptr);
  const auto& uplink = decoded.uplink();
  EXPECT_EQ(uplink.srs_Config->present, rrc_SetupRelease_SRS_Config_PR_release);
  EXPECT_EQ(uplink.pucch_Config->choice.setup->schedulingRequestResourceToReleaseList->list.count,
            1);
  const auto& pusch = *uplink.pusch_Config->choice.setup;
  EXPECT_EQ(pusch.txConfig, nullptr);
  EXPECT_EQ(pusch.maxRank, nullptr);         // Cond codebookBased
  EXPECT_EQ(pusch.codebookSubset, nullptr);  // Cond codebookBased

  std::swap(change.l2_before, change.l2_after);
  const Decoded again(change.encode());
  const auto& srs = there(there(again.uplink().srs_Config).choice.setup);
  EXPECT_NE(srs.srs_ResourceSetToAddModList, nullptr);
  EXPECT_NE(srs.srs_ResourceToAddModList, nullptr);
  EXPECT_NE(there(there(again.cell().csi_MeasConfig).choice.setup).csi_ReportConfigToAddModList,
            nullptr);

  // If the UE has lost them already there is nothing to release in PUCCH-Config.
  std::swap(change.l2_before, change.l2_after);
  change.occasion = Occasion::UlResourcesLost;
  const Decoded lost(change.encode());
  EXPECT_EQ(lost.uplink().pucch_Config, nullptr);
}

TEST(RrcChange, PucchResourcesByElement) {
  Change change = connected();
  auto& pucch = change.l2_after.pucch;
  pucch.resources[2].start_rb = 6;
  pucch.resources.erase_unordered(3);  // id 3
  pucch.set0.clear();
  pucch.set0.push_back(1);
  pucch.set0.push_back(2);
  const Decoded decoded(change.encode());
  const rrc_PUCCH_Config_t& config = decoded.pucch();
  ASSERT_EQ(config.resourceToAddModList->list.count, 1);
  EXPECT_EQ(config.resourceToAddModList->list.array[0]->pucch_ResourceId, 2);
  EXPECT_EQ(config.resourceToAddModList->list.array[0]->startingPRB, 6);
  ASSERT_EQ(config.resourceToReleaseList->list.count, 1);
  EXPECT_EQ(*config.resourceToReleaseList->list.array[0], 3);
  ASSERT_EQ(config.resourceSetToAddModList->list.count, 1);
  EXPECT_EQ(config.resourceSetToAddModList->list.array[0]->pucch_ResourceSetId, 0);
  EXPECT_EQ(config.format2, nullptr);
  EXPECT_EQ(config.dl_DataToUL_ACK, nullptr);
  EXPECT_EQ(config.pucch_PowerControl, nullptr);
  EXPECT_EQ(config.schedulingRequestResourceToAddModList, nullptr);

  change.l2_after.pucch.set1.clear();
  const Decoded no_set1(change.encode());
  ASSERT_EQ(no_set1.pucch().resourceSetToReleaseList->list.count, 1);
  EXPECT_EQ(*no_set1.pucch().resourceSetToReleaseList->list.array[0], 1);
}

TEST(RrcChange, SearchSpaceIsChangedInPlace) {
  Change change = connected();
  change.l2_after.pdcch.candidates = {0, 1, 2, 1, 0};
  const Decoded decoded(change.encode());
  const auto& pdcch = there(there(decoded.downlink().pdcch_Config).choice.setup);
  ASSERT_EQ(pdcch.searchSpacesToAddModList->list.count, 1);
  const rrc_SearchSpace_t& space = *pdcch.searchSpacesToAddModList->list.array[0];
  EXPECT_EQ(space.searchSpaceId, 2);
  EXPECT_EQ(space.controlResourceSetId, nullptr);  // Cond SetupOnly
  EXPECT_EQ(decoded.downlink().pdsch_Config, nullptr);
  EXPECT_EQ(decoded.downlink().radioLinkMonitoringConfig, nullptr);
}

// The list of SIB1 holds without one of the UE, so going back to it is a release.
TEST(RrcChange, TimeAllocations) {
  Change change = connected();
  change.l2_after.pdsch.alloc.pop_back();
  change.l2_after.pusch.alloc.pop_back();
  const Decoded own(change.encode());
  const auto& pdsch = there(there(own.downlink().pdsch_Config).choice.setup);
  ASSERT_NE(pdsch.pdsch_TimeDomainAllocationList, nullptr);
  EXPECT_EQ(pdsch.pdsch_TimeDomainAllocationList->present,
            rrc_SetupRelease_PDSCH_TimeDomainResourceAllocationList_PR_setup);
  EXPECT_EQ(pdsch.tci_StatesToAddModList, nullptr);  // the UE has them
  const auto& pusch = there(there(own.uplink().pusch_Config).choice.setup);
  EXPECT_EQ(pusch.pusch_TimeDomainAllocationList->present,
            rrc_SetupRelease_PUSCH_TimeDomainResourceAllocationList_PR_setup);

  std::swap(change.l2_before, change.l2_after);
  const Decoded common(change.encode());
  const auto& pdsch_again = there(there(common.downlink().pdsch_Config).choice.setup);
  EXPECT_EQ(there(pdsch_again.pdsch_TimeDomainAllocationList).present,
            rrc_SetupRelease_PDSCH_TimeDomainResourceAllocationList_PR_release);
  const auto& pusch_again = there(there(common.uplink().pusch_Config).choice.setup);
  EXPECT_EQ(there(pusch_again.pusch_TimeDomainAllocationList).present,
            rrc_SetupRelease_PUSCH_TimeDomainResourceAllocationList_PR_release);
}

TEST(RrcChange, PdcpOfAnExistingDrb) {
  Change change = connected();
  change.drbs_after[0].pdcp.t_reordering_ms = kInf16;
  const Decoded decoded(change.encode());
  EXPECT_EQ(decoded.v1530, nullptr);
  EXPECT_EQ(decoded.ies->radioBearerConfig->securityConfig, nullptr);
  const rrc_DRB_ToAddMod_t& drb = *decoded.ies->radioBearerConfig->drb_ToAddModList->list.array[0];
  EXPECT_EQ(drb.cnAssociation, nullptr);
  EXPECT_EQ(drb.reestablishPDCP, nullptr);
  const rrc_PDCP_Config_t& pdcp = *drb.pdcp_Config;
  EXPECT_EQ(pdcp.t_Reordering, nullptr);               // Need S: infinity
  EXPECT_EQ(pdcp.drb->pdcp_SN_SizeUL, nullptr);        // Cond Setup1
  EXPECT_EQ(pdcp.drb->pdcp_SN_SizeDL, nullptr);        // Cond Setup2
  EXPECT_NE(pdcp.drb->statusReportRequired, nullptr);  // Need R: it would be released
}

// Each parameter of PDCP that may change alone makes a message, with all three in it.
TEST(RrcChange, EachPdcpParameterIsNoticed) {
  struct Case {
    uint16_t discard_ms, t_reordering_ms;
    bool status_report;
    long discard, reordering;
  };
  constexpr long kMs80 = rrc_PDCP_Config__t_Reordering_ms80;
  constexpr long kMs100 = rrc_PDCP_Config__t_Reordering_ms100;
  constexpr long kDiscard150 = rrc_PDCP_Config__drb__discardTimer_ms150;
  constexpr long kDiscard200 = rrc_PDCP_Config__drb__discardTimer_ms200;
  for (const Case& c :
       {Case{200, 80, true, kDiscard200, kMs80}, Case{150, 100, true, kDiscard150, kMs100},
        Case{150, 80, false, kDiscard150, kMs80}}) {
    Change change = connected();
    PdcpConfig& after = change.drbs_after[0].pdcp;
    ASSERT_TRUE(after.discard_ms == 150 && after.t_reordering_ms == 80);
    ASSERT_TRUE(after.status_report_required);
    after.discard_ms = c.discard_ms;
    after.t_reordering_ms = c.t_reordering_ms;
    after.status_report_required = c.status_report;
    const Decoded decoded(change.encode());
    ASSERT_NE(decoded.ies->radioBearerConfig, nullptr);
    const auto& drbs = there(decoded.ies->radioBearerConfig->drb_ToAddModList);
    ASSERT_EQ(drbs.list.count, 1);
    const rrc_PDCP_Config_t& pdcp = there(drbs.list.array[0]->pdcp_Config);
    EXPECT_EQ(there(there(pdcp.drb).discardTimer), c.discard);
    EXPECT_EQ(there(pdcp.t_Reordering), c.reordering);
    EXPECT_EQ(there(pdcp.drb).statusReportRequired != nullptr, c.status_report);
  }
}

// A key refresh changes the ROHC profiles too, which is forbidden without it.
TEST(RrcChange, RohcChangesOnlyWithPdcpReestablishment) {
  Change change = connected();
  for (UeL2Config* const l2 : {&change.l2_before, &change.l2_after}) {
    l2->channels.push_back(voice_channel(3));
  }
  change.drbs_before.push_back(voice_drb(3, 2, 2));
  change.drbs_after.push_back(voice_drb(3, 2, 2));
  EXPECT_EQ(Decoded(change.encode()).ies->radioBearerConfig, nullptr);
  change.drbs_after[1].pdcp.rohc_max_cid = 15;
  expect_refused(change.encode(), "pdcp.rohc");
  change.occasion = Occasion::AfterReestablishment;
  const Decoded decoded(change.encode());
  const rrc_DRB_ToAddMod_t& drb = *decoded.ies->radioBearerConfig->drb_ToAddModList->list.array[1];
  EXPECT_NE(drb.reestablishPDCP, nullptr);
  EXPECT_EQ(there(drb.pdcp_Config->drb->headerCompression.choice.rohc->maxCID), 15);
}

TEST(RrcChange, LastSessionButOne) {
  Change change = connected();
  change.l2_before.channels.push_back(data_channel(2));
  change.drbs_before.push_back(data_drb(2, 2, 1U << 5, true));
  const Decoded decoded(change.encode());
  const auto& bearers = *decoded.ies->radioBearerConfig;
  EXPECT_EQ(bearers.drb_ToAddModList, nullptr);
  EXPECT_EQ(bearers.srb_ToAddModList, nullptr);
  EXPECT_EQ(bearers.securityConfig, nullptr);
  ASSERT_EQ(bearers.drb_ToReleaseList->list.count, 1);
  EXPECT_EQ(*bearers.drb_ToReleaseList->list.array[0], 2);
  ASSERT_EQ(decoded.group->rlc_BearerToReleaseList->list.count, 1);
  EXPECT_EQ(*decoded.group->rlc_BearerToReleaseList->list.array[0], 5);
}

// --- What the standard forbids or RRC cannot say ----------------------------------------------

TEST(RrcChange, RefusedBearers) {
  const auto refused = [](const std::string& field, auto change) {
    Change changed = connected();
    change(changed);
    expect_refused(changed.encode(), field);
  };
  refused("rlc.sn_bits", [](Change& c) { c.l2_after.channels[2].rlc.sn_bits = 12; });
  refused("rlc.mode", [](Change& c) {
    c.l2_after.channels[2].rlc = voice_channel(1).rlc;
    c.drbs_after[0].pdcp.rlc_am = false;
    c.drbs_after[0].pdcp.status_report_required = false;
  });
  refused("rlc.t_reassembly_ms",
          [](Change& c) { c.l2_after.channels[2].rlc.t_reassembly_ms = 36; });
  refused("rlc.poll_byte", [](Change& c) { c.l2_after.channels[2].rlc.poll_byte = 512'000; });
  refused("channel.pbr_kbyte_s", [](Change& c) { c.l2_after.channels[1].pbr_kbyte_s = 8; });
  refused("channel.pbr_kbyte_s", [](Change& c) { c.l2_after.channels[2].pbr_kbyte_s = 9; });
  refused("channels", [](Change& c) {  // SRB2 goes, the DRB stays
    c.l2_after.channels.erase_unordered(1);
  });
  refused("channels", [](Change& c) {  // the last DRB goes, SRB2 stays
    c.l2_after.channels.pop_back();
    c.drbs_after.clear();
  });
  refused("channels", [](Change& c) { c.l2_after.channels.push_back(srb(2)); });
  refused("drbs", [](Change& c) { c.l2_after.channels.push_back(data_channel(1)); });
  refused("drbs", [](Change& c) { c.drbs_after.push_back(data_drb(2, 1, 1U << 5, false)); });
  refused("drbs", [](Change& c) { c.l2_after.channels.push_back(data_channel(2)); });
  refused("drbs", [](Change& c) { c.drbs_after[0].pdcp.rlc_am = false; });
  refused("drbs", [](Change& c) { c.drbs_after[0].session = 2; });
  refused("drbs", [](Change& c) { c.drbs_after[0].integrity = true; });
  refused("drbs", [](Change& c) { c.drbs_after[0].pdcp.sn_bits = 12; });
  refused("drbs", [](Change& c) {
    c.drbs_after[0].sdap.dl_header = c.drbs_after[0].pdcp.sdap_dl_header = true;
  });
  refused("sdap", [](Change& c) { c.drbs_after[0].sdap.dl_header = true; });
  refused("sdap.ul_header", [](Change& c) {
    c.drbs_after[0].sdap.ul_header = c.drbs_after[0].pdcp.sdap_ul_header = false;
  });
  refused("sdap.qfi_mask", [](Change& c) { c.drbs_after[0].sdap.qfi_mask = 0; });
  refused("pdcp.discard_ms", [](Change& c) { c.drbs_after[0].pdcp.discard_ms = 151; });
  refused("sched.bsr_retx_ms", [](Change& c) { c.l2_after.sched.bsr_retx_ms = 81; });
}

TEST(RrcChange, RefusedSecondDrbOfASession) {
  const auto refused = [](const std::string& field, auto change) {
    Change changed = connected();
    changed.l2_after.channels.push_back(data_channel(2));
    changed.drbs_after.push_back(data_drb(2, 1, 1U << 5, false));
    ASSERT_TRUE(changed.encode());
    change(changed.drbs_after[1]);
    expect_refused(changed.encode(), field);
  };
  refused("drbs", [](DrbConfig& drb) { drb.cipher = false; });
  refused("sdap", [](DrbConfig& drb) { drb.sdap.default_drb = true; });
  refused("sdap", [](DrbConfig& drb) { drb.sdap.qfi_mask = 1U << 9; });
  refused("sdap.qfi_mask", [](DrbConfig& drb) {
    drb.sdap.ul_header = drb.pdcp.sdap_ul_header = false;
    drb.sdap.qfi_mask = 3;
  });
}

TEST(RrcChange, RefusedStatusReportOfUm) {
  Change change = connected();
  change.l2_after.channels.push_back(voice_channel(3));
  change.drbs_after.push_back(voice_drb(3, 2, 2));
  change.drbs_after[1].pdcp.status_report_required = true;
  expect_refused(change.encode(), "pdcp.status_report_required");
}

TEST(RrcChange, RefusedCell) {
  const auto refused = [](const std::string& field, auto change) {
    Change changed = connected();
    change(changed.l2_after);
    expect_refused(changed.encode(), field);
  };
  refused("pdcch", [](UeL2Config& ue) { ue.pdcch.coreset_id = 2; });
  refused("pdcch", [](UeL2Config& ue) { ue.pdcch.search_space_id = 1; });
  refused("pdcch.candidates", [](UeL2Config& ue) { ue.pdcch.candidates[1] = 7; });
  refused("pdcch.coreset_rb_bitmap",
          [](UeL2Config& ue) { ue.pdcch.coreset_rb_bitmap = uint64_t{1} << 45; });
  refused("pdsch.dmrs", [](UeL2Config& ue) { ue.pdsch.dmrs_type = 3; });
  refused("pusch.dmrs", [](UeL2Config& ue) { ue.pusch.dmrs_additional_pos = 4; });
  refused("pusch.alpha_x10", [](UeL2Config& ue) { ue.pusch.alpha_x10 = 3; });
  refused("harq.dl_processes", [](UeL2Config& ue) { ue.harq.dl_processes = 14; });
  refused("pucch.resources", [](UeL2Config& ue) { ue.pucch.resources[1].format = 1; });
  refused("pucch.set0", [](UeL2Config& ue) { ue.pucch.set0.push_back(4); });
  refused("pucch.f2_max_code_rate_x100",
          [](UeL2Config& ue) { ue.pucch.f2_max_code_rate_x100 = 30; });
  refused("sr.period_slots", [](UeL2Config& ue) { ue.sr.period_slots = 12; });
  refused("sr.period_slots", [](UeL2Config& ue) { ue.sr.offset_slots = 10; });
  refused("sr.pucch_resource", [](UeL2Config& ue) { ue.sr.pucch_resource = 4; });
  refused("csi.period_slots", [](UeL2Config& ue) { ue.csi.offset_slots = 40; });
  refused("srs.p0_dbm", [](UeL2Config& ue) { ue.srs.p0_dbm = -97; });
  refused("srs.symbol", [](UeL2Config& ue) { ue.srs.symbol = 7; });
  refused("srs.comb", [](UeL2Config& ue) { ue.srs.comb = 8; });
  refused("P0-PUSCH-AlphaSet", [](UeL2Config& ue) { ue.pusch.p0_ue_db = 16; });
}

TEST(RrcChange, RefusedOccasions) {
  Change change = connected();
  change.occasion = Occasion::KeyRefresh;
  expect_refused(change.encode(), "refresh");
  change.refresh = {
      .c_rnti = 0xF000, .t304_ms = 1000, .key_set_change = false, .next_hop_chaining_count = 0};
  EXPECT_TRUE(change.encode());
  change.nas.push_back({1});  // Cond nonHO
  expect_refused(change.encode(), "nas");
  change.nas.clear();
  change.refresh->t304_ms = 300;
  expect_refused(change.encode(), "refresh.t304_ms");
  change.occasion = Occasion::Regular;
  change.refresh->t304_ms = 1000;
  expect_refused(change.encode(), "refresh");
}

TEST(RrcChange, RefusedSetup) {
  const CellConfig cell = make_test_cell(20);
  UeL2Config ue = make_test_ue(cell);
  ue.channels.push_back(srb(2));
  expect_refused(encode_setup(0, cell, ue), "channels");

  // A CQI report needs both CSI-RS of the cell.
  ue = make_test_ue(cell);
  CellConfig no_interference = cell;
  no_interference.phy.periodic_csi_rs.pop_back();
  expect_refused(encode_setup(0, no_interference, ue), "csi");
  CellConfig bare = cell;
  bare.phy.periodic_csi_rs.clear();
  bare.trs_count = 0;
  expect_refused(encode_setup(0, bare, ue), "csi");
  ue.csi.enabled = false;
  EXPECT_TRUE(encode_setup(0, bare, ue));
  EXPECT_TRUE(encode_setup(0, no_interference, ue));
}

}  // namespace
}  // namespace gstack::ran::rrc::test
