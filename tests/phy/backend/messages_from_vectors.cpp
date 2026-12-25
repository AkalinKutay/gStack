#include "tests/phy/backend/messages_from_vectors.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <stdexcept>
#include <string>

namespace gstack::phy::backend {
namespace {

using vectors::Case;

constexpr uint32_t kRbSteps = 24;  // NR-ARFCN steps of 15 kHz in an RB of 30 kHz

template <class T>
T number(const Case& c, std::string_view name) {
  return static_cast<T>(c[name].integer());
}

// scs30or120, pos2 or pos3, notBarred, allowed: TS 38.331 V17.18.0 6.2.1, 6.2.2.
uint32_t make_mib(uint32_t k_ssb, uint8_t dmrs_type_a_position, uint32_t coreset0) {
  return 1U << 16 | (k_ssb % 16) << 12 | (dmrs_type_a_position == 3 ? 1U << 11 : 0U) |
         coreset0 << 7 | 1U << 2;
}

uint32_t point_a(uint32_t center, uint32_t offset_to_carrier, uint32_t n_rb) {
  return center - kRbSteps * offset_to_carrier - kRbSteps / 2 * n_rb;
}

void set_numerology(ConfigRequest& cell) {
  cell.scs_mu = 1;
  cell.fft_size = cell.carrier_n_rb > 51 ? 1536 : 768;
  cell.sample_rate_hz = 30'000U * cell.fft_size;
  cell.n_tx = 1;
  cell.n_ta_offset_tc = 25'600;
  cell.dl_lead_slots = 2;
  cell.tdd = {.period_slots = 10, .dl_slots = 7, .dl_symbols = 6, .ul_slots = 2, .ul_symbols = 4};
  cell.ssb.period_ms = 20;
  cell.prach = {.config_index = 100,
                .format = kPrachFormatA2,
                .zcz_config = 14,
                .n_fdm = 1,
                .restricted_set = kUnrestrictedSet,
                .scs_mu = 1,
                .root_sequence_index = 0,
                .freq_start_crb = static_cast<uint16_t>(cell.offset_to_carrier + 4)};
  cell.dl_rms_dbfs = -14;
  cell.max_ue = 4;
  cell.ul_harq_processes = 16;
  cell.ldpc_max_iterations = 8;
}

// 0 for a bit string without this field.
uint16_t bits_in(const Case& c, std::string_view name) {
  const vectors::Field* const field = c.find(name);
  return field == nullptr ? uint16_t{0} : static_cast<uint16_t>(field->size());
}

FreqAlloc allocation_of(std::span<const uint16_t> rbs) {
  FreqAlloc freq{};
  const bool contiguous = size_t{rbs.back()} - rbs.front() + 1 == rbs.size();
  if (contiguous) {
    freq.type = kFreqAllocRange;
    freq.start_vrb = rbs.front();
    freq.n_vrb = static_cast<uint16_t>(rbs.size());
    return freq;
  }
  freq.type = kFreqAllocBitmap;
  for (const uint16_t rb : rbs) {
    freq.vrb_bitmap.at(rb / 8) =
        static_cast<uint8_t>(freq.vrb_bitmap.at(rb / 8) | 0x80U >> (rb % 8));
  }
  return freq;
}

uint16_t rate_x10240(const Case& c) {
  return static_cast<uint16_t>(std::lround(c["rate_x1024"].real() * 10));
}

}  // namespace

ConfigRequest make_cell(const CellShape& shape) {
  ConfigRequest cell{};
  cell.phys_cell_id = shape.n_id;
  cell.offset_to_carrier = shape.offset_to_carrier;
  cell.carrier_n_rb = shape.n_rb;
  cell.dl_carrier_center_arfcn = cell.ul_carrier_center_arfcn = shape.center_arfcn;
  cell.dl_point_a_arfcn = cell.ul_point_a_arfcn =
      point_a(shape.center_arfcn, shape.offset_to_carrier, shape.n_rb);
  cell.dmrs_type_a_position = shape.dmrs_type_a_position;
  cell.n_rx = shape.n_rx;
  set_numerology(cell);
  // The three conditions of docs/phy.md 1.3, relative to the first RB of the carrier; CORESET 0
  // with index 10 has 48 RBs, 12 of them below the SSB (TS 38.213 V17.14.0 Table 13-4).
  const uint32_t first = cell.dl_point_a_arfcn + kRbSteps * shape.offset_to_carrier;
  for (uint32_t arfcn = 600'000 + 96 * (7'711 - 7'499); arfcn <= 600'000 + 96 * (8'051 - 7'499);
       arfcn += 96) {
    if (arfcn < first + 240 || arfcn - 240 + 20 * kRbSteps > first + kRbSteps * shape.n_rb) {
      continue;
    }
    const uint32_t rb = (arfcn - 240 - first) / kRbSteps;
    if (rb < 12 || rb - 12 + 48 > shape.n_rb) {
      continue;
    }
    const uint32_t k_ssb = (arfcn - 240 - first) % kRbSteps;
    cell.ssb_arfcn = arfcn;
    cell.ssb.position_bitmap = 0x80;
    cell.ssb.offset_to_point_a = static_cast<uint16_t>(2 * (rb + shape.offset_to_carrier));
    cell.ssb.k_ssb = static_cast<uint8_t>(k_ssb);
    cell.ssb.mib = make_mib(k_ssb, shape.dmrs_type_a_position, 10);
    return cell;
  }
  throw std::invalid_argument("no SSB fits into the carrier");
}

ConfigRequest cell_of(const Case& c) {
  ConfigRequest cell{};
  cell.phys_cell_id = number<uint16_t>(c, "n_id");
  cell.dl_carrier_center_arfcn = cell.ul_carrier_center_arfcn = number<uint32_t>(c, "center_arfcn");
  cell.dl_point_a_arfcn = cell.ul_point_a_arfcn = number<uint32_t>(c, "point_a_arfcn");
  cell.ssb_arfcn = number<uint32_t>(c, "ssb_arfcn");
  cell.carrier_n_rb = number<uint16_t>(c, "n_rb");
  cell.dmrs_type_a_position = 2;
  cell.n_rx = 1;
  set_numerology(cell);
  if (cell.carrier_n_rb > 51) {
    cell.dl_rms_dbfs = -16.5F;  // not the same in all cells
  }
  cell.ssb.position_bitmap = static_cast<uint8_t>(0x80 >> c["block_index"].integer());
  cell.ssb.offset_to_point_a = number<uint16_t>(c, "offset_to_point_a");
  cell.ssb.k_ssb = number<uint8_t>(c, "k_ssb");
  cell.ssb.mib = number<uint32_t>(c, "mib");
  // docs/phy.md 2.4: four TRS, a CSI-RS for the CQI, and a zero-power one for the CSI-IM.
  CsiRsPdu trs{.start_crb = 0,
               .n_rb = cell.carrier_n_rb,
               .type = kCsiRsTracking,
               .row = 1,
               .freq_bitmap = 1,
               .l0 = 4,
               .l1 = 0,
               .cdm_type = kCdmNone,
               .density = kDensityThree,
               .scrambling_id = cell.phys_cell_id,
               .power_offset_db = 0};
  for (const uint16_t slot : {uint16_t{11}, uint16_t{12}}) {
    for (const uint8_t symbol : {uint8_t{4}, uint8_t{8}}) {
      trs.l0 = symbol;
      cell.periodic_csi_rs.push_back({.pdu = trs, .period_slots = 40, .offset_slots = slot});
    }
  }
  CsiRsPdu cqi = trs;
  cqi.type = kCsiRsNonZeroPower;
  cqi.row = 2;
  cqi.l0 = 12;
  cqi.density = kDensityOne;
  CsiRsPdu gap = cqi;
  gap.type = kCsiRsZeroPower;
  gap.row = 4;
  gap.freq_bitmap = 2;
  gap.cdm_type = kCdmFd2;
  cell.periodic_csi_rs.push_back({.pdu = cqi, .period_slots = 40, .offset_slots = 11});
  cell.periodic_csi_rs.push_back({.pdu = gap, .period_slots = 40, .offset_slots = 11});
  return cell;
}

Carrier carrier_of(const ConfigRequest& cell) {
  // TS 38.104 V17.23.0 Table 5.4.2.1-1
  return {.n_rb = cell.carrier_n_rb,
          .fft_size = cell.fft_size,
          .center_hz = 3'000'000'000 + 15'000 * (int64_t{cell.dl_carrier_center_arfcn} - 600'000)};
}

uint16_t dl_symbols(const TddPattern& tdd, int64_t slot) {
  const int64_t at = slot % tdd.period_slots;
  return at < tdd.dl_slots    ? uint16_t{0x3FFF}
         : at == tdd.dl_slots ? static_cast<uint16_t>((1U << tdd.dl_symbols) - 1)
                              : uint16_t{0};
}

uint16_t ul_symbols(const TddPattern& tdd, int64_t slot) {
  const int64_t left = tdd.period_slots - 1 - slot % tdd.period_slots;
  return left < tdd.ul_slots    ? uint16_t{0x3FFF}
         : left == tdd.ul_slots ? static_cast<uint16_t>(0x3FFF & ~(0x3FFFU >> tdd.ul_symbols))
                                : uint16_t{0};
}

PdcchPdu pdcch_of(const Case& c) {
  PdcchPdu pdu{};
  pdu.bwp_start_crb = number<uint16_t>(c, "bwp_start");
  pdu.bwp_size = number<uint16_t>(c, "bwp_size");
  pdu.start_symbol = number<uint8_t>(c, "start_symbol");
  pdu.n_symbols = number<uint8_t>(c, "n_symbols");
  pdu.freq_domain_bitmap = number<uint64_t>(c, "freq_domain_bitmap");
  pdu.cce_reg_mapping = number<uint8_t>(c, "cce_reg_mapping");
  pdu.reg_bundle_size = number<uint8_t>(c, "reg_bundle_size");
  pdu.interleaver_size = number<uint8_t>(c, "interleaver_size");
  pdu.shift_index = number<uint16_t>(c, "shift_index");
  pdu.coreset_type = number<uint8_t>(c, "coreset_type");
  pdu.precoder_granularity =
      c["wideband_dmrs"].integer() != 0 ? kPrecoderAllContiguousRbs : kPrecoderRegBundle;
  const std::span<const uint16_t> rnti = c["rnti"].array<uint16_t>();
  for (size_t i = 0; i < rnti.size(); ++i) {
    const vectors::Field& payload = c["payload_" + std::to_string(i)];
    DciPdu dci{};
    dci.rnti = rnti[i];
    dci.scrambling_id = c["scrambling_id"].array<uint16_t>()[i];
    dci.scrambling_rnti = c["scrambling_rnti"].array<uint16_t>()[i];
    dci.cce_index = c["cce_index"].array<uint8_t>()[i];
    dci.aggregation_level = c["aggregation_level"].array<uint8_t>()[i];
    dci.power_offset_db = static_cast<float>(c["power_offset_db"].array<double>()[i]);
    dci.payload_bits = static_cast<uint16_t>(payload.size());
    std::ranges::copy(payload.packed_bits(), dci.payload.begin());
    if (dci.scrambling_id != number<uint16_t>(c, "dmrs_id")) {
      throw std::invalid_argument("DciPdu has one identity for the DCI and its DM-RS");
    }
    pdu.dci.push_back(dci);
  }
  return pdu;
}

PdschPdu pdsch_of(const Case& c, uint16_t pdu_index) {
  PdschPdu pdu{};
  pdu.rnti = number<uint16_t>(c, "rnti");
  pdu.pdu_index = pdu_index;
  pdu.rv = number<uint8_t>(c, "rv");
  pdu.new_data = pdu.rv == 0;
  pdu.bwp_start_crb = number<uint16_t>(c, "bwp_start");
  pdu.bwp_size = number<uint16_t>(c, "bwp_size");
  pdu.qam_order = number<uint8_t>(c, "qm");
  pdu.mcs_table = pdu.qam_order == 8 ? kMcsTable256Qam : kMcsTable64Qam;
  pdu.code_rate_x10240 = rate_x10240(c);
  pdu.tb_size_bytes = number<uint32_t>(c, "tb_bits") / 8;
  pdu.ldpc_base_graph = number<uint8_t>(c, "base_graph");
  pdu.tbs_lbrm_bytes = number<uint32_t>(c, "tbs_lbrm") / 8;
  pdu.data_scrambling_id = number<uint16_t>(c, "data_scrambling_id");
  pdu.n_layers = 1;
  pdu.vrb_context = number<uint8_t>(c, "vrb_context");
  pdu.ref_point = pdu.vrb_context == kVrbType0Css ? kRefPointCoreset0 : kRefPointCrb0;
  pdu.dmrs_symbol_mask = number<uint16_t>(c, "dmrs_symbol_mask");
  pdu.dmrs_type = kDmrsType1;
  pdu.dmrs_scrambling_id = number<uint16_t>(c, "dmrs_scrambling_id");
  pdu.n_scid = number<uint8_t>(c, "n_scid");
  pdu.n_cdm_groups_no_data = number<uint8_t>(c, "n_cdm_groups_no_data");
  pdu.dmrs_ports = 1;
  pdu.freq = allocation_of(c["vrbs"].array<uint16_t>());
  pdu.vrb_interleaved = c["vrb_interleaved"].integer() != 0;
  pdu.vrb_bundle_size = number<uint8_t>(c, "vrb_bundle_size");
  pdu.coreset_start_prb = number<uint16_t>(c, "coreset_start");
  pdu.n_bwp_init_rb = number<uint16_t>(c, "n_init");
  pdu.start_symbol = number<uint8_t>(c, "start_symbol");
  pdu.n_symbols = number<uint8_t>(c, "n_symbols");
  // SIB1 must stay clear of the SSB; nothing else changes with the flag where they do not meet.
  pdu.rate_match_ssb = pdu.vrb_context != kVrbType0Css;
  const std::span<const uint16_t> reserved = c["reserved"].array<uint16_t>();
  for (size_t i = 0; i < reserved.size(); i += 4) {
    if (reserved[i + 1] != 0) {
      pdu.reserved.push_back({.start_crb = reserved[i],
                              .n_rb = reserved[i + 1],
                              .symbol_mask = reserved[i + 2],
                              .re_mask = reserved[i + 3]});
    }
  }
  pdu.power_offset_db = static_cast<float>(c["power_offset_db"].real());
  return pdu;
}

CsiRsPdu csi_rs_of(const Case& c) {
  const double density = c["density"].real();
  return {.start_crb = number<uint16_t>(c, "start_rb"),
          .n_rb = number<uint16_t>(c, "n_rb_csi"),
          .type = c["row"].integer() == 1 ? kCsiRsTracking : kCsiRsNonZeroPower,
          .row = number<uint8_t>(c, "row"),
          .freq_bitmap = number<uint16_t>(c, "freq_bitmap"),
          .l0 = number<uint8_t>(c, "l0"),
          .l1 = 0,
          .cdm_type = kCdmNone,
          .density = density == 3                   ? kDensityThree
                     : density == 1                 ? kDensityOne
                     : c["odd_prbs"].integer() == 0 ? kDensityHalfEven
                                                    : kDensityHalfOdd,
          .scrambling_id = number<uint16_t>(c, "scrambling_id"),
          .power_offset_db = static_cast<float>(c["power_offset_db"].real())};
}

PuschPdu pusch_of(const Case& c) {
  PuschPdu pdu{};
  pdu.rnti = number<uint16_t>(c, "rnti");
  pdu.bwp_start_crb = number<uint16_t>(c, "bwp_start");
  pdu.bwp_size = static_cast<uint16_t>(c["offset_to_carrier"].integer() +
                                       c["carrier_n_rb"].integer() - c["bwp_start"].integer());
  pdu.qam_order = number<uint8_t>(c, "qam_order");
  pdu.mcs_table = pdu.qam_order == 8 ? kMcsTable256Qam : kMcsTable64Qam;
  pdu.rv = c.find("rv") != nullptr ? number<uint8_t>(c, "rv") : uint8_t{0};
  pdu.code_rate_x10240 = rate_x10240(c);
  pdu.tb_size_bytes = static_cast<uint32_t>(c["tb"].size() / 8);
  pdu.ldpc_base_graph = number<uint8_t>(c, "base_graph");
  pdu.tbs_lbrm_bytes = number<uint32_t>(c, "tbs_lbrm") / 8;
  pdu.data_scrambling_id = number<uint16_t>(c, "data_scrambling_id");
  pdu.dmrs_symbol_mask = number<uint16_t>(c, "dmrs_symbol_mask");
  pdu.dmrs_type = kDmrsType1;
  pdu.dmrs_scrambling_id = number<uint16_t>(c, "dmrs_scrambling_id");
  pdu.n_scid = number<uint8_t>(c, "n_scid");
  pdu.n_cdm_groups_no_data = number<uint8_t>(c, "n_cdm_groups_no_data");
  pdu.dmrs_ports = static_cast<uint16_t>(1U << c["dmrs_port"].integer());
  const std::span<const uint16_t> prb = c["prb"].array<uint16_t>();
  const size_t n_prb = c["prb"].shape()[1];
  pdu.freq = allocation_of(prb.first(n_prb));
  pdu.start_symbol = number<uint8_t>(c, "start_symbol");
  pdu.n_symbols = number<uint8_t>(c, "n_symbols");
  pdu.freq_hopping = prb.size() > n_prb;
  pdu.second_hop_prb = pdu.freq_hopping ? prb[n_prb] : uint16_t{0};
  if (c.find("alpha_scaling") != nullptr) {
    pdu.uci = {.harq_bits = bits_in(c, "harq"),
               .csi1_bits = bits_in(c, "csi1"),
               .csi2_bits = bits_in(c, "csi2"),
               .beta_offset_harq = number<uint8_t>(c, "beta_offset_harq"),
               .beta_offset_csi1 = number<uint8_t>(c, "beta_offset_csi1"),
               .beta_offset_csi2 = number<uint8_t>(c, "beta_offset_csi2"),
               .alpha_scaling = number<uint8_t>(c, "alpha_scaling")};
  }
  return pdu;
}

PucchPdu pucch_of(const Case& c, const ConfigRequest& cell, uint16_t start_prb,
                  uint16_t second_hop_prb) {
  PucchPdu pdu{};
  pdu.rnti = 0x4601;
  pdu.bwp_start_crb = cell.offset_to_carrier;
  pdu.bwp_size = cell.carrier_n_rb;
  pdu.start_prb = start_prb;
  pdu.second_hop_prb = second_hop_prb;
  pdu.n_rb = 1;
  pdu.start_symbol = number<uint8_t>(c, "start_symbol");
  pdu.n_symbols = number<uint8_t>(c, "n_symbols");
  const char format = c.name().at(1);  // f0/..., f1/..., f2/...
  pdu.format = static_cast<uint8_t>(format - '0');
  if (pdu.format == 2) {
    const std::span<const uint16_t> crb = c["crb"].array<uint16_t>();
    pdu.rnti = number<uint16_t>(c, "rnti");
    pdu.start_prb = static_cast<uint16_t>(crb[0] - cell.offset_to_carrier);
    pdu.freq_hopping = crb.size() > 1 && crb[1] != crb[0];
    pdu.second_hop_prb = static_cast<uint16_t>(crb.back() - cell.offset_to_carrier);
    pdu.n_rb = number<uint16_t>(c, "n_rb");
    pdu.data_scrambling_id = number<uint16_t>(c, "data_scrambling_id");
    pdu.dmrs_scrambling_id = number<uint16_t>(c, "dmrs_scrambling_id");
    pdu.sr_bits = number<uint8_t>(c, "sr_bits");
    pdu.harq_bits = number<uint16_t>(c, "harq_bits");
    pdu.csi1_bits = number<uint16_t>(c, "csi1_bits");
    return pdu;
  }
  pdu.freq_hopping = c["freq_hopping"].integer() != 0;
  pdu.group_hopping = number<uint8_t>(c, "group_hopping");
  pdu.hopping_id = number<uint16_t>(c, "hopping_id");
  pdu.initial_cyclic_shift = number<uint8_t>(c, "initial_cyclic_shift");
  if (pdu.format == 1) {
    pdu.occ_index = number<uint8_t>(c, "occ_index");
    pdu.harq_bits = static_cast<uint16_t>(c["bits"].size());
  } else {
    pdu.harq_bits = number<uint16_t>(c, "harq_bits");
    pdu.sr_bits = number<uint8_t>(c, "positive_sr");
  }
  return pdu;
}

Grid pusch_grid(const Case& c) {
  Grid grid(static_cast<size_t>(c["carrier_n_rb"].integer()));
  const std::span<const uint8_t> owner = c["owner"].array<uint8_t>();
  const std::span<const cf32> re = c["re"].array<cf32>();
  size_t next = 0;
  for (size_t i = 0; i < owner.size(); ++i) {
    if (owner[i] != 0) {
      grid.at(i / grid.width(), i % grid.width()) = cf64(re[next++]);
    }
  }
  return grid;
}

Grid pucch_grid(const Case& c, const ConfigRequest& cell, const PucchPdu& pdu) {
  Grid grid(cell.carrier_n_rb);
  const std::span<const cf32> re = c["re"].array<cf32>();
  const size_t width = c["re"].shape()[1];
  for (size_t l = 0; l < pdu.n_symbols; ++l) {
    // TS 38.213 V17.14.0 9.2.1, 9.2.2: the first hop has half of the symbols, rounded down.
    const bool second = pdu.freq_hopping && l >= pdu.n_symbols / 2U;
    const size_t rb = size_t{pdu.bwp_start_crb} - cell.offset_to_carrier +
                      (second ? pdu.second_hop_prb : pdu.start_prb);
    for (size_t k = 0; k < width; ++k) {
      grid.at(pdu.start_symbol + l, 12 * rb + k) = cf64(re[l * width + k]);
    }
  }
  return grid;
}

}  // namespace gstack::phy::backend
