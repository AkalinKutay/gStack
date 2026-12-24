#include "ran/rrc/codec/cell_group.h"

#include <rrc_BSR-Config.h>
#include <rrc_BWP-DownlinkDedicated.h>
#include <rrc_BWP-UplinkDedicated.h>
#include <rrc_BetaOffsets.h>
#include <rrc_CSI-IM-Resource.h>
#include <rrc_CSI-IM-ResourceSet.h>
#include <rrc_CSI-MeasConfig.h>
#include <rrc_CSI-ReportConfig.h>
#include <rrc_CSI-ResourceConfig.h>
#include <rrc_CSI-ResourcePeriodicityAndOffset.h>
#include <rrc_ControlResourceSet.h>
#include <rrc_DMRS-DownlinkConfig.h>
#include <rrc_DMRS-UplinkConfig.h>
#include <rrc_DRX-Config.h>
#include <rrc_LogicalChannelConfig.h>
#include <rrc_MAC-CellGroupConfig.h>
#include <rrc_NZP-CSI-RS-Resource.h>
#include <rrc_NZP-CSI-RS-ResourceSet.h>
#include <rrc_P0-PUCCH.h>
#include <rrc_P0-PUSCH-AlphaSet.h>
#include <rrc_PDCCH-Config.h>
#include <rrc_PDSCH-Config.h>
#include <rrc_PDSCH-ServingCellConfig.h>
#include <rrc_PDSCH-TimeDomainResourceAllocationList.h>
#include <rrc_PHR-Config.h>
#include <rrc_PUCCH-CSI-Resource.h>
#include <rrc_PUCCH-Config.h>
#include <rrc_PUCCH-FormatConfig.h>
#include <rrc_PUCCH-PowerControl.h>
#include <rrc_PUCCH-Resource.h>
#include <rrc_PUCCH-ResourceSet.h>
#include <rrc_PUCCH-format0.h>
#include <rrc_PUCCH-format2.h>
#include <rrc_PUSCH-Config.h>
#include <rrc_PUSCH-PowerControl.h>
#include <rrc_PUSCH-TimeDomainResourceAllocationList.h>
#include <rrc_PhysicalCellGroupConfig.h>
#include <rrc_RLC-BearerConfig.h>
#include <rrc_RLC-Config.h>
#include <rrc_RadioLinkMonitoringConfig.h>
#include <rrc_RadioLinkMonitoringRS.h>
#include <rrc_ReconfigurationWithSync.h>
#include <rrc_SRS-Config.h>
#include <rrc_SRS-Resource.h>
#include <rrc_SRS-ResourceSet.h>
#include <rrc_SchedulingRequestConfig.h>
#include <rrc_SchedulingRequestResourceConfig.h>
#include <rrc_SchedulingRequestToAddMod.h>
#include <rrc_ServingCellConfig.h>
#include <rrc_SetupRelease.h>
#include <rrc_SpCellConfig.h>
#include <rrc_TAG-Config.h>
#include <rrc_TAG.h>
#include <rrc_TCI-State.h>
#include <rrc_UCI-OnPUSCH.h>
#include <rrc_UplinkConfig.h>
#include <rrc_ZP-CSI-RS-Resource.h>
#include <rrc_ZP-CSI-RS-ResourceSet.h>

#include <algorithm>
#include <array>
#include <span>
#include <string_view>
#include <utility>

#include "ran/rrc/codec/bwp.h"
#include "ran/rrc/codec/tables.h"

// Conditions ("Cond") and need codes are those of the ASN.1 comments in TS 38.331 V17.18.0 6.3.2.
// What follows from them for a difference:
//   Need M, N  absent: no change. Sent if new or changed.
//   Need R, S  absent: released or the default. Sent whenever the structure around it is sent.
// So a structure is compared and sent as a whole, down to the lists with ToAddMod and ToRelease.
//
// The parameters that UeL2Config does not have are the constants of ran/mac/dci/dci_sizes.h.
namespace gstack::ran::rrc {
namespace {

using asn1::append;
using asn1::choose;
using asn1::emplace;
using Occasion = Reconfiguration::Occasion;

constexpr long kInitialBwp = 0;
constexpr long kSchedulingRequest = 0;
constexpr long kSrResource = 1;  // 1-8
constexpr long kTag = 0;
constexpr long kReport = 0;
constexpr long kSrsSet = 0, kSrsResource = 0;
constexpr long kZpResource = 0, kPeriodicZpSet = 0;
constexpr long kCsiImResource = 0, kCsiImSet = 0;
// Resources 0 ... trs_count - 1 are the TRS, trs_count is the one for CQI.
constexpr long kCqiSet = 0, kTrsSet = 1;
constexpr long kCqiResources = 0, kCsiImResources = 1, kTrsResources = 2;
// TCI states: the SSB for the TRS, the TRS for everything else (TS 38.214 V17.16.0 5.1.5)
constexpr long kTciSsb = 0, kTciTrs = 1;

// Whether the UE needs an element of `next`: it has none, or `fill` gives another encoding.
template <class T, class Fill>
bool differs(const UeL2Config* held, const UeL2Config& next, Fill fill) {
  if (held == nullptr) return true;
  const auto encode = [&](const UeL2Config& config) {
    const auto element = asn1::make<T>();
    Faults faults;
    fill(*element, config, faults);
    return to_octets(*element, faults);
  };
  const Result<Bytes> before = encode(*held);
  const Result<Bytes> after = encode(next);
  // An element that cannot be encoded counts as new, so that its fault is reported.
  return !before || !after || before.value() != after.value();
}

// Hangs a structure into its parent if anything was written to it.
template <class T, class Pointee>
bool attach(asn1::Ptr<T> structure, Pointee*& field, bool used) {
  if (used) field = structure.release();
  return used;
}

// --- RLC bearers ------------------------------------------------------------------------------

// TS 38.331 V17.18.0 9.2.1; what SRB1 has during the re-establishment (5.3.7.4)
constexpr RlcConfig kDefaultSrbRlc{.mode = RlcConfig::Mode::Am,
                                   .sn_bits = 12,
                                   .t_poll_retransmit_ms = 45,
                                   .poll_pdu = kInf16,
                                   .poll_byte = kInf32,
                                   .max_retx_threshold = 8,
                                   .t_reassembly_ms = 35,
                                   .t_status_prohibit_ms = 0,
                                   .discard_ms = 0};

const LogicalChannelConfig* find_channel(const UeL2Config* config, Lcid lcid) {
  if (config == nullptr) return nullptr;
  const auto* const it = std::find_if(config->channels.begin(), config->channels.end(),
                                      [&](const auto& channel) { return channel.lcid == lcid; });
  return it == config->channels.end() ? nullptr : it;
}

// with_sn: sn-FieldLength is allowed (Cond Reestab).
void set_rlc(rrc_RLC_Config_t& out, const RlcConfig& rlc, bool with_sn, Faults& faults) {
  if (rlc.mode == RlcConfig::Mode::Am) {
    auto& am = choose(out, rrc_RLC_Config_PR_am, out.choice.am);
    if (with_sn) {
      const long sn = enumerated("rlc.sn_bits", kAmSnBits, rlc.sn_bits, faults);
      set(am.ul_AM_RLC.sn_FieldLength, sn);
      set(am.dl_AM_RLC.sn_FieldLength, sn);
    }
    am.ul_AM_RLC.t_PollRetransmit =
        enumerated("rlc.t_poll_retransmit_ms", kPollRetransmitMs, rlc.t_poll_retransmit_ms, faults);
    am.ul_AM_RLC.pollPDU = enumerated("rlc.poll_pdu", kPollPdu, rlc.poll_pdu, faults);
    am.ul_AM_RLC.pollByte = enumerated("rlc.poll_byte", kPollByte, rlc.poll_byte, faults);
    am.ul_AM_RLC.maxRetxThreshold =
        enumerated("rlc.max_retx_threshold", kMaxRetx, rlc.max_retx_threshold, faults);
    am.dl_AM_RLC.t_Reassembly =
        enumerated("rlc.t_reassembly_ms", kReassemblyMs, rlc.t_reassembly_ms, faults);
    am.dl_AM_RLC.t_StatusProhibit =
        enumerated("rlc.t_status_prohibit_ms", kStatusProhibitMs, rlc.t_status_prohibit_ms, faults);
  } else {
    auto& um = choose(out, rrc_RLC_Config_PR_um_Bi_Directional, out.choice.um_Bi_Directional);
    if (with_sn) {
      const long sn = enumerated("rlc.sn_bits", kUmSnBits, rlc.sn_bits, faults);
      set(um.ul_UM_RLC.sn_FieldLength, sn);
      set(um.dl_UM_RLC.sn_FieldLength, sn);
    }
    um.dl_UM_RLC.t_Reassembly =
        enumerated("rlc.t_reassembly_ms", kReassemblyMs, rlc.t_reassembly_ms, faults);
  }
}
bool rlc_differs(const RlcConfig& before, const RlcConfig& after) {
  const auto encode = [](const RlcConfig& rlc) {
    const auto element = asn1::make<rrc_RLC_Config_t>();
    Faults faults;
    set_rlc(*element, rlc, true, faults);
    return to_octets(*element, faults);
  };
  const Result<Bytes> a = encode(before);
  const Result<Bytes> b = encode(after);
  return !a || !b || a.value() != b.value();
}

void set_channel(rrc_LogicalChannelConfig_t& out, const LogicalChannelConfig& channel,
                 const UeL2Config& config, Faults& faults) {
  auto& ul = emplace(out.ul_SpecificParameters);
  ul.priority = channel.priority;
  ul.prioritisedBitRate =
      enumerated("channel.pbr_kbyte_s", kPrioritisedBitRate, channel.pbr_kbyte_s, faults);
  if (channel.drb == 0 && channel.pbr_kbyte_s != kInf32) {
    faults.report("channel.pbr_kbyte_s", "only infinity is allowed for an SRB");
  }
  ul.bucketSizeDuration = enumerated("channel.bsd_ms", kBucketMs, channel.bsd_ms, faults);
  set(ul.logicalChannelGroup, channel.lcg);
  if (config.sr.enabled) set(ul.schedulingRequestID, kSchedulingRequest);
  // logicalChannelSR-Mask, logicalChannelSR-DelayTimerApplied: false
}

struct BearerChange {
  const UeL2Config* held;  // nullptr: the UE has no bearer
  const UeL2Config& next;
  Occasion occasion;
};

bool set_bearer(rrc_RLC_BearerConfig_t& out, const LogicalChannelConfig& channel,
                const BearerChange& change, Faults& faults) {
  out.logicalChannelIdentity = channel.lcid;
  const LogicalChannelConfig* const held = find_channel(change.held, channel.lcid);
  if (held == nullptr) {
    auto& bearer = emplace(out.servedRadioBearer);  // Cond LCH-SetupOnly
    if (channel.drb == 0) {
      choose(bearer, rrc_RLC_BearerConfig__servedRadioBearer_PR_srb_Identity,
             bearer.choice.srb_Identity) = channel.lcid;
    } else {
      choose(bearer, rrc_RLC_BearerConfig__servedRadioBearer_PR_drb_Identity,
             bearer.choice.drb_Identity) = channel.drb;
    }
    set_rlc(emplace(out.rlc_Config), channel.rlc, true, faults);
    set_channel(emplace(out.mac_LogicalChannelConfig), channel, change.next, faults);
    return true;
  }
  if (held->drb != channel.drb) {
    faults.report("channel.drb", "an RLC bearer cannot move to another radio bearer");
  }
  if (held->rlc.mode != channel.rlc.mode) {
    faults.report("rlc.mode", "changes only by release and addition of the DRB");
  }

  // The UE itself has re-established SRB1 with the default configuration, whose logical channel
  // has no scheduling request.
  const bool defaulted = change.occasion == Occasion::AfterReestablishment && channel.lcid == 1;
  const bool reestablish = !defaulted && (change.occasion == Occasion::AfterReestablishment ||
                                          change.occasion == Occasion::KeyRefresh);
  const RlcConfig& held_rlc = defaulted ? kDefaultSrbRlc : held->rlc;
  const bool sn_changes = held_rlc.sn_bits != channel.rlc.sn_bits;
  if (sn_changes && !reestablish) {
    faults.report("rlc.sn_bits", "changes only if RLC is re-established");
  }
  if (reestablish) set(out.reestablishRLC, rrc_RLC_BearerConfig__reestablishRLC_true);
  const bool rlc = rlc_differs(held_rlc, channel.rlc);
  if (rlc) set_rlc(emplace(out.rlc_Config), channel.rlc, sn_changes, faults);
  const bool logical_channel =
      defaulted ||
      differs<rrc_LogicalChannelConfig_t>(
          change.held, change.next, [&](auto& element, const UeL2Config& config, Faults& ignored) {
            set_channel(element, *find_channel(&config, channel.lcid), config, ignored);
          });
  if (logical_channel) {
    set_channel(emplace(out.mac_LogicalChannelConfig), channel, change.next, faults);
  }
  return reestablish || rlc || logical_channel;
}

bool set_bearers(rrc_CellGroupConfig_t& group, const BearerChange& change, Faults& faults) {
  bool used = false;
  for (const LogicalChannelConfig& channel : change.next.channels) {
    if (find_channel(&change.next, channel.lcid) != &channel) {
      faults.report("channels", "an LCID is there twice");
    }
    if ((channel.drb == 0) != (channel.lcid <= 2)) {
      faults.report("channel.lcid", "1 and 2 are the SRBs");
    }
    auto bearer = asn1::make<rrc_RLC_BearerConfig_t>();
    if (!set_bearer(*bearer, channel, change, faults)) continue;
    if (group.rlc_BearerToAddModList == nullptr) emplace(group.rlc_BearerToAddModList);
    asn1::detail::append(&group.rlc_BearerToAddModList->list, bearer.get());
    static_cast<void>(bearer.release());
    used = true;
  }
  if (change.held == nullptr) return used;
  for (const LogicalChannelConfig& channel : change.held->channels) {
    if (find_channel(&change.next, channel.lcid) != nullptr) continue;
    if (channel.drb == 0) faults.report("channels", "an SRB cannot be released");
    if (group.rlc_BearerToReleaseList == nullptr) emplace(group.rlc_BearerToReleaseList);
    append(*group.rlc_BearerToReleaseList) = channel.lcid;
    used = true;
  }
  return used;
}

// --- MAC --------------------------------------------------------------------------------------

void set_drx(rrc_DRX_Config_t& out, const UeL2Config& config, Faults& faults) {
  const DrxConfig& drx = config.sched.drx;
  auto& on = out.drx_onDurationTimer;
  choose(on, rrc_DRX_Config__drx_onDurationTimer_PR_milliSeconds, on.choice.milliSeconds) =
      enumerated("drx.on_duration_ms", kDrxOnMs, drx.on_duration_ms, faults);
  out.drx_InactivityTimer =
      enumerated("drx.inactivity_ms", kDrxInactivityMs, drx.inactivity_ms, faults);
  out.drx_HARQ_RTT_TimerDL = drx.rtt_dl_symbols;
  out.drx_HARQ_RTT_TimerUL = drx.rtt_ul_symbols;
  out.drx_RetransmissionTimerDL =
      enumerated("drx.retx_dl_slots", kDrxRetransmissionSlots, drx.retx_dl_slots, faults);
  out.drx_RetransmissionTimerUL =
      enumerated("drx.retx_ul_slots", kDrxRetransmissionSlots, drx.retx_ul_slots, faults);
  set_period("drx.long_cycle_ms", out.drx_LongCycleStartOffset, kDrxLongCycleMs, drx.long_cycle_ms,
             drx.start_offset_ms, faults);
}
void set_sr(rrc_SchedulingRequestToAddMod_t& out, const UeL2Config& config, Faults& faults) {
  out.schedulingRequestId = kSchedulingRequest;
  if (config.sr.prohibit_ms != 0) {  // Need S: 0
    set(out.sr_ProhibitTimer,
        enumerated("sr.prohibit_ms", kSrProhibitMs, config.sr.prohibit_ms, faults));
  }
  out.sr_TransMax = enumerated("sr.trans_max", kSrTransMax, config.sr.trans_max, faults);
}
void set_bsr(rrc_BSR_Config_t& out, const UeL2Config& config, Faults& faults) {
  out.periodicBSR_Timer =
      enumerated("sched.bsr_periodic_ms", kBsrPeriodicMs, config.sched.bsr_periodic_ms, faults);
  out.retxBSR_Timer = enumerated("sched.bsr_retx_ms", kBsrRetxMs, config.sched.bsr_retx_ms, faults);
}
void set_phr(rrc_PHR_Config_t& out, const UeL2Config& config, Faults& faults) {
  out.phr_PeriodicTimer =
      enumerated("sched.phr_periodic_ms", kPhrPeriodicMs, config.sched.phr_periodic_ms, faults);
  out.phr_ProhibitTimer =
      enumerated("sched.phr_prohibit_ms", kPhrProhibitMs, config.sched.phr_prohibit_ms, faults);
  out.phr_Tx_PowerFactorChange =
      enumerated("sched.phr_change_db", kPhrChangeDb, config.sched.phr_change_db, faults);
  // One serving cell: Single Entry PHR (ran-protocols.md 2.7)
  out.phr_ModeOtherCG = rrc_PHR_Config__phr_ModeOtherCG_real;
}
void set_tag(rrc_TAG_t& out, const UeL2Config& config, Faults& faults) {
  out.tag_Id = kTag;
  out.timeAlignmentTimer = enumerated("sched.time_alignment_ms", kTimeAlignmentMs,
                                      config.sched.time_alignment_ms, faults);
}

bool set_mac(rrc_CellGroupConfig_t& group, const UeL2Config* held, const UeL2Config& next,
             Faults& faults) {
  auto mac = asn1::make<rrc_MAC_CellGroupConfig_t>();
  bool used = false;
  if (next.sched.drx.enabled) {
    if (held == nullptr || !held->sched.drx.enabled ||
        differs<rrc_DRX_Config_t>(held, next, set_drx)) {
      set_drx(setup(mac->drx_Config), next, faults);
      used = true;
    }
  } else if (held != nullptr && held->sched.drx.enabled) {
    release(mac->drx_Config);
    used = true;
  }
  if (next.sr.enabled) {
    if (held == nullptr || !held->sr.enabled ||
        differs<rrc_SchedulingRequestToAddMod_t>(held, next, set_sr)) {
      auto& requests = emplace(emplace(mac->schedulingRequestConfig).schedulingRequestToAddModList);
      set_sr(append(requests), next, faults);
      used = true;
    }
  } else if (held != nullptr && held->sr.enabled) {
    auto& requests = emplace(emplace(mac->schedulingRequestConfig).schedulingRequestToReleaseList);
    append(requests) = kSchedulingRequest;
    used = true;
  }
  if (differs<rrc_BSR_Config_t>(held, next, set_bsr)) {
    set_bsr(emplace(mac->bsr_Config), next, faults);
    used = true;
  }
  if (differs<rrc_TAG_t>(held, next, set_tag)) {
    set_tag(append(emplace(emplace(mac->tag_Config).tag_ToAddModList)), next, faults);
    used = true;
  }
  if (differs<rrc_PHR_Config_t>(held, next, set_phr)) {
    set_phr(setup(mac->phr_Config), next, faults);
    used = true;
  }
  // skipUplinkTxDynamic: false; MAC counts on a transmission for every grant (2.12).
  return attach(std::move(mac), group.mac_CellGroupConfig, used);
}

// --- CSI-RS, common to all UEs ----------------------------------------------------------------

const phy::PeriodicCsiRs* find_zero_power(const CellConfig& cell) {
  const auto& all = cell.phy.periodic_csi_rs;
  const auto* const it = std::find_if(all.begin(), all.end(), [](const auto& csi_rs) {
    return csi_rs.pdu.type == phy::kCsiRsZeroPower;
  });
  return it == all.end() ? nullptr : it;
}
const phy::PeriodicCsiRs* find_cqi(const CellConfig& cell) {
  const auto& all = cell.phy.periodic_csi_rs;
  const size_t place = cell.trs_count;
  return place < all.size() && all[place].pdu.type == phy::kCsiRsNonZeroPower ? &all[place]
                                                                              : nullptr;
}

void set_band(rrc_CSI_FrequencyOccupation_t& out, const CellConfig& cell, const phy::CsiRsPdu& pdu,
              Faults& faults) {
  // In multiples of 4; the UE cuts what goes beyond the BWP (CSI-FrequencyOccupation).
  const uint32_t n_rb = (uint32_t{pdu.n_rb} + 3) / 4 * 4;
  const uint32_t bwp_end = uint32_t{cell.phy.offset_to_carrier} + cell.phy.carrier_n_rb;
  if (pdu.start_crb % 4 != 0 || (n_rb != pdu.n_rb && pdu.start_crb + pdu.n_rb != bwp_end)) {
    faults.report("periodic_csi_rs", "the band is not a multiple of 4 RBs");
  }
  out.startingRB = pdu.start_crb;
  out.nrofRBs = n_rb;
}
void set_mapping(rrc_CSI_RS_ResourceMapping_t& out, const CellConfig& cell,
                 const phy::CsiRsPdu& pdu, Faults& faults) {
  auto& allocation = out.frequencyDomainAllocation;
  // Rows of TS 38.211 V17.11.0 Table 7.4.1.5.3-1; the string is b_(n-1) ... b_0.
  if (pdu.row == 1 && pdu.freq_bitmap < 1U << 4) {
    set_bits(choose(allocation, rrc_CSI_RS_ResourceMapping__frequencyDomainAllocation_PR_row1,
                    allocation.choice.row1),
             pdu.freq_bitmap, 4);
    out.nrofPorts = rrc_CSI_RS_ResourceMapping__nrofPorts_p1;
  } else if (pdu.row == 2 && pdu.freq_bitmap < 1U << 12) {
    set_bits(choose(allocation, rrc_CSI_RS_ResourceMapping__frequencyDomainAllocation_PR_row2,
                    allocation.choice.row2),
             pdu.freq_bitmap, 12);
    out.nrofPorts = rrc_CSI_RS_ResourceMapping__nrofPorts_p1;
  } else if (pdu.row == 4 && pdu.freq_bitmap < 1U << 3) {
    set_bits(choose(allocation, rrc_CSI_RS_ResourceMapping__frequencyDomainAllocation_PR_row4,
                    allocation.choice.row4),
             pdu.freq_bitmap, 3);
    out.nrofPorts = rrc_CSI_RS_ResourceMapping__nrofPorts_p4;
  } else {
    faults.report("periodic_csi_rs", "not one of the rows 1, 2 and 4");
    return;
  }
  out.firstOFDMSymbolInTimeDomain = pdu.l0;
  out.cdm_Type = pdu.cdm_type;  // the same order as phy::kCdm*
  auto& density = out.density;
  switch (pdu.density) {
    case phy::kDensityHalfEven:
    case phy::kDensityHalfOdd:
      choose(density, rrc_CSI_RS_ResourceMapping__density_PR_dot5, density.choice.dot5) =
          pdu.density;
      break;
    case phy::kDensityOne:
      density.present = rrc_CSI_RS_ResourceMapping__density_PR_one;
      break;
    default:
      density.present = rrc_CSI_RS_ResourceMapping__density_PR_three;
      break;
  }
  set_band(out.freqBand, cell, pdu, faults);
}

// CSI-MeasConfig without the report
void set_csi_resources(rrc_CSI_MeasConfig_t& csi, const CellConfig& cell, Faults& faults) {
  const auto& all = cell.phy.periodic_csi_rs;
  const phy::PeriodicCsiRs* const cqi = find_cqi(cell);
  const phy::PeriodicCsiRs* const zero_power = find_zero_power(cell);
  const size_t n_resources = cell.trs_count + (cqi != nullptr ? 1U : 0U);
  if (cell.trs_count > all.size()) {
    faults.report("trs_count", "more than there are CSI-RS");
    return;
  }
  auto& resources = emplace(csi.nzp_CSI_RS_ResourceToAddModList);
  for (size_t i = 0; i < n_resources; ++i) {
    const phy::PeriodicCsiRs& csi_rs = all[i];
    auto& resource = append(resources);
    resource.nzp_CSI_RS_ResourceId = static_cast<long>(i);
    set_mapping(resource.resourceMapping, cell, csi_rs.pdu, faults);
    resource.powerControlOffset = 0;  // all channels have the same EPRE (ran-protocols.md 6.1)
    set(resource.powerControlOffsetSS, rrc_NZP_CSI_RS_Resource__powerControlOffsetSS_db0);
    resource.scramblingID = csi_rs.pdu.scrambling_id;
    set_period("periodic_csi_rs", emplace(resource.periodicityAndOffset), kCsiRsPeriod,
               csi_rs.period_slots, csi_rs.offset_slots, faults);
    const bool trs = i < cell.trs_count;
    if (cell.trs_count > 0) set(resource.qcl_InfoPeriodicCSI_RS, trs ? kTciSsb : kTciTrs);
  }
  auto& sets = emplace(csi.nzp_CSI_RS_ResourceSetToAddModList);
  auto& configs = emplace(csi.csi_ResourceConfigToAddModList);
  const auto add_config = [&](long id, long set_id) {
    auto& config = append(configs);
    config.csi_ResourceConfigId = id;
    auto& list = config.csi_RS_ResourceSetList;
    auto& nzp = choose(list, rrc_CSI_ResourceConfig__csi_RS_ResourceSetList_PR_nzp_CSI_RS_SSB,
                       list.choice.nzp_CSI_RS_SSB);
    append(emplace(nzp.nzp_CSI_RS_ResourceSetList)) = set_id;
    config.bwp_Id = kInitialBwp;
    config.resourceType = rrc_CSI_ResourceConfig__resourceType_periodic;
  };
  if (cqi != nullptr) {
    auto& cqi_set = append(sets);
    cqi_set.nzp_CSI_ResourceSetId = kCqiSet;
    append(cqi_set.nzp_CSI_RS_Resources) = cell.trs_count;
    add_config(kCqiResources, kCqiSet);
  }
  if (cell.trs_count > 0) {
    auto& trs = append(sets);
    trs.nzp_CSI_ResourceSetId = kTrsSet;
    for (long i = 0; i < cell.trs_count; ++i) append(trs.nzp_CSI_RS_Resources) = i;
    set(trs.trs_Info, rrc_NZP_CSI_RS_ResourceSet__trs_Info_true);
    add_config(kTrsResources, kTrsSet);  // makes the resources periodic; no report uses it
  }
  if (zero_power == nullptr) return;
  // CQI needs a CSI-IM resource (TS 38.214 V17.16.0 5.2.1.4.1). It lies in the REs of the zero
  // power CSI-RS, which keeps the PDSCH of this cell out of the measured interference.
  const phy::CsiRsPdu& pdu = zero_power->pdu;
  if (pdu.row != 4 || (pdu.freq_bitmap != 1 && pdu.freq_bitmap != 2 && pdu.freq_bitmap != 4)) {
    faults.report("periodic_csi_rs", "a CSI-IM needs a zero power CSI-RS of row 4");
    return;
  }
  auto& im = append(emplace(csi.csi_IM_ResourceToAddModList));
  im.csi_IM_ResourceId = kCsiImResource;
  auto& pattern = emplace(im.csi_IM_ResourceElementPattern);
  auto& pattern1 = choose(pattern, rrc_CSI_IM_Resource__csi_IM_ResourceElementPattern_PR_pattern1,
                          pattern.choice.pattern1);
  pattern1.subcarrierLocation_p1 =
      pdu.freq_bitmap / 2;  // s0, s4, s8: 4 REs from there, as in row 4
  pattern1.symbolLocation_p1 = pdu.l0;
  set_band(emplace(im.freqBand), cell, pdu, faults);
  set_period("periodic_csi_rs", emplace(im.periodicityAndOffset), kCsiRsPeriod,
             zero_power->period_slots, zero_power->offset_slots, faults);
  auto& im_set = append(emplace(csi.csi_IM_ResourceSetToAddModList));
  im_set.csi_IM_ResourceSetId = kCsiImSet;
  append(im_set.csi_IM_Resources) = kCsiImResource;
  auto& config = append(configs);
  config.csi_ResourceConfigId = kCsiImResources;
  auto& list = config.csi_RS_ResourceSetList;
  append(choose(list, rrc_CSI_ResourceConfig__csi_RS_ResourceSetList_PR_csi_IM_ResourceSetList,
                list.choice.csi_IM_ResourceSetList)) = kCsiImSet;
  config.bwp_Id = kInitialBwp;
  config.resourceType = rrc_CSI_ResourceConfig__resourceType_periodic;
}

// Wideband CQI over the whole BWP: one port, so neither RI nor PMI has a bit
// (TS 38.212 V17.13.0 Table 6.3.1.1.2-3).
void set_report(rrc_CSI_ReportConfig_t& report, const CellConfig& cell, const UeL2Config& config,
                Faults& faults) {
  if (find_cqi(cell) == nullptr || find_zero_power(cell) == nullptr) {
    faults.report("csi", "the cell has no CSI-RS for CQI and interference");
    return;
  }
  report.reportConfigId = kReport;
  report.resourcesForChannelMeasurement = kCqiResources;
  set(report.csi_IM_ResourcesForInterference, kCsiImResources);
  auto& type = report.reportConfigType;
  auto& periodic =
      choose(type, rrc_CSI_ReportConfig__reportConfigType_PR_periodic, type.choice.periodic);
  set_period("csi.period_slots", periodic.reportSlotConfig, kCsiReportPeriod,
             config.csi.period_slots, config.csi.offset_slots, faults);
  auto& pucch = append(periodic.pucch_CSI_ResourceList);
  pucch.uplinkBandwidthPartId = kInitialBwp;
  pucch.pucch_Resource = config.csi.pucch_resource;
  report.reportQuantity.present = rrc_CSI_ReportConfig__reportQuantity_PR_cri_RI_PMI_CQI;
  auto& frequency = emplace(report.reportFreqConfiguration);
  set(frequency.cqi_FormatIndicator,
      rrc_CSI_ReportConfig__reportFreqConfiguration__cqi_FormatIndicator_widebandCQI);
  set(frequency.pmi_FormatIndicator,
      rrc_CSI_ReportConfig__reportFreqConfiguration__pmi_FormatIndicator_widebandPMI);
  // csi-ReportingBand is mandatory from 24 PRBs on. Subbands of the larger size, TS 38.214
  // V17.16.0 Table 5.2.1.4-2; the first one ends at a multiple of the size counted from CRB 0.
  const uint32_t n_rb = cell.phy.carrier_n_rb;
  const uint32_t start = cell.phy.offset_to_carrier;
  const uint32_t size = n_rb <= 72 ? 8 : (n_rb <= 144 ? 16 : 32);
  const uint32_t n_subbands = (start + n_rb - 1) / size - start / size + 1;
  if (n_rb < 24 || n_subbands < 3 || n_subbands > 18) {
    faults.report("carrier_n_rb", "no reporting band");
    return;
  }
  auto& band = emplace(frequency.csi_ReportingBand);
  band.present = static_cast<decltype(band.present)>(n_subbands - 2);   // subbands3 is the first
  set_bits(band.choice.subbands3, (1U << n_subbands) - 1, n_subbands);  // all are BIT STRINGs
  report.timeRestrictionForChannelMeasurements =
      rrc_CSI_ReportConfig__timeRestrictionForChannelMeasurements_notConfigured;
  report.timeRestrictionForInterferenceMeasurements =
      rrc_CSI_ReportConfig__timeRestrictionForInterferenceMeasurements_notConfigured;
  auto& beams = report.groupBasedBeamReporting;
  choose(beams, rrc_CSI_ReportConfig__groupBasedBeamReporting_PR_disabled, beams.choice.disabled);
  set(report.cqi_Table, config.csi.cqi_table == McsTable::Qam256
                            ? rrc_CSI_ReportConfig__cqi_Table_table2
                            : rrc_CSI_ReportConfig__cqi_Table_table1);
  report.subbandSize = rrc_CSI_ReportConfig__subbandSize_value2;
}

// --- Serving cell, DL -------------------------------------------------------------------------

void set_pdcch(rrc_PDCCH_Config_t& out, const CellConfig& cell, const UeL2Config& config,
               bool created, Faults& faults) {
  const PdcchConfig& pdcch = config.pdcch;
  auto& coreset = append(emplace(out.controlResourceSetToAddModList));
  coreset.controlResourceSetId = pdcch.coreset_id;
  if (pdcch.coreset_rb_bitmap >> 45 != 0) {
    faults.report("pdcch.coreset_rb_bitmap", "more than 45 bits");
    return;
  }
  set_bits(coreset.frequencyDomainResources, pdcch.coreset_rb_bitmap, 45);
  coreset.duration = pdcch.coreset_symbols;
  coreset.cce_REG_MappingType.present =
      rrc_ControlResourceSet__cce_REG_MappingType_PR_nonInterleaved;
  coreset.precoderGranularity = rrc_ControlResourceSet__precoderGranularity_sameAsREG_bundle;
  if (created && cell.trs_count > 0) {  // Need N; a single state holds without a MAC CE
    append(emplace(coreset.tci_StatesPDCCH_ToAddList)) = kTciTrs;
  }
  // Even if it is the PCI: with this field n_RNTI of the scrambling is the C-RNTI in the search
  // space of the UE, without it 0 (TS 38.211 V17.11.0 7.3.2.3).
  set(coreset.pdcch_DMRS_ScramblingID, pdcch.dmrs_scrambling_id);

  auto& spaces = emplace(out.searchSpacesToAddModList);
  auto& space = append(spaces);
  space.searchSpaceId = pdcch.search_space_id;
  if (created) set(space.controlResourceSetId, pdcch.coreset_id);  // Cond SetupOnly
  emplace(space.monitoringSlotPeriodicityAndOffset).present =
      rrc_SearchSpace__monitoringSlotPeriodicityAndOffset_PR_sl1;
  set_bits(emplace(space.monitoringSymbolsWithinSlot), 1U << 13, 14);
  auto& candidates = emplace(space.nrofCandidates);
  const auto count = [&](size_t level) {
    return enumerated("pdcch.candidates", kCandidates, pdcch.candidates[level], faults);
  };
  candidates.aggregationLevel1 = count(0);
  candidates.aggregationLevel2 = count(1);
  candidates.aggregationLevel4 = count(2);
  candidates.aggregationLevel8 = count(3);
  candidates.aggregationLevel16 = count(4);
  auto& type = emplace(space.searchSpaceType);
  choose(type, rrc_SearchSpace__searchSpaceType_PR_ue_Specific, type.choice.ue_Specific)
      .dci_Formats = rrc_SearchSpace__searchSpaceType__ue_Specific__dci_Formats_formats0_1_And_1_1;
  // A UE with a search space of its own need not look for its C-RNTI in the one for random access
  // any more. The fallback DCIs reach it in a Type3-PDCCH CSS set with the same candidates
  // (TS 38.213 V17.14.0 10.1), which costs no blind decoding.
  if (created) set_common_search_space(append(spaces), kFallbackSearchSpace, cell, faults);
}

bool same_allocs(std::span<const TimeAlloc> a, std::span<const TimeAlloc> b) {
  return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](const auto& x, const auto& y) {
    return x.k == y.k && x.start_symbol == y.start_symbol && x.n_symbols == y.n_symbols;
  });
}
template <size_t N>
std::span<const TimeAlloc> view(const StaticVector<TimeAlloc, N>& allocs) {
  return {allocs.data(), allocs.size()};
}

// The list of SIB1 holds until there is one in the dedicated configuration.
template <class Field, class Item>
void set_dedicated_allocs(std::string_view name, Field*& field, long* Item::*slot_offset,
                          std::span<const TimeAlloc> common, std::span<const TimeAlloc> next,
                          const std::span<const TimeAlloc>* held, Faults& faults) {
  if (!same_allocs(common, next)) {
    set_time_allocs(name, setup(field), slot_offset, next, faults);
  } else if (held != nullptr && !same_allocs(common, *held)) {
    release(field);
  }
}

void set_tci_states(rrc_PDSCH_Config_t& out) {
  auto& states = emplace(out.tci_StatesToAddModList);
  auto& ssb = append(states);
  ssb.tci_StateId = kTciSsb;
  auto& ssb_signal = ssb.qcl_Type1.referenceSignal;
  choose(ssb_signal, rrc_QCL_Info__referenceSignal_PR_ssb, ssb_signal.choice.ssb) = 0;
  ssb.qcl_Type1.qcl_Type = rrc_QCL_Info__qcl_Type_typeC;
  auto& trs = append(states);
  trs.tci_StateId = kTciTrs;
  set(trs.qcl_Type1.bwp_Id, kInitialBwp);  // Cond CSI-RS-Indicated
  auto& trs_signal = trs.qcl_Type1.referenceSignal;
  choose(trs_signal, rrc_QCL_Info__referenceSignal_PR_csi_rs, trs_signal.choice.csi_rs) = 0;
  trs.qcl_Type1.qcl_Type = rrc_QCL_Info__qcl_Type_typeA;
}

// dmrs-AdditionalPosition; pos2 is the absence of the field
template <class Dmrs>
void set_dmrs(std::string_view field, Dmrs& dmrs, uint8_t type, uint8_t additional_pos,
              Faults& faults) {
  if (type == 2) {
    set(dmrs.dmrs_Type, 0);  // type2
  } else if (type != 1) {
    faults.report(field, "the DMRS type is 1 or 2");
  }
  constexpr std::array<uint32_t, 3> kAdditionalPos{0, 1, 3};
  if (additional_pos != 2) {
    set(dmrs.dmrs_AdditionalPosition, enumerated(field, kAdditionalPos, additional_pos, faults));
  }
}

void set_pdsch(rrc_PDSCH_Config_t& out, const CellConfig& cell, const UeL2Config& config,
               const UeL2Config* held, Faults& faults) {
  const PdschConfig& pdsch = config.pdsch;
  set(out.dataScramblingIdentityPDSCH, pdsch.data_scrambling_id);
  auto& dmrs = setup(out.dmrs_DownlinkForPDSCH_MappingTypeA);
  set_dmrs("pdsch.dmrs", dmrs, pdsch.dmrs_type, pdsch.dmrs_additional_pos, faults);
  set(dmrs.scramblingID0, pdsch.dmrs_scrambling_id);
  out.resourceAllocation = rrc_PDSCH_Config__resourceAllocation_resourceAllocationType1;
  const auto held_allocs = held != nullptr ? view(held->pdsch.alloc) : std::span<const TimeAlloc>{};
  set_dedicated_allocs("pdsch.alloc", out.pdsch_TimeDomainAllocationList,
                       &rrc_PDSCH_TimeDomainResourceAllocation_t::k0, view(cell.pdsch_alloc),
                       view(pdsch.alloc), held != nullptr ? &held_allocs : nullptr, faults);
  out.rbg_Size = rrc_PDSCH_Config__rbg_Size_config1;  // not used with allocation type 1
  if (pdsch.mcs_table == McsTable::Qam256) {
    set(out.mcs_Table, rrc_PDSCH_Config__mcs_Table_qam256);
  }
  // One antenna port without precoding: the channel is continuous over the whole allocation.
  auto& bundling = out.prb_BundlingType;
  set(choose(bundling, rrc_PDSCH_Config__prb_BundlingType_PR_staticBundling,
             bundling.choice.staticBundling)
          .bundleSize,
      rrc_PDSCH_Config__prb_BundlingType__staticBundling__bundleSize_wideband);
  if (held != nullptr) return;  // Need N and M: the UE has the rest
  if (cell.trs_count > 0) set_tci_states(out);
  if (const phy::PeriodicCsiRs* const zero_power = find_zero_power(cell); zero_power != nullptr) {
    auto& resource = append(emplace(out.zp_CSI_RS_ResourceToAddModList));
    resource.zp_CSI_RS_ResourceId = kZpResource;
    set_mapping(resource.resourceMapping, cell, zero_power->pdu, faults);
    set_period("periodic_csi_rs", emplace(resource.periodicityAndOffset), kCsiRsPeriod,
               zero_power->period_slots, zero_power->offset_slots, faults);
    auto& zp_set = setup(out.p_ZP_CSI_RS_ResourceSet);
    zp_set.zp_CSI_RS_ResourceSetId = kPeriodicZpSet;
    append(zp_set.zp_CSI_RS_ResourceIdList) = kZpResource;
  }
}

void set_pdsch_serving_cell(rrc_PDSCH_ServingCellConfig_t& out, const UeL2Config& config,
                            Faults& faults) {
  if (config.harq.dl_processes != 8) {
    set(out.nrofHARQ_ProcessesForPDSCH,
        enumerated("harq.dl_processes", kDlHarqProcesses, config.harq.dl_processes, faults));
  }
  // Without it LBRM takes the number of layers from the capabilities (TS 38.212 V17.13.0 5.4.2.1).
  set(emplace(out.ext1).maxMIMO_Layers, config.pdsch.max_mimo_layers);
}

// --- Serving cell, UL -------------------------------------------------------------------------

void set_pucch_resource(rrc_PUCCH_Resource_t& out, const PucchResource& resource, Faults& faults) {
  out.pucch_ResourceId = resource.id;
  out.startingPRB = resource.start_rb;
  set(out.intraSlotFrequencyHopping, rrc_PUCCH_Resource__intraSlotFrequencyHopping_enabled);
  set(out.secondHopPRB, resource.second_hop_rb);
  if (resource.format == 0) {
    auto& format =
        choose(out.format, rrc_PUCCH_Resource__format_PR_format0, out.format.choice.format0);
    format.initialCyclicShift = resource.initial_cyclic_shift;
    format.nrofSymbols = resource.n_symbols;
    format.startingSymbolIndex = resource.start_symbol;
  } else if (resource.format == 2) {
    auto& format =
        choose(out.format, rrc_PUCCH_Resource__format_PR_format2, out.format.choice.format2);
    format.nrofPRBs = resource.n_rb;
    format.nrofSymbols = resource.n_symbols;
    format.startingSymbolIndex = resource.start_symbol;
  } else {
    faults.report("pucch.resources", "the format is 0 or 2");
  }
}
const PucchResource* find_resource(const PucchConfig& pucch, uint8_t id) {
  const auto* const it = std::find_if(pucch.resources.begin(), pucch.resources.end(),
                                      [&](const auto& resource) { return resource.id == id; });
  return it == pucch.resources.end() ? nullptr : it;
}

template <class ResourceSet>
void set_resource_set(ResourceSet& out, long id, const StaticVector<uint8_t, 8>& ids,
                      const PucchConfig& pucch, Faults& faults) {
  // maxPayloadSize is absent in the first and in the last set.
  out.pucch_ResourceSetId = id;
  for (const uint8_t resource_id : ids) {
    const PucchResource* const resource = find_resource(pucch, resource_id);
    if (resource == nullptr || resource->format != (id == 0 ? 0 : 2)) {
      faults.report("pucch.set0, set1", "format 0 belongs to set 0, format 2 to set 1");
    }
    append(out.resourceList) = resource_id;
  }
}

void set_pucch_format2(rrc_PUCCH_FormatConfig_t& out, const UeL2Config& config, Faults& faults) {
  set(out.maxCodeRate, enumerated("pucch.f2_max_code_rate_x100", kPucchCodeRateX100,
                                  config.pucch.f2_max_code_rate_x100, faults));
  if (config.pucch.simultaneous_harq_csi) {
    set(out.simultaneousHARQ_ACK_CSI, rrc_PUCCH_FormatConfig__simultaneousHARQ_ACK_CSI_true);
  }
}
void set_pucch_power(rrc_PUCCH_PowerControl_t& out, const UeL2Config& config, Faults& /*faults*/) {
  set(out.deltaF_PUCCH_f0, config.pucch.delta_f0_db);
  set(out.deltaF_PUCCH_f2, config.pucch.delta_f2_db);
  auto& p0 = append(emplace(out.p0_Set));
  p0.p0_PUCCH_Id = 1;
  set(p0.p0_PUCCH_Value, config.pucch.p0_ue_db);
}
void set_sr_resource(rrc_SchedulingRequestResourceConfig_t& out, const UeL2Config& config,
                     Faults& faults) {
  out.schedulingRequestResourceId = kSrResource;
  out.schedulingRequestID = kSchedulingRequest;
  set_period("sr.period_slots", emplace(out.periodicityAndOffset), kSrPeriod,
             config.sr.period_slots, config.sr.offset_slots, faults);
  const PucchResource* const resource = find_resource(config.pucch, config.sr.pucch_resource);
  if (resource == nullptr || resource->format != 0) {
    faults.report("sr.pucch_resource", "not a resource of format 0");
  }
  set(out.resource, config.sr.pucch_resource);
}

bool same_ids(const StaticVector<uint8_t, 8>& a, const StaticVector<uint8_t, 8>& b) {
  return std::equal(a.begin(), a.end(), b.begin(), b.end());
}

// ul_lost: the UE has released its SR resource.
bool set_pucch(rrc_BWP_UplinkDedicated_t& bwp, const UeL2Config* held, const UeL2Config& next,
               bool ul_lost, Faults& faults) {
  auto pucch = asn1::make<rrc_PUCCH_Config_t>();
  bool used = false;
  const PucchConfig* const before = held != nullptr ? &held->pucch : nullptr;

  const auto set_of = [](const PucchConfig& config, long id) -> const StaticVector<uint8_t, 8>& {
    return id == 0 ? config.set0 : config.set1;
  };
  for (const long id : {0L, 1L}) {
    const auto& ids = set_of(next.pucch, id);
    if (before != nullptr && same_ids(set_of(*before, id), ids)) continue;
    if (!ids.empty()) {
      if (pucch->resourceSetToAddModList == nullptr) emplace(pucch->resourceSetToAddModList);
      set_resource_set(append(*pucch->resourceSetToAddModList), id, ids, next.pucch, faults);
      used = true;
    } else if (before != nullptr) {
      if (pucch->resourceSetToReleaseList == nullptr) emplace(pucch->resourceSetToReleaseList);
      append(*pucch->resourceSetToReleaseList) = id;
      used = true;
    }
  }
  for (const PucchResource& resource : next.pucch.resources) {
    const bool kept = before != nullptr && find_resource(*before, resource.id) != nullptr;
    if (kept && !differs<rrc_PUCCH_Resource_t>(
                    held, next, [&](auto& element, const UeL2Config& config, Faults& ignored) {
                      set_pucch_resource(element, *find_resource(config.pucch, resource.id),
                                         ignored);
                    })) {
      continue;
    }
    if (pucch->resourceToAddModList == nullptr) emplace(pucch->resourceToAddModList);
    set_pucch_resource(append(*pucch->resourceToAddModList), resource, faults);
    used = true;
  }
  if (before != nullptr) {
    for (const PucchResource& resource : before->resources) {
      if (find_resource(next.pucch, resource.id) != nullptr) continue;
      if (pucch->resourceToReleaseList == nullptr) emplace(pucch->resourceToReleaseList);
      append(*pucch->resourceToReleaseList) = resource.id;
      used = true;
    }
  }
  if (differs<rrc_PUCCH_FormatConfig_t>(held, next, set_pucch_format2)) {
    set_pucch_format2(setup(pucch->format2), next, faults);
    used = true;
  }
  const bool sr_held = held != nullptr && held->sr.enabled && !ul_lost;
  if (next.sr.enabled) {
    if (!sr_held || differs<rrc_SchedulingRequestResourceConfig_t>(held, next, set_sr_resource)) {
      set_sr_resource(append(emplace(pucch->schedulingRequestResourceToAddModList)), next, faults);
      used = true;
    }
  } else if (sr_held) {
    append(emplace(pucch->schedulingRequestResourceToReleaseList)) = kSrResource;
    used = true;
  }
  if (before == nullptr || !same_ids(before->dl_data_to_ul_ack, next.pucch.dl_data_to_ul_ack)) {
    auto& timings = emplace(pucch->dl_DataToUL_ACK);
    for (const uint8_t k1 : next.pucch.dl_data_to_ul_ack) append(timings) = k1;
    used = true;
  }
  if (differs<rrc_PUCCH_PowerControl_t>(held, next, set_pucch_power)) {
    set_pucch_power(emplace(pucch->pucch_PowerControl), next, faults);
    used = true;
  }
  if (!used) return false;
  auto& choice = emplace(bwp.pucch_Config);
  choice.present = rrc_SetupRelease_PUCCH_Config_PR_setup;
  choice.choice.setup = pucch.release();
  return true;
}

void set_pusch(rrc_PUSCH_Config_t& out, const CellConfig& cell, const UeL2Config& config,
               const UeL2Config* held, Faults& faults) {
  const PuschConfig& pusch = config.pusch;
  set(out.dataScramblingIdentityPUSCH, pusch.data_scrambling_id);
  // The codebook transmission of DCI 0_1 needs an SRS resource (phy.md 3.3).
  if (config.srs.enabled) {
    set(out.txConfig, rrc_PUSCH_Config__txConfig_codebook);
    set(out.codebookSubset, rrc_PUSCH_Config__codebookSubset_nonCoherent);
    set(out.maxRank, 1);
  }
  auto& dmrs = setup(out.dmrs_UplinkForPUSCH_MappingTypeA);
  set_dmrs("pusch.dmrs", dmrs, pusch.dmrs_type, pusch.dmrs_additional_pos, faults);
  set(emplace(dmrs.transformPrecodingDisabled).scramblingID0, pusch.dmrs_scrambling_id);
  auto& power = emplace(out.pusch_PowerControl);
  auto& p0 = append(emplace(power.p0_AlphaSets));
  p0.p0_PUSCH_AlphaSetId = 0;
  set(p0.p0, pusch.p0_ue_db);
  set(p0.alpha, enumerated("pusch.alpha_x10", kAlphaX10, pusch.alpha_x10, faults));
  if (pusch.delta_mcs) set(power.deltaMCS, rrc_PUSCH_PowerControl__deltaMCS_enabled);
  out.resourceAllocation = rrc_PUSCH_Config__resourceAllocation_resourceAllocationType1;
  const auto held_allocs = held != nullptr ? view(held->pusch.alloc) : std::span<const TimeAlloc>{};
  set_dedicated_allocs("pusch.alloc", out.pusch_TimeDomainAllocationList,
                       &rrc_PUSCH_TimeDomainResourceAllocation_t::k2, view(cell.pusch_alloc),
                       view(pusch.alloc), held != nullptr ? &held_allocs : nullptr, faults);
  if (pusch.mcs_table == McsTable::Qam256) {
    set(out.mcs_Table, rrc_PUSCH_Config__mcs_Table_qam256);
  }
  auto& uci = setup(out.uci_OnPUSCH);
  auto& offsets = emplace(uci.betaOffsets);
  auto& beta =
      choose(offsets, rrc_UCI_OnPUSCH__betaOffsets_PR_semiStatic, offsets.choice.semiStatic);
  set(beta.betaOffsetACK_Index1, pusch.beta_offset_harq[0]);
  set(beta.betaOffsetACK_Index2, pusch.beta_offset_harq[1]);
  set(beta.betaOffsetACK_Index3, pusch.beta_offset_harq[2]);
  set(beta.betaOffsetCSI_Part1_Index1, pusch.beta_offset_csi1[0]);
  set(beta.betaOffsetCSI_Part1_Index2, pusch.beta_offset_csi1[1]);
  uci.scaling = pusch.alpha_scaling;  // the same order as phy::PuschUci.alpha_scaling
}

void set_srs_set(rrc_SRS_ResourceSet_t& out, const UeL2Config& config, Faults& faults) {
  out.srs_ResourceSetId = kSrsSet;
  append(emplace(out.srs_ResourceIdList)) = kSrsResource;
  auto& type = out.resourceType;
  choose(type, rrc_SRS_ResourceSet__resourceType_PR_periodic, type.choice.periodic);
  out.usage = rrc_SRS_ResourceSet__usage_codebook;
  set(out.alpha, enumerated("srs.alpha_x10", kAlphaX10, config.srs.alpha_x10, faults));
  if (config.srs.p0_dbm % 2 != 0) faults.report("srs.p0_dbm", "not a multiple of 2 dB");
  set(out.p0, config.srs.p0_dbm);
}
void set_srs_resource(rrc_SRS_Resource_t& out, const UeL2Config& config, Faults& faults) {
  const SrsConfig& srs = config.srs;
  out.srs_ResourceId = kSrsResource;
  out.nrofSRS_Ports = rrc_SRS_Resource__nrofSRS_Ports_port1;
  auto& comb = out.transmissionComb;
  if (srs.comb == 2) {
    auto& n2 = choose(comb, rrc_SRS_Resource__transmissionComb_PR_n2, comb.choice.n2);
    n2.combOffset_n2 = srs.comb_offset;
    n2.cyclicShift_n2 = srs.cyclic_shift;
  } else if (srs.comb == 4) {
    auto& n4 = choose(comb, rrc_SRS_Resource__transmissionComb_PR_n4, comb.choice.n4);
    n4.combOffset_n4 = srs.comb_offset;
    n4.cyclicShift_n4 = srs.cyclic_shift;
  } else {
    faults.report("srs.comb", "2 or 4");
  }
  if (srs.symbol < 8 || srs.symbol > 13) faults.report("srs.symbol", "one of the last six");
  out.resourceMapping.startPosition = 13 - srs.symbol;  // from the end of the slot
  out.freqHopping.c_SRS = srs.c_srs;
  out.freqHopping.b_SRS = srs.b_srs;
  out.freqHopping.b_hop = srs.b_srs;  // b_hop >= B_SRS: no hopping, TS 38.211 V17.11.0 6.4.1.4.3
  out.groupOrSequenceHopping = rrc_SRS_Resource__groupOrSequenceHopping_neither;
  auto& type = out.resourceType;
  set_period("srs.period_slots",
             choose(type, rrc_SRS_Resource__resourceType_PR_periodic, type.choice.periodic)
                 .periodicityAndOffset_p,
             kSrsPeriod, srs.period_slots, srs.offset_slots, faults);
  out.sequenceId = srs.sequence_id;
}

bool set_srs(rrc_BWP_UplinkDedicated_t& bwp, const UeL2Config* held, const UeL2Config& next,
             bool ul_lost, Faults& faults) {
  const bool was_enabled = held != nullptr && held->srs.enabled;
  if (!next.srs.enabled) {
    if (was_enabled) release(bwp.srs_Config);
    return was_enabled;
  }
  const bool set_changes = !was_enabled || differs<rrc_SRS_ResourceSet_t>(held, next, set_srs_set);
  const bool resource_changes =
      !was_enabled || ul_lost || differs<rrc_SRS_Resource_t>(held, next, set_srs_resource);
  if (!set_changes && !resource_changes) return false;
  auto& srs = setup(bwp.srs_Config);
  if (set_changes) set_srs_set(append(emplace(srs.srs_ResourceSetToAddModList)), next, faults);
  if (resource_changes) {
    set_srs_resource(append(emplace(srs.srs_ResourceToAddModList)), next, faults);
  }
  return true;
}

// --- Serving cell -----------------------------------------------------------------------------

struct CellChange {
  const CellConfig& cell;
  const UeL2Config* held;  // nullptr: the UE has no dedicated configuration of the cell
  const UeL2Config& next;
  bool ul_lost;       // SR, CSI and SRS resources are released
  bool activate_bwp;  // Cond SyncAndCellAdd
};

bool set_downlink_bwp(rrc_ServingCellConfig_t& out, const CellChange& change, Faults& faults) {
  const auto& [cell, held, next, ul_lost, activate_bwp] = change;
  auto bwp = asn1::make<rrc_BWP_DownlinkDedicated_t>();
  bool used = false;
  if (held != nullptr && (held->pdcch.coreset_id != next.pdcch.coreset_id ||
                          held->pdcch.search_space_id != next.pdcch.search_space_id)) {
    faults.report("pdcch", "the ids are fixed");
  }
  if (next.pdcch.coreset_id == 0 || next.pdcch.search_space_id == 0 ||
      next.pdcch.search_space_id == kRaSearchSpace ||
      next.pdcch.search_space_id == kFallbackSearchSpace) {
    faults.report("pdcch", "an id of the common configuration");
  }
  if (differs<rrc_PDCCH_Config_t>(
          held, next, [&cell = cell](auto& element, const UeL2Config& config, Faults& ignored) {
            set_pdcch(element, cell, config, true, ignored);
          })) {
    set_pdcch(setup(bwp->pdcch_Config), cell, next, held == nullptr, faults);
    used = true;
  }
  if (differs<rrc_PDSCH_Config_t>(
          held, next, [&cell = cell](auto& element, const UeL2Config& config, Faults& ignored) {
            set_pdsch(element, cell, config, nullptr, ignored);
          })) {
    set_pdsch(setup(bwp->pdsch_Config), cell, next, held, faults);
    used = true;
  }
  if (held == nullptr) {
    // Without it the UE would monitor the TRS, the source of the TCI state of CORESET 1
    // (TS 38.213 V17.14.0 5). Every UE can use the SSB (ssb-RLM, TS 38.306 V17.17.0 4.2.9).
    auto& monitoring = setup(bwp->radioLinkMonitoringConfig);
    auto& signal = append(emplace(monitoring.failureDetectionResourcesToAddModList));
    signal.radioLinkMonitoringRS_Id = 0;
    signal.purpose = rrc_RadioLinkMonitoringRS__purpose_rlf;
    choose(signal.detectionResource, rrc_RadioLinkMonitoringRS__detectionResource_PR_ssb_Index,
           signal.detectionResource.choice.ssb_Index) = 0;
    used = true;
  }
  return attach(std::move(bwp), out.initialDownlinkBWP, used);
}

bool set_uplink_config(rrc_ServingCellConfig_t& out, const CellChange& change, Faults& faults) {
  const auto& [cell, held, next, ul_lost, activate_bwp] = change;
  auto uplink = asn1::make<rrc_UplinkConfig_t>();
  auto bwp = asn1::make<rrc_BWP_UplinkDedicated_t>();
  bool bwp_used = set_pucch(*bwp, held, next, ul_lost, faults);
  if (differs<rrc_PUSCH_Config_t>(
          held, next, [&cell = cell](auto& element, const UeL2Config& config, Faults& ignored) {
            set_pusch(element, cell, config, nullptr, ignored);
          })) {
    set_pusch(setup(bwp->pusch_Config), cell, next, held, faults);
    bwp_used = true;
  }
  bwp_used |= set_srs(*bwp, held, next, ul_lost, faults);
  attach(std::move(bwp), uplink->initialUplinkBWP, bwp_used);
  if (activate_bwp) set(uplink->firstActiveUplinkBWP_Id, kInitialBwp);
  return attach(std::move(uplink), out.uplinkConfig, bwp_used || activate_bwp);
}

bool set_csi(rrc_ServingCellConfig_t& out, const CellChange& change, Faults& faults) {
  const auto& [cell, held, next, ul_lost, activate_bwp] = change;
  if (cell.phy.periodic_csi_rs.empty() && !next.csi.enabled) return false;
  auto csi = asn1::make<rrc_CSI_MeasConfig_t>();
  bool used = held == nullptr;
  // The UE has to know the CSI-RS also without a report: its PDSCH leaves them out
  // (TS 38.211 V17.11.0 7.3.1.5).
  if (held == nullptr && !cell.phy.periodic_csi_rs.empty()) set_csi_resources(*csi, cell, faults);
  const bool was_enabled = held != nullptr && held->csi.enabled;
  if (next.csi.enabled) {
    const auto fill = [&cell = cell](auto& element, const UeL2Config& config, Faults& ignored) {
      set_report(element, cell, config, ignored);
    };
    if (!was_enabled || ul_lost || differs<rrc_CSI_ReportConfig_t>(held, next, fill)) {
      set_report(append(emplace(csi->csi_ReportConfigToAddModList)), cell, next, faults);
      used = true;
    }
  } else if (was_enabled) {
    append(emplace(csi->csi_ReportConfigToReleaseList)) = kReport;
    used = true;
  }
  if (!used) return false;
  auto& choice = emplace(out.csi_MeasConfig);
  choice.present = rrc_SetupRelease_CSI_MeasConfig_PR_setup;
  choice.choice.setup = csi.release();
  return true;
}

bool set_serving_cell(rrc_SpCellConfig_t& out, const CellChange& change, Faults& faults) {
  auto cell = asn1::make<rrc_ServingCellConfig_t>();
  bool used = set_downlink_bwp(*cell, change, faults);
  if (change.activate_bwp) {
    set(cell->firstActiveDownlinkBWP_Id, kInitialBwp);
    used = true;
  }
  used |= set_uplink_config(*cell, change, faults);
  if (differs<rrc_PDSCH_ServingCellConfig_t>(change.held, change.next, set_pdsch_serving_cell)) {
    set_pdsch_serving_cell(setup(cell->pdsch_ServingCellConfig), change.next, faults);
    used = true;
  }
  used |= set_csi(*cell, change, faults);
  cell->tag_Id = kTag;
  return attach(std::move(cell), out.spCellConfigDedicated, used);
}

// The parts that a UE without a dedicated configuration needs; the bearers come on top.
void set_new_cell(rrc_CellGroupConfig_t& group, const CellConfig& cell, const UeL2Config& config,
                  Faults& faults) {
  set_mac(group, nullptr, config, faults);
  emplace(group.physicalCellGroupConfig).pdsch_HARQ_ACK_Codebook =
      rrc_PhysicalCellGroupConfig__pdsch_HARQ_ACK_Codebook_dynamic;
  set_serving_cell(
      emplace(group.spCellConfig),
      {.cell = cell, .held = nullptr, .next = config, .ul_lost = false, .activate_bwp = true},
      faults);
}

}  // namespace

void set_cell_group(rrc_CellGroupConfig_t& group, const CellConfig& cell, const UeL2Config& config,
                    Faults& faults) {
  group.cellGroupId = 0;
  if (config.channels.size() != 1 || config.channels[0].lcid != 1) {
    faults.report("channels", "RRCSetup sets up SRB1 alone");
  }
  set_bearers(group, {.held = nullptr, .next = config, .occasion = Occasion::Regular}, faults);
  set_new_cell(group, cell, config, faults);
}

bool set_cell_group(rrc_CellGroupConfig_t& group, const CellConfig& cell,
                    const Reconfiguration& message, Faults& faults) {
  group.cellGroupId = 0;
  const UeL2Config& held = *message.current.l2;
  const UeL2Config& next = *message.next.l2;
  bool used =
      set_bearers(group, {.held = &held, .next = next, .occasion = message.occasion}, faults);
  if (message.occasion == Occasion::AfterReestablishment) {
    set_new_cell(group, cell, next, faults);
    return true;
  }
  used |= set_mac(group, &held, next, faults);
  auto sp_cell = asn1::make<rrc_SpCellConfig_t>();
  const bool sync = message.occasion == Occasion::KeyRefresh;
  if (sync) {
    // Without spCellConfigCommon: the cell stays the same. Without dedicated preambles.
    auto& with_sync = emplace(sp_cell->reconfigurationWithSync);
    with_sync.newUE_Identity = message.refresh->c_rnti;
    with_sync.t304 = enumerated("refresh.t304_ms", kT304Ms, message.refresh->t304_ms, faults);
  }
  // The reset of MAC in a reconfiguration with sync ends the timeAlignmentTimer, and the UE
  // releases the UL resources before it applies the message (TS 38.321 V17.15.0 5.12, 5.2).
  const bool ul_lost = sync || message.occasion == Occasion::UlResourcesLost;
  const bool cell_changes = set_serving_cell(
      *sp_cell,
      {.cell = cell, .held = &held, .next = next, .ul_lost = ul_lost, .activate_bwp = sync},
      faults);
  used |= attach(std::move(sp_cell), group.spCellConfig, sync || cell_changes);
  return used;
}

}  // namespace gstack::ran::rrc
