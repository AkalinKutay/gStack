#include "ran/rrc/codec/broadcast.h"

#include <rrc_BCCH-BCH-Message.h>
#include <rrc_BCCH-DL-SCH-Message.h>
#include <rrc_BWP-UplinkCommon.h>
#include <rrc_DownlinkConfigCommonSIB.h>
#include <rrc_MIB.h>
#include <rrc_MultiFrequencyBandListNR-SIB.h>
#include <rrc_NR-MultiBandInfo.h>
#include <rrc_PCCH-Message.h>
#include <rrc_PDCCH-ConfigCommon.h>
#include <rrc_PDSCH-ConfigCommon.h>
#include <rrc_PDSCH-TimeDomainResourceAllocationList.h>
#include <rrc_PLMN-IdentityInfo.h>
#include <rrc_PUCCH-ConfigCommon.h>
#include <rrc_PUSCH-ConfigCommon.h>
#include <rrc_PUSCH-TimeDomainResourceAllocationList.h>
#include <rrc_Paging.h>
#include <rrc_PagingRecord.h>
#include <rrc_PagingRecordList.h>
#include <rrc_RACH-ConfigCommon.h>
#include <rrc_SCS-SpecificCarrier.h>
#include <rrc_SI-SchedulingInfo.h>
#include <rrc_SIB-TypeInfo.h>
#include <rrc_SIB1.h>
#include <rrc_SIB2.h>
#include <rrc_SSB-MTC.h>
#include <rrc_SSB-ToMeasure.h>
#include <rrc_SchedulingInfo.h>
#include <rrc_SearchSpace.h>
#include <rrc_ServingCellConfigCommonSIB.h>
#include <rrc_SetupRelease.h>
#include <rrc_SystemInformation-IEs.h>
#include <rrc_SystemInformation.h>
#include <rrc_TDD-UL-DL-ConfigCommon.h>
#include <rrc_UE-TimersAndConstants.h>
#include <rrc_UplinkConfigCommonSIB.h>

#include <array>
#include <string_view>

#include "ran/rrc/codec/bwp.h"
#include "ran/rrc/codec/fields.h"
#include "ran/rrc/codec/tables.h"

namespace gstack::ran::rrc {
namespace {

using asn1::append;
using asn1::choose;
using asn1::emplace;

constexpr std::array<uint32_t, 8> kSetupTimerMs{100, 200, 300, 400, 600, 1000, 1500, 2000};
constexpr std::array<uint32_t, 7> kT310Ms{0, 50, 100, 200, 500, 1000, 2000};
constexpr std::array<uint32_t, 8> kN310{1, 2, 3, 4, 6, 8, 10, 20};
constexpr std::array<uint32_t, 7> kT311Ms{1000, 3000, 5000, 10000, 15000, 20000, 30000};
constexpr std::array<uint32_t, 8> kN311{1, 2, 3, 4, 5, 6, 8, 10};
constexpr std::array<uint32_t, 4> kPagingCycleFrames{32, 64, 128, 256};
constexpr std::array<uint32_t, 4> kModificationCoeff{2, 4, 8, 16};
constexpr std::array<uint32_t, 4> kMsg1Fdm{1, 2, 4, 8};
constexpr std::array<uint32_t, 11> kPreambleTransMax{3, 4, 5, 6, 7, 8, 10, 20, 50, 100, 200};
constexpr std::array<uint32_t, 4> kPowerRampingDb{0, 2, 4, 6};
constexpr std::array<uint32_t, 8> kRaResponseWindow{1, 2, 4, 8, 10, 20, 40, 80};
constexpr std::array<uint32_t, 8> kContentionResolutionMs{8, 16, 24, 32, 40, 48, 56, 64};
constexpr std::array<uint32_t, 6> kSsbPeriodMs{5, 10, 20, 40, 80, 160};
constexpr std::array<uint32_t, 3> kNTaOffsetTc{0, 25600, 39936};
// dl-UL-TransmissionPeriodicity in slots of 0.5 ms; 0.625 and 1.25 ms are no whole number of them
constexpr std::array<uint32_t, 8> kTddPeriodSlots{1, kUnused, 2, kUnused, 4, 5, 10, 20};
constexpr std::array<uint32_t, 7> kSiPeriodFrames{8, 16, 32, 64, 128, 256, 512};
constexpr std::array<uint32_t, 9> kSiWindowSlots{5, 10, 20, 40, 80, 160, 320, 640, 1280};

void set_carrier(rrc_SCS_SpecificCarrier_t& carrier, const phy::ConfigRequest& phy) {
  carrier.offsetToCarrier = phy.offset_to_carrier;
  carrier.subcarrierSpacing = rrc_SubcarrierSpacing_kHz30;
  carrier.carrierBandwidth = phy.carrier_n_rb;
}
void set_bwp(rrc_BWP_t& bwp, const phy::ConfigRequest& phy) {
  bwp.locationAndBandwidth = location_and_bandwidth(0, phy.carrier_n_rb);
  bwp.subcarrierSpacing = rrc_SubcarrierSpacing_kHz30;
}

// Received powers that TS 38.331 V17.18.0 6.3.2 allows in steps of 2 dB only.
long even_dbm(std::string_view field, int16_t value, Faults& faults) {
  if (value % 2 != 0) faults.report(field, "not a multiple of 2 dB");
  return value;
}

void set_downlink(rrc_DownlinkConfigCommonSIB_t& downlink, const CellConfig& cell,
                  const SiConfig& si, Faults& faults) {
  set(append(downlink.frequencyInfoDL.frequencyBandList).freqBandIndicatorNR, cell.band);
  downlink.frequencyInfoDL.offsetToPointA = cell.phy.ssb.offset_to_point_a;
  set_carrier(append(downlink.frequencyInfoDL.scs_SpecificCarrierList), cell.phy);

  auto& bwp = downlink.initialDownlinkBWP;
  set_bwp(bwp.genericParameters, cell.phy);
  auto& pdcch = setup(bwp.pdcch_ConfigCommon);
  // controlResourceSetZero and searchSpaceZero are absent in system information (Cond
  // InitialBWP-Only): the UE has them from the MIB.
  set_common_search_space(append(emplace(pdcch.commonSearchSpaceList)), kRaSearchSpace, cell,
                          faults);
  set(pdcch.searchSpaceSIB1, 0);
  if (si.sib2) set(pdcch.searchSpaceOtherSystemInformation, kRaSearchSpace);
  set(pdcch.pagingSearchSpace, 0);
  set(pdcch.ra_SearchSpace, kRaSearchSpace);
  auto& pdsch = setup(bwp.pdsch_ConfigCommon);
  set_time_allocs("pdsch_alloc", emplace(pdsch.pdsch_TimeDomainAllocationList),
                  &rrc_PDSCH_TimeDomainResourceAllocation_t::k0,
                  {cell.pdsch_alloc.data(), cell.pdsch_alloc.size()}, faults);

  const uint32_t cycle = cell.default_paging_cycle_frames;
  if (cycle == 0 || cell.si_modification_period_frames % cycle != 0) {
    faults.report("si_modification_period_frames", "not a multiple of the paging cycle");
    return;
  }
  downlink.bcch_Config.modificationPeriodCoeff =
      enumerated("si_modification_period_frames / default_paging_cycle_frames", kModificationCoeff,
                 cell.si_modification_period_frames / cycle, faults);
  auto& pcch = downlink.pcch_Config;
  pcch.defaultPagingCycle =
      enumerated("default_paging_cycle_frames", kPagingCycleFrames, cycle, faults);
  // N = T / 2, PF_offset 0, Ns 1: paging frames are the even ones, where searchSpaceZero is
  // (ran-protocols.md 2.5); paging_frames() of rrc/cell computes with these values.
  choose(pcch.nAndPagingFrameOffset, rrc_PCCH_Config__nAndPagingFrameOffset_PR_halfT,
         pcch.nAndPagingFrameOffset.choice.halfT) = 0;
  pcch.ns = rrc_PCCH_Config__ns_one;
}

void set_rach(rrc_RACH_ConfigCommon_t& rach, const CellConfig& cell, Faults& faults) {
  const phy::PrachConfig& prach = cell.phy.prach;
  auto& generic = rach.rach_ConfigGeneric;
  generic.prach_ConfigurationIndex = prach.config_index;
  generic.msg1_FDM = enumerated("prach.n_fdm", kMsg1Fdm, prach.n_fdm, faults);
  // From the first RB of the UL BWP, which is the carrier.
  generic.msg1_FrequencyStart = prach.freq_start_crb - cell.phy.offset_to_carrier;
  generic.zeroCorrelationZoneConfig = prach.zcz_config;
  generic.preambleReceivedTargetPower =
      even_dbm("preamble_target_power_dbm", cell.preamble_target_power_dbm, faults);
  generic.preambleTransMax =
      enumerated("preamble_trans_max", kPreambleTransMax, cell.preamble_trans_max, faults);
  generic.powerRampingStep =
      enumerated("power_ramping_db", kPowerRampingDb, cell.power_ramping_db, faults);
  generic.ra_ResponseWindow = enumerated("ra_response_window_slots", kRaResponseWindow,
                                         cell.ra_response_window_slots, faults);
  // The limit is in the description of ra-ResponseWindow.
  if (cell.ra_response_window_slots > 20) {
    faults.report("ra_response_window_slots", "longer than 10 ms");
  }
  // One SSB: every preamble of every occasion is for contention based access.
  auto& per_ssb = emplace(rach.ssb_perRACH_OccasionAndCB_PreamblesPerSSB);
  choose(per_ssb, rrc_RACH_ConfigCommon__ssb_perRACH_OccasionAndCB_PreamblesPerSSB_PR_one,
         per_ssb.choice.one) =
      rrc_RACH_ConfigCommon__ssb_perRACH_OccasionAndCB_PreamblesPerSSB__one_n64;
  rach.ra_ContentionResolutionTimer =
      enumerated("ra_contention_resolution_ms", kContentionResolutionMs,
                 cell.ra_contention_resolution_ms, faults);
  choose(rach.prach_RootSequenceIndex, rrc_RACH_ConfigCommon__prach_RootSequenceIndex_PR_l139,
         rach.prach_RootSequenceIndex.choice.l139) = prach.root_sequence_index;
  set(rach.msg1_SubcarrierSpacing, rrc_SubcarrierSpacing_kHz30);  // mandatory with l139
  rach.restrictedSetConfig = prach.restricted_set;
}

void set_uplink(rrc_UplinkConfigCommonSIB_t& uplink, const CellConfig& cell, Faults& faults) {
  // Band and Point A are absent: in TDD they are those of the DL.
  set_carrier(append(uplink.frequencyInfoUL.scs_SpecificCarrierList), cell.phy);
  auto& bwp = emplace(uplink.initialUplinkBWP);
  set_bwp(bwp.genericParameters, cell.phy);
  set_rach(setup(bwp.rach_ConfigCommon), cell, faults);
  auto& pusch = setup(bwp.pusch_ConfigCommon);
  set_time_allocs("pusch_alloc", emplace(pusch.pusch_TimeDomainAllocationList),
                  &rrc_PUSCH_TimeDomainResourceAllocation_t::k2,
                  {cell.pusch_alloc.data(), cell.pusch_alloc.size()}, faults);
  set(pusch.p0_NominalWithGrant,
      even_dbm("p0_nominal_pusch_dbm", cell.p0_nominal_pusch_dbm, faults));
  auto& pucch = setup(bwp.pucch_ConfigCommon);
  set(pucch.pucch_ResourceCommon, cell.pucch_resource_common);
  pucch.pucch_GroupHopping = rrc_PUCCH_ConfigCommon__pucch_GroupHopping_neither;
  set(pucch.p0_nominal, even_dbm("p0_nominal_pucch_dbm", cell.p0_nominal_pucch_dbm, faults));
  uplink.timeAlignmentTimerCommon =
      enumerated("time_alignment_ms", kTimeAlignmentMs, cell.time_alignment_ms, faults);
}

void set_serving_cell(rrc_ServingCellConfigCommonSIB_t& common, const CellConfig& cell,
                      const SiConfig& si, Faults& faults) {
  const phy::ConfigRequest& phy = cell.phy;
  set_downlink(emplace(common.downlinkConfigCommon), cell, si, faults);
  set_uplink(emplace(common.uplinkConfigCommon), cell, faults);
  set(common.n_TimingAdvanceOffset,
      enumerated("n_ta_offset_tc", kNTaOffsetTc, phy.n_ta_offset_tc, faults));
  set_bits(common.ssb_PositionsInBurst.inOneGroup, phy.ssb.position_bitmap, 8);
  common.ssb_PeriodicityServingCell =
      enumerated("ssb.period_ms", kSsbPeriodMs, phy.ssb.period_ms, faults);
  auto& tdd = emplace(common.tdd_UL_DL_ConfigurationCommon);
  tdd.referenceSubcarrierSpacing = rrc_SubcarrierSpacing_kHz30;
  tdd.pattern1.dl_UL_TransmissionPeriodicity =
      enumerated("tdd.period_slots", kTddPeriodSlots, phy.tdd.period_slots, faults);
  tdd.pattern1.nrofDownlinkSlots = phy.tdd.dl_slots;
  tdd.pattern1.nrofDownlinkSymbols = phy.tdd.dl_symbols;
  tdd.pattern1.nrofUplinkSlots = phy.tdd.ul_slots;
  tdd.pattern1.nrofUplinkSymbols = phy.tdd.ul_symbols;
  common.ss_PBCH_BlockPower = cell.ss_pbch_block_power_dbm;
}

void set_timers(rrc_UE_TimersAndConstants_t& out, const RrcTimers& timers, Faults& faults) {
  out.t300 = enumerated("t300_ms", kSetupTimerMs, timers.t300_ms, faults);
  out.t301 = enumerated("t301_ms", kSetupTimerMs, timers.t301_ms, faults);
  out.t310 = enumerated("t310_ms", kT310Ms, timers.t310_ms, faults);
  out.n310 = enumerated("n310", kN310, timers.n310, faults);
  out.t311 = enumerated("t311_ms", kT311Ms, timers.t311_ms, faults);
  out.n311 = enumerated("n311", kN311, timers.n311, faults);
  out.t319 = enumerated("t319_ms", kSetupTimerMs, timers.t319_ms, faults);
}

long q_rx_lev_min(const CellConfig& cell, Faults& faults) {  // in 2 dBm
  return even_dbm("q_rx_lev_min_dbm", cell.q_rx_lev_min_dbm, faults) / 2;
}

void set_sib1(rrc_SIB1_t& sib1, const CellConfig& cell, const SiConfig& si, Faults& faults) {
  emplace(sib1.cellSelectionInfo).q_RxLevMin = q_rx_lev_min(cell, faults);

  auto& access = append(sib1.cellAccessRelatedInfo.plmn_IdentityInfoList);
  set_plmn(append(access.plmn_IdentityList), cell.plmn);
  set_bits(emplace(access.trackingAreaCode), cell.tac & 0xFFFFFF, 24);
  set_bits(access.cellIdentity, cell.nr_cell_identity & 0xFFFFFFFFF, 36);
  access.cellReservedForOperatorUse = rrc_PLMN_IdentityInfo__cellReservedForOperatorUse_notReserved;

  if (si.sib2) {
    auto& scheduling = emplace(sib1.si_SchedulingInfo);
    auto& message = append(scheduling.schedulingInfoList);
    message.si_BroadcastStatus = rrc_SchedulingInfo__si_BroadcastStatus_broadcasting;
    message.si_Periodicity =
        enumerated("sib2.period_frames", kSiPeriodFrames, si.period_frames, faults);
    auto& sib = append(message.sib_MappingInfo);
    sib.type = rrc_SIB_TypeInfo__type_sibType2;
    set(sib.valueTag, 0);  // the contents never change while the cell is up
    scheduling.si_WindowLength =
        enumerated("sib2.window_slots", kSiWindowSlots, si.window_slots, faults);
    if (si.window_slots > uint32_t{si.period_frames} * kSlotsPerFrame) {
      faults.report("sib2.window_slots", "longer than the period");
    }
  }
  set_serving_cell(emplace(sib1.servingCellConfigCommon), cell, si, faults);
  if (cell.ims_emergency_support) {
    set(sib1.ims_EmergencySupport, rrc_SIB1__ims_EmergencySupport_true);
  }
  set_timers(emplace(sib1.ue_TimersAndConstants), cell.timers, faults);
}

}  // namespace

Result<uint32_t> encode_mib(const CellConfig& cell) {
  const auto message = asn1::make<rrc_BCCH_BCH_Message_t>();
  auto& mib =
      choose(message->message, rrc_BCCH_BCH_MessageType_PR_mib, message->message.choice.mib);
  set_bits(mib.systemFrameNumber, 0, 6);
  mib.subCarrierSpacingCommon = rrc_MIB__subCarrierSpacingCommon_scs30or120;
  mib.ssb_SubcarrierOffset = cell.phy.ssb.k_ssb & 0xF;  // L1 sends the fifth bit in the PBCH
  mib.dmrs_TypeA_Position = cell.phy.dmrs_type_a_position == 3 ? rrc_MIB__dmrs_TypeA_Position_pos3
                                                               : rrc_MIB__dmrs_TypeA_Position_pos2;
  mib.pdcch_ConfigSIB1.controlResourceSetZero = cell.coreset0_index;
  mib.pdcch_ConfigSIB1.searchSpaceZero = cell.search_space_zero;
  mib.cellBarred = rrc_MIB__cellBarred_notBarred;
  mib.intraFreqReselection = rrc_MIB__intraFreqReselection_allowed;
  set_bits(mib.spare, 0, 1);
  const Result<Bytes> octets = to_octets(*message);
  if (!octets) return octets.error();
  GSTACK_ASSERT(octets.value().size() == 3);
  const Bytes& mib_octets = octets.value();
  return uint32_t{mib_octets[0]} << 16 | uint32_t{mib_octets[1]} << 8 | mib_octets[2];
}

Result<Bytes> encode_sib1(const CellConfig& cell, const SiConfig& si) {
  const auto message = asn1::make<rrc_BCCH_DL_SCH_Message_t>();
  auto& c1 =
      choose(message->message, rrc_BCCH_DL_SCH_MessageType_PR_c1, message->message.choice.c1);
  Faults faults;
  set_sib1(choose(c1, rrc_BCCH_DL_SCH_MessageType__c1_PR_systemInformationBlockType1,
                  c1.choice.systemInformationBlockType1),
           cell, si, faults);
  return to_octets(*message, faults, kMaxSiOctets);
}

// SIB2 of a network with one cell: no neighbour is worth a measurement while the cell can be heard.
Result<Bytes> encode_si(const CellConfig& cell) {
  const auto message = asn1::make<rrc_BCCH_DL_SCH_Message_t>();
  auto& c1 =
      choose(message->message, rrc_BCCH_DL_SCH_MessageType_PR_c1, message->message.choice.c1);
  auto& information =
      choose(c1, rrc_BCCH_DL_SCH_MessageType__c1_PR_systemInformation, c1.choice.systemInformation);
  auto& contents = choose(information.criticalExtensions,
                          rrc_SystemInformation__criticalExtensions_PR_systemInformation,
                          information.criticalExtensions.choice.systemInformation);
  auto& item = append(contents.sib_TypeAndInfo);
  auto& sib2 = choose(item, static_cast<decltype(item.present)>(1), item.choice.sib2);
  Faults faults;
  sib2.cellReselectionInfoCommon.q_Hyst = rrc_SIB2__cellReselectionInfoCommon__q_Hyst_dB4;
  auto& serving = sib2.cellReselectionServingFreqInfo;
  set(serving.s_NonIntraSearchP, 0);
  serving.threshServingLowP = 0;
  serving.cellReselectionPriority = 7;  // the highest
  auto& intra = sib2.intraFreqCellReselectionInfo;
  intra.q_RxLevMin = q_rx_lev_min(cell, faults);
  intra.s_IntraSearchP = 0;
  intra.t_ReselectionNR = 1;  // s
  // Without it the UE looks for an SSB every 5 ms.
  auto& smtc = emplace(intra.smtc);
  constexpr std::array<uint32_t, 6> kSmtcPeriodMs{5, 10, 20, 40, 80, 160};
  set_period("ssb.period_ms", smtc.periodicityAndOffset, kSmtcPeriodMs, cell.phy.ssb.period_ms,
             5U * cell.phy.ssb.half_frame, faults);
  smtc.duration = rrc_SSB_MTC__duration_sf5;
  auto& ssbs = emplace(intra.ssb_ToMeasure);
  set_bits(choose(ssbs, rrc_SSB_ToMeasure_PR_mediumBitmap, ssbs.choice.mediumBitmap),
           cell.phy.ssb.position_bitmap, 8);
  intra.deriveSSB_IndexFromCell = 1;
  return to_octets(*message, faults, kMaxSiOctets);
}

Result<Bytes> encode_paging(std::span<const FiveGSTmsi> ues) {
  if (ues.empty() || ues.size() > kMaxPagingRecords) {
    return Error{Errc::invalid_argument, "paging: 1 to 32 records"};
  }
  const auto message = asn1::make<rrc_PCCH_Message_t>();
  auto& c1 = choose(message->message, rrc_PCCH_MessageType_PR_c1, message->message.choice.c1);
  auto& paging = choose(c1, rrc_PCCH_MessageType__c1_PR_paging, c1.choice.paging);
  auto& records = emplace(paging.pagingRecordList);
  for (const FiveGSTmsi& ue : ues) {
    auto& identity = append(records).ue_Identity;
    set_bits(choose(identity, rrc_PagingUE_Identity_PR_ng_5G_S_TMSI, identity.choice.ng_5G_S_TMSI),
             s_tmsi_bits(ue), 48);
  }
  return to_octets(*message);
}

}  // namespace gstack::ran::rrc
