#include "tests/ran/grid/test_cell.h"

#include <array>

namespace gstack::ran::test {

CellConfig make_test_cell(const CellChoice& choice) {
  const bool wide = choice.n_rb == 106;
  CellConfig cell{};
  phy::ConfigRequest& phy = cell.phy;
  phy.phys_cell_id = choice.phys_cell_id;
  phy.dl_carrier_center_arfcn = phy.ul_carrier_center_arfcn = 632628;
  phy.dl_point_a_arfcn = phy.ul_point_a_arfcn = wide ? 631356 : 632016;  // 6.1
  // First CRB of the SSB and k_SSB: the example cells of 6.1, and the same ones with the SSB half
  // an RB higher (20 MHz) or lower (40 MHz), which is off the raster but not another case here.
  const uint32_t c = wide ? 43 : 16;
  phy.ssb.k_ssb = choice.ssb_on_rb ? 0 : 12;
  phy.ssb.offset_to_point_a = static_cast<uint16_t>(2 * c);
  phy.ssb_arfcn = phy.dl_point_a_arfcn + 240 + 24 * c + phy.ssb.k_ssb;
  phy.ssb.period_ms = 20;
  phy.ssb.position_bitmap = 0x80;
  phy.offset_to_carrier = 0;
  phy.carrier_n_rb = choice.n_rb;
  phy.scs_mu = 1;
  phy.fft_size = wide ? 1536 : 768;
  phy.sample_rate_hz = 30'000U * phy.fft_size;
  phy.n_tx = phy.n_rx = 1;
  phy.n_ta_offset_tc = 25600;
  phy.dl_lead_slots = 2;
  phy.dmrs_type_a_position = 2;
  phy.tdd = {.period_slots = 10, .dl_slots = 7, .dl_symbols = 6, .ul_slots = 2, .ul_symbols = 4};
  phy.prach = {.config_index = 100,
               .format = phy::kPrachFormatA2,
               .zcz_config = 14,
               .n_fdm = 1,
               .restricted_set = phy::kUnrestrictedSet,
               .scs_mu = 1,
               .root_sequence_index = 1,
               .freq_start_crb = 4};
  phy.max_ue = kMaxUe;
  phy.ul_harq_processes = kMaxHarq;
  phy.ldpc_max_iterations = 8;

  // TRS in slots 11 and 12, the resource for CQI and its CSI-IM in slot 11 (phy.md 2.4)
  const auto add = [&](uint16_t slot, uint8_t type, uint8_t row, uint16_t freq_bitmap, uint8_t l0,
                       uint8_t cdm_type, uint8_t density) {
    phy::PeriodicCsiRs csi_rs{};
    csi_rs.period_slots = 40;
    csi_rs.offset_slots = slot;
    csi_rs.pdu.n_rb = choice.n_rb;
    csi_rs.pdu.type = type;
    csi_rs.pdu.row = row;
    csi_rs.pdu.freq_bitmap = freq_bitmap;
    csi_rs.pdu.l0 = l0;
    csi_rs.pdu.cdm_type = cdm_type;
    csi_rs.pdu.density = density;
    phy.periodic_csi_rs.push_back(csi_rs);
  };
  for (const uint16_t slot : {uint16_t{11}, uint16_t{12}}) {
    for (const uint8_t symbol : {uint8_t{4}, uint8_t{8}}) {
      add(slot, phy::kCsiRsTracking, 1, 1, symbol, phy::kCdmNone, phy::kDensityThree);
    }
  }
  cell.trs_count = 4;
  add(11, phy::kCsiRsNonZeroPower, 2, 1, 12, phy::kCdmNone, phy::kDensityOne);
  add(11, phy::kCsiRsZeroPower, 4, 2, 12, phy::kCdmFd2, phy::kDensityOne);

  cell.band = 78;
  cell.coreset0_index = 12;
  cell.coreset0_n_rb = 48;
  cell.coreset0_start_rb = static_cast<uint16_t>(c - 16);
  cell.search_space_zero = 0;
  cell.css_al4_candidates = cell.css_al8_candidates = 1;
  cell.pdsch_alloc.push_back({.k = 0, .start_symbol = 1, .n_symbols = 13});
  cell.pdsch_alloc.push_back({.k = 0, .start_symbol = 1, .n_symbols = 5});
  for (uint8_t k2 = 1; k2 <= 8; ++k2) {
    cell.pusch_alloc.push_back({.k = k2, .start_symbol = 0, .n_symbols = 14});
  }
  cell.pucch_resource_common = 1;
  cell.ra_response_window_slots = 20;
  cell.ra_contention_resolution_ms = 64;
  cell.time_alignment_ms = 10240;
  return cell;
}

UeL2Config make_test_ue(const CellConfig& cell, uint8_t u) {
  const uint16_t n = cell.phy.carrier_n_rb;
  const auto g = static_cast<uint8_t>(u % 6);
  const auto q = static_cast<uint8_t>(u / 6);
  UeL2Config ue{};
  ue.harq = {.dl_processes = 16, .ul_processes = 16, .max_tx = 4};

  ue.pdcch.coreset_id = 1;
  ue.pdcch.search_space_id = 2;
  // All whole groups of 6 RBs; the first one has the highest of 45 bits.
  const uint32_t n_groups = n / 6U;
  ue.pdcch.coreset_rb_bitmap = ((uint64_t{1} << n_groups) - 1) << (45 - n_groups);
  ue.pdcch.coreset_symbols = 1;
  ue.pdcch.candidates = {0, 2, 2, 1, 0};
  ue.pdcch.dmrs_scrambling_id = 77;

  const TimeAlloc whole{.k = 0, .start_symbol = 1, .n_symbols = 13};
  const TimeAlloc special{.k = 0, .start_symbol = 1, .n_symbols = 5};
  ue.pdsch.mcs_table = McsTable::Qam256;
  ue.pdsch.max_mimo_layers = 1;
  ue.pdsch.dmrs_type = 1;
  ue.pdsch.dmrs_additional_pos = 1;
  ue.pdsch.dmrs_scrambling_id = ue.pdsch.data_scrambling_id = cell.phy.phys_cell_id;
  ue.pdsch.alloc.push_back(u % 2 == 0 ? whole : special);
  ue.pdsch.alloc.push_back(u % 2 == 0 ? special : whole);

  ue.pusch.mcs_table = McsTable::Qam64;
  ue.pusch.dmrs_type = 1;
  ue.pusch.dmrs_additional_pos = 1;
  ue.pusch.dmrs_scrambling_id = ue.pusch.data_scrambling_id =
      static_cast<uint16_t>(cell.phy.phys_cell_id + 100);
  for (uint8_t i = 0; i < 8; ++i) {
    const auto k2 = static_cast<uint8_t>(u % 2 == 0 ? i + 1 : 8 - i);
    if (u % 4 != 3 || k2 <= 4) {
      ue.pusch.alloc.push_back({.k = k2, .start_symbol = 0, .n_symbols = 14});
    }
  }
  ue.pusch.beta_offset_harq = {9, 6, 6};
  ue.pusch.beta_offset_csi1 = {13, 13};
  ue.pusch.alpha_scaling = 3;

  // The tables of 2.13
  const auto symbol = static_cast<uint8_t>(2 * g);
  const auto last = [n](int from_end) { return static_cast<uint16_t>(n - from_end); };
  const std::array<PucchResource, 6> resources = {{
      {0, 0, 0, last(1), symbol, 2, 1, static_cast<uint8_t>(4 * (q / 2))},
      {1, 0, last(1), 0, symbol, 2, 1, 0},
      {2, 0, 1, last(2), symbol, 2, 1, 0},
      {3, 0, last(2), 1, symbol, 2, 1, 0},
      {4, 2, 2, last(4), symbol, 2, 2, 0},
      {5, 2, last(4), 2, symbol, 2, 2, 0},
  }};
  ue.pucch.pucch_index = u;
  for (const PucchResource& resource : resources) {
    ue.pucch.resources.push_back(resource);
  }
  for (uint8_t id = 1; id <= 3; ++id) ue.pucch.set0.push_back(id);
  for (uint8_t id = 4; id <= 5; ++id) ue.pucch.set1.push_back(id);
  ue.pucch.f2_max_code_rate_x100 = 25;
  ue.pucch.simultaneous_harq_csi = true;
  for (uint8_t k1 = 1; k1 <= 8; ++k1) ue.pucch.dl_data_to_ul_ack.push_back(k1);
  ue.sr = {.enabled = true,
           .pucch_resource = 0,
           .period_slots = 10,
           .offset_slots = static_cast<uint16_t>(8 + q % 2),
           .prohibit_ms = 0,
           .trans_max = 64};
  constexpr std::array<uint16_t, 8> kCsiOffsets = {8, 9, 18, 19, 28, 29, 38, 39};
  ue.csi = {.enabled = true,
            .pucch_resource = 4,
            .period_slots = 40,
            .offset_slots = kCsiOffsets[q],
            .cqi_table = McsTable::Qam256};
  constexpr std::array<uint16_t, 4> kSrsOffsets = {7, 17, 27, 37};
  ue.srs = {.enabled = true,
            .symbol = 13,
            .comb = 2,
            .comb_offset = static_cast<uint8_t>(u / 4 % 2),
            .cyclic_shift = static_cast<uint8_t>(u / 8),
            .c_srs = static_cast<uint8_t>(n == 106 ? 25 : 13),
            .b_srs = 0,
            .period_slots = 40,
            .offset_slots = kSrsOffsets[u % 4],
            .sequence_id = cell.phy.phys_cell_id,
            .p0_dbm = -96,
            .alpha_x10 = 10};
  return ue;
}

}  // namespace gstack::ran::test
