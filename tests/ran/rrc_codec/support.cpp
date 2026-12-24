#include "tests/ran/rrc_codec/support.h"

#include <charconv>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <system_error>

#include "ran/rrc/codec/downlink.h"

namespace gstack::ran::rrc::test {

Bytes vector_octets(const std::string& file, const std::string& name) {
  std::ifstream in(std::string(GSTACK_VECTORS_DIR) + "/rrc/" + file);
  std::string line;
  while (std::getline(in, line)) {
    std::istringstream fields(line);
    std::string found;
    std::string type;
    std::string hex;
    fields >> found >> type >> hex;
    if (found != name) continue;
    if (hex.empty() || hex.size() % 2 != 0) throw std::runtime_error(name + ": damaged");
    Bytes octets(hex.size() / 2);
    for (size_t i = 0; i < octets.size(); ++i) {
      const char* digits = hex.data() + 2 * i;
      const auto [end, error] = std::from_chars(digits, digits + 2, octets[i], 16);
      if (error != std::errc{} || end != digits + 2) throw std::runtime_error(name + ": not hex");
    }
    return octets;
  }
  throw std::runtime_error("no vector " + name + " in " + file);
}

CellConfig make_test_cell(uint16_t bandwidth_mhz) {
  CellSettings settings;
  settings.bandwidth_mhz = bandwidth_mhz;
  settings.dl_carrier_center_arfcn = 632628;
  settings.gscn = 7839;
  settings.coreset0_index = 12;
  settings.phys_cell_id = 1;
  settings.plmn = {.mcc = 1, .mnc = 1, .mnc_digits = 2};
  settings.tac = 1;
  settings.nr_cell_identity = 1U << 14 | 1;
  settings.slices.push_back({.sst = 1, .has_sd = false, .sd = 0});
  settings.tx_power_dbm = 0;
  return make_cell(settings).value();
}

UeL2Config make_test_ue(const CellConfig& cell) {
  const uint16_t n_rb = cell.phy.carrier_n_rb;
  const auto last = static_cast<uint16_t>(n_rb - 1);
  UeL2Config ue{};
  ue.sched.time_alignment_ms = 10240;
  ue.sched.bsr_periodic_ms = 10;
  ue.sched.bsr_retx_ms = 80;
  ue.sched.phr_periodic_ms = 100;
  ue.sched.phr_prohibit_ms = 20;
  ue.sched.phr_change_db = 3;
  ue.harq = {.dl_processes = 16, .ul_processes = 16, .max_tx = 4};
  ue.channels.push_back(srb(1));

  ue.pdcch.coreset_id = 1;
  ue.pdcch.search_space_id = 2;
  const unsigned n_groups = n_rb / 6U;
  ue.pdcch.coreset_rb_bitmap = ((uint64_t{1} << n_groups) - 1) << (45 - n_groups);
  ue.pdcch.coreset_symbols = 1;
  ue.pdcch.candidates = {0, 2, 2, 1, 0};
  ue.pdcch.dmrs_scrambling_id = 11;

  ue.pdsch = {.mcs_table = McsTable::Qam64,
              .max_mimo_layers = 1,
              .dmrs_type = 1,
              .dmrs_additional_pos = 1,
              .dmrs_scrambling_id = 12,
              .data_scrambling_id = 13,
              .alloc = cell.pdsch_alloc};
  ue.pusch = {.mcs_table = McsTable::Qam64,
              .dmrs_type = 1,
              .dmrs_additional_pos = 1,
              .dmrs_scrambling_id = 14,
              .data_scrambling_id = 15,
              .alloc = cell.pusch_alloc,
              .beta_offset_harq = {9, 7, 5},
              .beta_offset_csi1 = {6, 8},
              .alpha_scaling = 2,
              .p0_ue_db = 4,
              .alpha_x10 = 8,
              .delta_mcs = true};

  // The table of 2.13 for g = 1, q = 2
  const auto add = [&](uint8_t id, uint8_t format, uint16_t first, uint16_t second, uint8_t shift) {
    ue.pucch.resources.push_back({.id = id,
                                  .format = format,
                                  .start_rb = first,
                                  .second_hop_rb = second,
                                  .start_symbol = 2,
                                  .n_symbols = 2,
                                  .n_rb = static_cast<uint8_t>(format == 2 ? 2 : 1),
                                  .initial_cyclic_shift = shift});
  };
  add(0, 0, 0, last, 4);
  add(1, 0, last, 0, 0);
  add(2, 0, 1, static_cast<uint16_t>(last - 1), 0);
  add(3, 0, static_cast<uint16_t>(last - 1), 1, 0);
  add(4, 2, 2, static_cast<uint16_t>(last - 3), 0);
  add(5, 2, static_cast<uint16_t>(last - 3), 2, 0);
  ue.pucch.pucch_index = 13;
  for (uint8_t id = 1; id <= 3; ++id) ue.pucch.set0.push_back(id);
  for (uint8_t id = 4; id <= 5; ++id) ue.pucch.set1.push_back(id);
  ue.pucch.f2_max_code_rate_x100 = 25;
  ue.pucch.simultaneous_harq_csi = true;
  for (uint8_t k1 = 1; k1 <= 8; ++k1) ue.pucch.dl_data_to_ul_ack.push_back(k1);
  ue.pucch.p0_ue_db = -3;
  ue.pucch.delta_f0_db = -1;
  ue.pucch.delta_f2_db = 2;

  ue.sr = {.enabled = true,
           .pucch_resource = 0,
           .period_slots = 10,
           .offset_slots = 8,
           .prohibit_ms = 0,
           .trans_max = 64};
  ue.csi = {.enabled = true,
            .pucch_resource = 4,
            .period_slots = 40,
            .offset_slots = 18,
            .cqi_table = McsTable::Qam64};
  ue.srs = {.enabled = true,
            .symbol = 13,
            .comb = 2,
            .comb_offset = 1,
            .cyclic_shift = 3,
            .c_srs = static_cast<uint8_t>(n_rb == 51 ? 13 : 25),
            .b_srs = 0,
            .period_slots = 40,
            .offset_slots = 17,
            .sequence_id = 16,
            .p0_dbm = -98,
            .alpha_x10 = 9};
  return ue;
}

LogicalChannelConfig srb(Lcid lcid) {
  LogicalChannelConfig channel{};
  channel.lcid = lcid;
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
  channel.bsd_ms = 5;
  return channel;
}
LogicalChannelConfig data_channel(DrbId drb) {
  LogicalChannelConfig channel{};
  channel.lcid = drb_lcid(drb);
  channel.drb = drb;
  channel.rlc = {.mode = RlcConfig::Mode::Am,
                 .sn_bits = 18,
                 .t_poll_retransmit_ms = 45,
                 .poll_pdu = 64,
                 .poll_byte = 500'000,
                 .max_retx_threshold = 32,
                 .t_reassembly_ms = 35,
                 .t_status_prohibit_ms = 10,
                 .discard_ms = 0};
  channel.priority = 12;
  channel.lcg = 4;
  channel.pbr_kbyte_s = 8;
  channel.bsd_ms = 100;
  return channel;
}
LogicalChannelConfig voice_channel(DrbId drb) {
  LogicalChannelConfig channel{};
  channel.lcid = drb_lcid(drb);
  channel.drb = drb;
  channel.rlc.mode = RlcConfig::Mode::Um;
  channel.rlc.sn_bits = 6;
  channel.rlc.t_reassembly_ms = 35;
  channel.rlc.discard_ms = 75;
  channel.priority = 5;
  channel.lcg = 2;
  channel.pbr_kbyte_s = 8;
  channel.bsd_ms = 100;
  return channel;
}

DrbConfig data_drb(DrbId drb, PduSessionId session, uint64_t qfi_mask, bool default_drb) {
  DrbConfig config{};
  config.id = drb;
  config.session = session;
  config.pdcp = {.sn_bits = 18,
                 .rlc_am = true,
                 .status_report_required = true,
                 .discard_ms = 150,
                 .t_reordering_ms = 80,
                 .rohc_max_cid = 0,
                 .rohc_rtp = false,
                 .rohc_udp = false,
                 .sdap_ul_header = true,
                 .sdap_dl_header = false};
  config.sdap = {
      .default_drb = default_drb, .ul_header = true, .dl_header = false, .qfi_mask = qfi_mask};
  config.cipher = true;
  config.integrity = false;
  return config;
}
DrbConfig voice_drb(DrbId drb, PduSessionId session, Qfi qfi) {
  DrbConfig config{};
  config.id = drb;
  config.session = session;
  config.pdcp = {.sn_bits = 12,
                 .rlc_am = false,
                 .status_report_required = false,
                 .discard_ms = 75,
                 .t_reordering_ms = 40,
                 .rohc_max_cid = 7,
                 .rohc_rtp = true,
                 .rohc_udp = true,
                 .sdap_ul_header = false,
                 .sdap_dl_header = false};
  config.sdap = {
      .default_drb = false, .ul_header = false, .dl_header = false, .qfi_mask = uint64_t{1} << qfi};
  config.cipher = false;
  config.integrity = true;
  return config;
}

void Change::connect() {
  for (UeL2Config* const l2 : {&l2_before, &l2_after}) {
    l2->channels.push_back(srb(2));
    l2->channels.push_back(data_channel(1));
    l2->pdsch.mcs_table = l2->pusch.mcs_table = l2->csi.cqi_table = McsTable::Qam256;
  }
  drbs_before = drbs_after = {data_drb(1, 1, 1U << 9, true)};
}

Reconfiguration Change::message(uint8_t transaction) const {
  Reconfiguration message{};
  message.occasion = occasion;
  message.transaction = transaction;
  message.current = {.l2 = &l2_before, .drbs = drbs_before};
  message.next = {.l2 = &l2_after, .drbs = drbs_after};
  message.security = {.nea = NeaId::Nea2, .nia = NiaId::Nia2};
  message.refresh = refresh;
  message.nas = nas;
  return message;
}
Result<Bytes> Change::encode(uint8_t transaction) const {
  return encode_reconfiguration(cell, message(transaction));
}

}  // namespace gstack::ran::rrc::test
