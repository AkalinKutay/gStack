#include "ran/rrc/codec/radio_bearer.h"

#include <rrc_DRB-ToAddMod.h>
#include <rrc_DRB-ToAddModList.h>
#include <rrc_DRB-ToReleaseList.h>
#include <rrc_PDCP-Config.h>
#include <rrc_SDAP-Config.h>
#include <rrc_SRB-ToAddMod.h>
#include <rrc_SRB-ToAddModList.h>
#include <rrc_SecurityAlgorithmConfig.h>
#include <rrc_SecurityConfig.h>

#include <algorithm>
#include <span>

#include "ran/rrc/codec/tables.h"

// Conditions are those of TS 38.331 V17.18.0 6.3.2, RadioBearerConfig, PDCP-Config, SDAP-Config.
namespace gstack::ran::rrc {
namespace {

using asn1::append;
using asn1::choose;
using asn1::emplace;
using Occasion = Reconfiguration::Occasion;

const DrbConfig* find_drb(std::span<const DrbConfig> drbs, DrbId id) {
  const auto it =
      std::find_if(drbs.begin(), drbs.end(), [&](const DrbConfig& drb) { return drb.id == id; });
  return it == drbs.end() ? nullptr : &*it;
}
const LogicalChannelConfig* find_drb_channel(const UeL2Config& config, DrbId id) {
  const auto* const it = std::find_if(config.channels.begin(), config.channels.end(),
                                      [&](const auto& channel) { return channel.drb == id; });
  return it == config.channels.end() ? nullptr : it;
}
bool has_srb(const UeL2Config& config, Lcid srb) {
  return std::any_of(config.channels.begin(), config.channels.end(),
                     [&](const auto& channel) { return channel.drb == 0 && channel.lcid == srb; });
}

// What a message must not contain, whatever it changes
void check_drbs(const UeConfig& config, Faults& faults) {
  size_t n_channels = 0;
  for (const LogicalChannelConfig& channel : config.l2->channels) {
    if (channel.drb == 0) continue;
    ++n_channels;
    if (find_drb(config.drbs, channel.drb) == nullptr) {
      faults.report("drbs", "a channel has no DRB");
    }
  }
  if (n_channels != config.drbs.size()) faults.report("drbs", "not one for each channel");
  if (has_srb(*config.l2, 2) != !config.drbs.empty()) {
    faults.report("channels", "SRB2 comes with the first DRB and stays with the last (5.3.1.1)");
  }
  for (const DrbConfig& drb : config.drbs) {
    const LogicalChannelConfig* const channel = find_drb_channel(*config.l2, drb.id);
    const bool am = channel != nullptr && channel->rlc.mode == RlcConfig::Mode::Am;
    if (channel == nullptr || drb.pdcp.rlc_am != am || find_drb(config.drbs, drb.id) != &drb) {
      faults.report("drbs", "does not match its channel");
    }
    if (drb.pdcp.status_report_required && !am) {  // Cond Rlc-AM-UM
      faults.report("pdcp.status_report_required", "needs RLC AM");
    }
    const SdapConfig& sdap = drb.sdap;
    if (sdap.ul_header != drb.pdcp.sdap_ul_header || sdap.dl_header != drb.pdcp.sdap_dl_header) {
      faults.report("sdap", "the headers differ in PdcpConfig");
    }
    if (sdap.default_drb && !sdap.ul_header) {
      faults.report("sdap.ul_header", "a default DRB needs it");
    }
    if (sdap.qfi_mask == 0 || (!sdap.ul_header && (sdap.qfi_mask & (sdap.qfi_mask - 1)) != 0)) {
      faults.report("sdap.qfi_mask", "one flow, or several with an UL header");
    }
    for (const DrbConfig& other : config.drbs) {
      if (&other == &drb || other.session != drb.session) continue;
      if (other.cipher != drb.cipher || other.integrity != drb.integrity) {
        faults.report("drbs", "the DRBs of a session differ in security");
      }
      if ((other.sdap.qfi_mask & sdap.qfi_mask) != 0 ||
          (other.sdap.default_drb && sdap.default_drb)) {
        faults.report("sdap", "two DRBs of a session have the same flow or are the default");
      }
    }
  }
}

// --- PDCP -------------------------------------------------------------------------------------

// sn_sizes: Cond Setup1 and Setup2. All else is sent whenever the structure is, because the UE
// takes an absent t-Reordering for infinity and releases integrityProtection, statusReportRequired
// and cipheringDisabled if they are absent.
void set_pdcp(rrc_PDCP_Config_t& out, const DrbConfig& config, bool sn_sizes, Faults& faults) {
  const PdcpConfig& pdcp = config.pdcp;
  auto& drb = emplace(out.drb);
  set(drb.discardTimer, enumerated("pdcp.discard_ms", kDiscardMs, pdcp.discard_ms, faults));
  if (sn_sizes) {
    if (pdcp.sn_bits != 12 && pdcp.sn_bits != 18) faults.report("pdcp.sn_bits", "12 or 18");
    const bool longer = pdcp.sn_bits == 18;
    set(drb.pdcp_SN_SizeUL, longer ? rrc_PDCP_Config__drb__pdcp_SN_SizeUL_len18bits
                                   : rrc_PDCP_Config__drb__pdcp_SN_SizeUL_len12bits);
    set(drb.pdcp_SN_SizeDL, longer ? rrc_PDCP_Config__drb__pdcp_SN_SizeDL_len18bits
                                   : rrc_PDCP_Config__drb__pdcp_SN_SizeDL_len12bits);
  }
  auto& compression = drb.headerCompression;
  if (pdcp.rohc_max_cid == 0) {
    compression.present = rrc_PDCP_Config__drb__headerCompression_PR_notUsed;
  } else {
    auto& rohc = choose(compression, rrc_PDCP_Config__drb__headerCompression_PR_rohc,
                        compression.choice.rohc);
    if (pdcp.rohc_max_cid != 15) set(rohc.maxCID, pdcp.rohc_max_cid);  // DEFAULT 15
    rohc.profiles.profile0x0001 = pdcp.rohc_rtp ? 1 : 0;
    rohc.profiles.profile0x0002 = pdcp.rohc_udp ? 1 : 0;
  }
  if (config.integrity) {
    set(drb.integrityProtection, rrc_PDCP_Config__drb__integrityProtection_enabled);
  }
  if (pdcp.status_report_required) {
    set(drb.statusReportRequired, rrc_PDCP_Config__drb__statusReportRequired_true);
  }
  if (pdcp.t_reordering_ms != kInf16) {
    set(out.t_Reordering,
        enumerated("pdcp.t_reordering_ms", kReorderingMs, pdcp.t_reordering_ms, faults));
  }
  if (!config.cipher) {
    set(emplace(out.ext1).cipheringDisabled, rrc_PDCP_Config__ext1__cipheringDisabled_true);
  }
}
bool same_compression(const PdcpConfig& a, const PdcpConfig& b) {
  if (a.rohc_max_cid == 0 && b.rohc_max_cid == 0) return true;
  return a.rohc_max_cid == b.rohc_max_cid && a.rohc_rtp == b.rohc_rtp && a.rohc_udp == b.rohc_udp;
}
bool same_pdcp(const PdcpConfig& a, const PdcpConfig& b) {
  return a.discard_ms == b.discard_ms && a.t_reordering_ms == b.t_reordering_ms &&
         a.status_report_required == b.status_report_required && same_compression(a, b);
}

// --- SDAP -------------------------------------------------------------------------------------

template <class List>
void add_flows(List*& list, uint64_t mask) {
  if (mask == 0) return;
  emplace(list);
  for (long qfi = 0; qfi < 64; ++qfi) {
    if ((mask >> qfi & 1) != 0) append(*list) = qfi;
  }
}
void set_sdap(rrc_DRB_ToAddMod_t& out, const DrbConfig& config, uint64_t add, uint64_t remove) {
  auto& association = emplace(out.cnAssociation);
  auto& sdap = choose(association, rrc_DRB_ToAddMod__cnAssociation_PR_sdap_Config,
                      association.choice.sdap_Config);
  sdap.pdu_Session = config.session;
  sdap.sdap_HeaderDL = config.sdap.dl_header ? rrc_SDAP_Config__sdap_HeaderDL_present
                                             : rrc_SDAP_Config__sdap_HeaderDL_absent;
  sdap.sdap_HeaderUL = config.sdap.ul_header ? rrc_SDAP_Config__sdap_HeaderUL_present
                                             : rrc_SDAP_Config__sdap_HeaderUL_absent;
  sdap.defaultDRB = config.sdap.default_drb ? 1 : 0;
  add_flows(sdap.mappedQoS_FlowsToAdd, add);
  add_flows(sdap.mappedQoS_FlowsToRelease, remove);
}

// --- Bearers ----------------------------------------------------------------------------------

bool set_drb(rrc_DRB_ToAddMod_t& out, const DrbConfig& drb, const Reconfiguration& message,
             Faults& faults) {
  out.drb_Identity = drb.id;
  const DrbConfig* const held = find_drb(message.current.drbs, drb.id);
  if (held == nullptr) {
    set_sdap(out, drb, drb.sdap.qfi_mask, 0);  // Cond DRBSetup
    set_pdcp(emplace(out.pdcp_Config), drb, true, faults);
    return true;
  }
  if (held->session != drb.session || held->pdcp.sn_bits != drb.pdcp.sn_bits ||
      held->cipher != drb.cipher || held->integrity != drb.integrity ||
      held->sdap.ul_header != drb.sdap.ul_header || held->sdap.dl_header != drb.sdap.dl_header) {
    faults.report("drbs", "session, SN size, security and SDAP headers are fixed at the setup");
  }
  const bool reestablish = message.occasion == Occasion::AfterReestablishment ||
                           message.occasion == Occasion::KeyRefresh;
  if (!reestablish && !same_compression(held->pdcp, drb.pdcp)) {
    faults.report("pdcp.rohc", "changes only if PDCP is re-established");
  }
  if (reestablish) set(out.reestablishPDCP, rrc_DRB_ToAddMod__reestablishPDCP_true);

  // A flow that moves to another DRB is named only there (mappedQoS-FlowsToAdd).
  uint64_t moved = 0;
  for (const DrbConfig& other : message.next.drbs) {
    if (other.id != drb.id && other.session == drb.session) moved |= other.sdap.qfi_mask;
  }
  const uint64_t add = drb.sdap.qfi_mask & ~held->sdap.qfi_mask;
  const uint64_t remove = held->sdap.qfi_mask & ~drb.sdap.qfi_mask & ~moved;
  const bool sdap = add != 0 || remove != 0 || held->sdap.default_drb != drb.sdap.default_drb;
  if (sdap) set_sdap(out, drb, add, remove);
  const bool pdcp = !same_pdcp(held->pdcp, drb.pdcp);
  if (pdcp) set_pdcp(emplace(out.pdcp_Config), drb, false, faults);
  return reestablish || sdap || pdcp;
}

}  // namespace

bool set_radio_bearers(rrc_RadioBearerConfig_t& bearers, const Reconfiguration& message,
                       Faults& faults) {
  check_drbs(message.next, faults);
  bool used = false;
  bool new_bearer = false;

  // PDCP of an SRB has nothing to configure: the default of 9.2.1 holds without pdcp-Config.
  for (const Lcid srb : {Lcid{1}, Lcid{2}}) {
    const bool held = has_srb(*message.current.l2, srb);
    if (!has_srb(*message.next.l2, srb)) {
      if (srb == 1) faults.report("channels", "SRB1 is missing");
      continue;
    }
    // After a re-establishment the UE itself has re-established SRB1.
    const bool reestablish =
        held && (message.occasion == Occasion::KeyRefresh ||
                 (message.occasion == Occasion::AfterReestablishment && srb != 1));
    if (held && !reestablish) continue;
    if (bearers.srb_ToAddModList == nullptr) emplace(bearers.srb_ToAddModList);
    auto& item = append(*bearers.srb_ToAddModList);
    item.srb_Identity = srb;
    if (reestablish) set(item.reestablishPDCP, rrc_SRB_ToAddMod__reestablishPDCP_true);
    new_bearer |= !held;
    used = true;
  }

  for (const DrbConfig& drb : message.next.drbs) {
    auto item = asn1::make<rrc_DRB_ToAddMod_t>();
    if (!set_drb(*item, drb, message, faults)) continue;
    if (bearers.drb_ToAddModList == nullptr) emplace(bearers.drb_ToAddModList);
    asn1::detail::append(&bearers.drb_ToAddModList->list, item.get());
    static_cast<void>(item.release());
    new_bearer |= find_drb(message.current.drbs, drb.id) == nullptr;
    used = true;
  }
  for (const DrbConfig& drb : message.current.drbs) {
    if (find_drb(message.next.drbs, drb.id) != nullptr) continue;
    if (bearers.drb_ToReleaseList == nullptr) emplace(bearers.drb_ToReleaseList);
    append(*bearers.drb_ToReleaseList) = drb.id;
    used = true;
  }

  if (new_bearer) {  // Cond RBTermChange, RBTermChange1
    auto& security = emplace(bearers.securityConfig);
    auto& algorithms = emplace(security.securityAlgorithmConfig);
    algorithms.cipheringAlgorithm = static_cast<long>(message.security.nea);
    set(algorithms.integrityProtAlgorithm, static_cast<long>(message.security.nia));
    set(security.keyToUse, rrc_SecurityConfig__keyToUse_master);
  }
  return used;
}

}  // namespace gstack::ran::rrc
