#include "ran/rrc/ue/l2_config.h"

#include <algorithm>
#include <array>

namespace gstack::ran::rrc {
namespace {

LogicalChannelConfig srb_channel(Lcid lcid, uint16_t epoch) {
  LogicalChannelConfig channel{};
  channel.lcid = lcid;
  channel.epoch = epoch;
  // TS 38.331 V17.18.0 9.2.1
  channel.rlc = {.mode = RlcConfig::Mode::Am,
                 .sn_bits = 12,
                 .t_poll_retransmit_ms = 45,
                 .poll_pdu = kInf16,
                 .poll_byte = kInf32,
                 .max_retx_threshold = 8,
                 .t_reassembly_ms = 35,
                 .t_status_prohibit_ms = 0,
                 .discard_ms = 0};
  channel.priority = lcid == 1 ? 1 : 3;
  channel.lcg = 0;
  channel.pbr_kbyte_s = kInf32;
  channel.bsd_ms = 5;  // without a meaning for an infinite rate
  return channel;
}

// ran-protocols.md 2.13. u = 6 q + g: the UEs of a group g share the symbols 2g and 2g + 1.
PucchConfig pucch_config(const CellConfig& cell, uint8_t u) {
  const auto last = static_cast<uint16_t>(cell.phy.carrier_n_rb - 1);
  const auto symbol = static_cast<uint8_t>(2 * (u % 6));
  const auto sr_shift = static_cast<uint8_t>(4 * (u / 6 / 2));
  PucchConfig pucch{};
  pucch.pucch_index = u;
  const auto add = [&](uint8_t format, uint16_t first, uint16_t second, uint8_t shift) {
    pucch.resources.push_back({.id = static_cast<uint8_t>(pucch.resources.size()),
                               .format = format,
                               .start_rb = first,
                               .second_hop_rb = second,
                               .start_symbol = symbol,
                               .n_symbols = 2,
                               .n_rb = static_cast<uint8_t>(format == 2 ? 2 : 1),
                               .initial_cyclic_shift = shift});
  };
  const auto before_last = [&](uint16_t n) { return static_cast<uint16_t>(last - n); };
  add(0, 0, last, sr_shift);     // A: SR
  add(0, last, 0, 0);            // B
  add(0, 1, before_last(1), 0);  // C
  add(0, before_last(1), 1, 0);  // D
  add(2, 2, before_last(3), 0);  // E: also CSI
  add(2, before_last(3), 2, 0);  // F
  for (uint8_t id = 1; id <= 3; ++id) pucch.set0.push_back(id);
  for (uint8_t id = 4; id <= 5; ++id) pucch.set1.push_back(id);
  pucch.f2_max_code_rate_x100 = 25;
  pucch.simultaneous_harq_csi = true;
  for (uint8_t k1 = 1; k1 <= 8; ++k1) pucch.dl_data_to_ul_ack.push_back(k1);  // 2.2
  return pucch;
}

void set_tables(UeL2Config& config, bool pdsch_256qam, bool pusch_256qam) {
  config.pdsch.mcs_table = config.csi.cqi_table = pdsch_256qam ? McsTable::Qam256 : McsTable::Qam64;
  config.pusch.mcs_table = pusch_256qam ? McsTable::Qam256 : McsTable::Qam64;
}

}  // namespace

UeL2Config make_setup_config(const CellConfig& cell, uint8_t pucch_index, uint16_t srb1_epoch) {
  GSTACK_ASSERT(pucch_index <= kMaxPucchIndex);
  const uint16_t pci = cell.phy.phys_cell_id;
  const uint8_t q = pucch_index / 6;
  UeL2Config config{};
  // ran-protocols.md 2.8, 2.10; no DRX (2.11)
  config.sched.ambr_dl = config.sched.ambr_ul = UINT64_MAX;  // no DRB to apply it to
  config.sched.time_alignment_ms = cell.time_alignment_ms;
  config.sched.bsr_periodic_ms = 10;
  config.sched.bsr_retx_ms = 80;
  config.sched.phr_periodic_ms = 100;
  config.sched.phr_prohibit_ms = 20;
  config.sched.phr_change_db = 3;
  config.harq = {.dl_processes = 16, .ul_processes = 16, .max_tx = 4};
  config.channels.push_back(srb_channel(1, srb1_epoch));

  // 2.4: CORESET 1 has all whole groups of 6 RBs. The groups are counted from CRB 0, on which the
  // carrier starts (6.1).
  const unsigned n_groups = cell.phy.carrier_n_rb / 6U;
  config.pdcch.coreset_id = 1;
  config.pdcch.search_space_id = 2;
  config.pdcch.coreset_rb_bitmap = ((uint64_t{1} << n_groups) - 1) << (45 - n_groups);
  config.pdcch.coreset_symbols = 1;
  config.pdcch.candidates = {0, 2, 2, 1, 0};
  config.pdcch.dmrs_scrambling_id = pci;

  config.pdsch = {.mcs_table = McsTable::Qam64,
                  .max_mimo_layers = 1,
                  .dmrs_type = 1,
                  .dmrs_additional_pos = 1,
                  .dmrs_scrambling_id = pci,
                  .data_scrambling_id = pci,
                  .alloc = cell.pdsch_alloc};
  config.pusch = {.mcs_table = McsTable::Qam64,
                  .dmrs_type = 1,
                  .dmrs_additional_pos = 1,
                  .dmrs_scrambling_id = pci,
                  .data_scrambling_id = pci,
                  .alloc = cell.pusch_alloc,
                  // What a UE uses if it is not told (TS 38.331 V17.18.0 6.3.2, BetaOffsets)
                  .beta_offset_harq = {11, 11, 11},
                  .beta_offset_csi1 = {13, 13},
                  .alpha_scaling = 3,  // no limit to the REs of the UCI
                  .p0_ue_db = 0,
                  .alpha_x10 = 10,
                  .delta_mcs = false};
  config.pucch = pucch_config(cell, pucch_index);

  constexpr std::array<uint8_t, 8> kCsiOffsets{8, 9, 18, 19, 28, 29, 38, 39};
  config.sr = {.enabled = true,
               .pucch_resource = 0,
               .period_slots = 10,
               .offset_slots = static_cast<uint16_t>(8 + q % 2),
               .prohibit_ms = 0,
               .trans_max = 64};
  config.csi = {.enabled = true,
                .pucch_resource = 4,
                .period_slots = 40,
                .offset_slots = kCsiOffsets[q],
                .cqi_table = McsTable::Qam64};
  config.srs = {.enabled = true,
                .symbol = 13,
                .comb = 2,
                .comb_offset = static_cast<uint8_t>(pucch_index / 4 % 2),
                .cyclic_shift = static_cast<uint8_t>(pucch_index / 8),
                .c_srs = static_cast<uint8_t>(cell.phy.carrier_n_rb < 104 ? 13 : 25),
                .b_srs = 0,
                .period_slots = 40,
                .offset_slots = static_cast<uint16_t>(7 + 10 * (pucch_index % 4)),
                .sequence_id = pci,
                .p0_dbm = cell.p0_nominal_pusch_dbm,
                .alpha_x10 = 10};
  return config;
}

UeL2Config make_config(const UeL2Config& present, const std::optional<UeCapabilities>& capabilities,
                       const Bearers& bearers, std::optional<uint16_t> srb2_epoch,
                       const std::optional<Ambr>& ue_ambr) {
  UeL2Config config = present;
  if (capabilities) set_tables(config, capabilities->pdsch_256qam, capabilities->pusch_256qam);
  const uint16_t srb1_epoch = present.channels[0].epoch;
  config.channels.clear();
  config.channels.push_back(srb_channel(1, srb1_epoch));
  if (srb2_epoch) config.channels.push_back(srb_channel(2, *srb2_epoch));
  for (const Drb& drb : bearers.drbs) config.channels.push_back(channel_of(drb));

  // 2.4.1: min(sum of the Session-AMBRs, UE-AMBR). A session without a Session-AMBR has no flow
  // that it would hold for.
  Ambr sessions{0, 0};
  bool limited = false;
  config.sched.integrity_max_kbps_ul = 0;
  for (const Session& session : bearers.sessions) {
    if (session.ambr) {
      sessions.dl += session.ambr->dl;
      sessions.ul += session.ambr->ul;
      limited = true;
    }
    // The limit is one of the UE, for all its DRBs with integrity protection together (6.7).
    if (session.integrity && session.max_integrity_kbps_ul != 0) {
      const uint32_t other = config.sched.integrity_max_kbps_ul;
      config.sched.integrity_max_kbps_ul = other == 0
                                               ? session.max_integrity_kbps_ul
                                               : std::min(other, session.max_integrity_kbps_ul);
    }
  }
  if (!limited) sessions = {UINT64_MAX, UINT64_MAX};
  config.sched.ambr_dl = ue_ambr ? std::min(sessions.dl, ue_ambr->dl) : sessions.dl;
  config.sched.ambr_ul = ue_ambr ? std::min(sessions.ul, ue_ambr->ul) : sessions.ul;
  return config;
}

}  // namespace gstack::ran::rrc
