#include "ran/rrc/cell/cell_config.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <string_view>

#include "ran/rrc/cell/frequency.h"

namespace gstack::ran::rrc {
namespace {

// --- CSI-RS (phy.md 2.4) ----------------------------------------------------------------------

constexpr uint16_t kCsiRsPeriodSlots = 40;
// TRS and the resources for CQI are over the whole carrier, so nothing else but data and CSI-RS
// can be in their slots. Slots 0 and 1 have the SSB and SIB1, 4 the RAR, 13 and 16 Msg4 (2.6).
constexpr uint16_t kTrsSlot = 11;                    // and the next one
constexpr std::array<uint8_t, 2> kTrsSymbols{4, 8};  // TS 38.214 V17.16.0 5.1.6.1.1
constexpr uint8_t kCqiSymbol = 12;  // like 4 and 8 without a DMRS of a PDSCH (2, 7, 11)

void add_csi_rs(CellConfig& cell, uint16_t slot, const phy::CsiRsPdu& pdu) {
  phy::PeriodicCsiRs csi_rs{.pdu = pdu, .period_slots = kCsiRsPeriodSlots, .offset_slots = slot};
  csi_rs.pdu.start_crb = cell.phy.offset_to_carrier;
  csi_rs.pdu.n_rb = cell.phy.carrier_n_rb;
  csi_rs.pdu.scrambling_id = cell.phy.phys_cell_id;
  csi_rs.pdu.power_offset_db = 0;
  cell.phy.periodic_csi_rs.push_back(csi_rs);
}
void add_all_csi_rs(CellConfig& cell) {
  phy::CsiRsPdu trs{};
  trs.type = phy::kCsiRsTracking;
  trs.row = 1;
  trs.freq_bitmap = 1;
  trs.cdm_type = phy::kCdmNone;
  trs.density = phy::kDensityThree;
  for (uint16_t slot = kTrsSlot; slot < kTrsSlot + 2; ++slot) {
    for (const uint8_t symbol : kTrsSymbols) {
      trs.l0 = symbol;
      add_csi_rs(cell, slot, trs);
      ++cell.trs_count;
    }
  }
  phy::CsiRsPdu cqi{};
  cqi.type = phy::kCsiRsNonZeroPower;
  cqi.row = 2;
  cqi.freq_bitmap = 1;
  cqi.l0 = kCqiSymbol;
  cqi.cdm_type = phy::kCdmNone;
  cqi.density = phy::kDensityOne;
  add_csi_rs(cell, kTrsSlot, cqi);
  // Subcarriers 4-7: the CSI-IM of the CQI report lies in them (rrc/codec).
  phy::CsiRsPdu zero{};
  zero.type = phy::kCsiRsZeroPower;
  zero.row = 4;
  zero.freq_bitmap = 2;
  zero.l0 = kCqiSymbol;
  zero.cdm_type = phy::kCdmFd2;
  zero.density = phy::kDensityOne;
  add_csi_rs(cell, kTrsSlot, zero);
}

void set_phy(phy::ConfigRequest& phy, const CellSettings& settings, const FrequencyPlan& plan) {
  phy.phys_cell_id = settings.phys_cell_id;
  phy.dl_carrier_center_arfcn = phy.ul_carrier_center_arfcn = plan.carrier_center_arfcn;
  phy.dl_point_a_arfcn = phy.ul_point_a_arfcn = plan.point_a_arfcn;
  phy.ssb_arfcn = plan.ssb_arfcn;
  phy.offset_to_carrier = plan.offset_to_carrier;
  phy.carrier_n_rb = plan.carrier_n_rb;
  phy.scs_mu = 1;
  phy.fft_size = settings.bandwidth_mhz == 20 ? 768 : 1536;  // phy.md 1.2
  phy.sample_rate_hz = 30'000U * phy.fft_size;
  phy.n_tx = phy.n_rx = 1;
  phy.n_ta_offset_tc = 25600;  // TS 38.133 V17.23.0 Table 7.1.2-2
  phy.dl_lead_slots = 2;
  phy.dmrs_type_a_position = 2;
  phy.tdd = {.period_slots = 10, .dl_slots = 7, .dl_symbols = 6, .ul_slots = 2, .ul_symbols = 4};
  phy.ssb.period_ms = 20;
  phy.ssb.position_bitmap = 0x80;
  phy.ssb.offset_to_point_a = plan.offset_to_point_a;
  phy.ssb.k_ssb = plan.k_ssb;
  phy.prach = {.config_index = 100,
               .format = phy::kPrachFormatA2,
               .zcz_config = 14,
               .n_fdm = 1,
               .restricted_set = phy::kUnrestrictedSet,
               .scs_mu = 1,
               .root_sequence_index = settings.prach_root_sequence_index,
               .freq_start_crb = static_cast<uint16_t>(plan.offset_to_carrier + 4)};  // 2.13
  phy.dl_rms_dbfs = settings.dl_rms_dbfs;
  phy.max_ue = settings.max_ue;
  phy.ul_harq_processes = kMaxHarq;
  phy.ldpc_max_iterations = 8;
}

Result<void> check(const CellSettings& settings) {
  const auto bad = [](const char* what) { return Error{Errc::invalid_argument, what}; };
  if (settings.phys_cell_id > 1007) return bad("phys_cell_id: 0-1007");
  if (settings.plmn.mcc > 999 || (settings.plmn.mnc_digits != 2 && settings.plmn.mnc_digits != 3) ||
      settings.plmn.mnc > (settings.plmn.mnc_digits == 2 ? 99 : 999)) {
    return bad("plmn: 3 digits and 2 or 3 digits");
  }
  // TS 23.003 V17.11.0 28.6: these two stand for no TAC.
  if (settings.tac == 0 || settings.tac == 0xFFFFFE || settings.tac > 0xFFFFFF) {
    return bad("tac: 24 bits without 0 and 0xFFFFFE");
  }
  if (settings.nr_cell_identity >> 36 != 0) return bad("nr_cell_identity: 36 bits");
  if (settings.slices.empty()) return bad("slices: at least one");
  if (settings.max_ue == 0 || settings.max_ue > kMaxUe) return bad("max_ue: 1-32");
  return {};
}

}  // namespace

Result<CellConfig> make_cell(const CellSettings& settings) {
  if (const Result<void> checked = check(settings); !checked) return checked.error();
  const Result<FrequencyPlan> plan =
      plan_frequencies(settings.dl_carrier_center_arfcn, settings.bandwidth_mhz, settings.gscn,
                       settings.coreset0_index);
  if (!plan) return plan.error();

  CellConfig cell{};
  set_phy(cell.phy, settings, plan.value());
  add_all_csi_rs(cell);
  cell.band = 78;
  cell.plmn = settings.plmn;
  cell.tac = settings.tac;
  cell.nr_cell_identity = settings.nr_cell_identity;
  cell.slices = settings.slices;
  cell.coreset0_index = plan.value().coreset0_index;
  cell.coreset0_n_rb = kCoreset0Rbs;
  cell.coreset0_start_rb = plan.value().coreset0_start_rb;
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
  cell.preamble_trans_max = 10;
  cell.power_ramping_db = 4;
  cell.preamble_target_power_dbm = settings.preamble_target_power_dbm;
  cell.p0_nominal_pusch_dbm = settings.p0_nominal_pusch_dbm;
  cell.p0_nominal_pucch_dbm = settings.p0_nominal_pucch_dbm;
  const long subcarrier_dbm =
      std::lround(settings.tx_power_dbm - 10 * std::log10(12.0F * cell.phy.carrier_n_rb));
  if (subcarrier_dbm < -60 || subcarrier_dbm > 50) {
    return Error{Errc::invalid_argument, "tx_power_dbm: " + std::to_string(subcarrier_dbm) +
                                             " dBm per subcarrier; SIB1 can say -60 to 50"};
  }
  cell.ss_pbch_block_power_dbm = static_cast<int16_t>(subcarrier_dbm);
  cell.q_rx_lev_min_dbm = settings.q_rx_lev_min_dbm;
  cell.time_alignment_ms = 10240;
  cell.default_paging_cycle_frames = settings.default_paging_cycle_frames;
  cell.si_modification_period_frames =
      static_cast<uint16_t>(2 * settings.default_paging_cycle_frames);
  cell.timers = {.t300_ms = 1000,
                 .t301_ms = 1000,
                 .t310_ms = 1000,
                 .t311_ms = 3000,
                 .t319_ms = 1000,
                 .n310 = 10,
                 .n311 = 1};
  cell.ims_emergency_support = settings.ims_emergency_support;

  const Result<uint32_t> mib = encode_mib(cell);
  if (!mib) return mib.error();
  cell.phy.ssb.mib = mib.value();
  // Finds what no message can carry, e.g. an odd power, before the cell starts.
  if (const Result<Bytes> sib1 = encode_sib1(cell, {}); !sib1) return sib1.error();
  return cell;
}

// --- Configuration file -----------------------------------------------------------------------

namespace {

// Digits as text: 001 is a number to YAML and would lose its zeros. n_digits stays 0 if there is a
// problem.
void bind_digits(ConfigNode& node, std::string_view key, size_t min_digits, uint16_t& value,
                 uint8_t& n_digits) {
  std::string digits;
  node.required(key, digits);
  if (!node.has(key)) return;
  if (digits.size() < min_digits || digits.size() > 3 ||
      !std::all_of(digits.begin(), digits.end(), [](char c) { return c >= '0' && c <= '9'; })) {
    node.child(key).fail(min_digits == 3 ? "expected 3 digits" : "expected 2 or 3 digits");
    return;
  }
  value = static_cast<uint16_t>(std::stoul(digits));
  n_digits = static_cast<uint8_t>(digits.size());
}

// The default of the one depends on the other, and the file is shown with the defaults in force.
void bind_ssb_place(ConfigNode& node, CellSettings& settings) {
  const auto plan = [&] {
    return plan_frequencies(settings.dl_carrier_center_arfcn, settings.bandwidth_mhz, settings.gscn,
                            settings.coreset0_index);
  };
  const auto bind_gscn = [&] {
    const Result<FrequencyPlan> found = plan();
    uint16_t gscn = found ? found.value().gscn : uint16_t{0};
    node.optional("gscn", gscn, {7711, 8051});
    if (gscn != 0) settings.gscn = gscn;
  };
  const auto bind_coreset0 = [&] {
    const Result<FrequencyPlan> found = plan();
    uint8_t index = found ? found.value().coreset0_index : uint8_t{0};
    node.optional("coreset0_index", index, {kFirstCoreset0Index, kLastCoreset0Index});
    if (index != 0) settings.coreset0_index = index;
  };
  if (node.has("gscn")) {
    bind_gscn();
    bind_coreset0();
  } else {
    bind_coreset0();
    bind_gscn();
  }
}

void bind_slices(ConfigNode& node, StaticVector<Snssai, 8>& slices) {
  if (!node.has("slices")) {
    std::string shown = "[{sst: 1}]";
    node.optional("slices", shown);
    slices.push_back({.sst = 1, .has_sd = false, .sd = 0});
    return;
  }
  ConfigNode list = node.child("slices");
  for (ConfigNode& entry : list.items()) {
    constexpr uint32_t kNoSd = 0xFFFFFF;  // TS 23.003 V17.11.0 28.4.2
    Snssai slice{};
    uint32_t sd = kNoSd;
    entry.required("sst", slice.sst);
    entry.optional("sd", sd, {0, kNoSd});
    slice.has_sd = sd != kNoSd;
    slice.sd = slice.has_sd ? sd : 0;
    if (!slices.try_push_back(slice)) {
      list.fail("more than 8 slices");
      return;
    }
  }
  if (slices.empty()) list.fail("the list is empty");
}

// error: "<key>: <why>" of make_cell() or encode_sib1(), where the key may be a path. The problem
// is reported at the key if the file has it.
void report(const ConfigNode& section, const Error& error) {
  ConfigNode at = section;
  std::string_view rest = error.message;
  const size_t end = rest.find(": ");
  std::string_view path = rest.substr(0, end);
  while (end != std::string_view::npos) {
    const size_t dot = path.find('.');
    const std::string_view key = path.substr(0, dot);
    if (!at.has(key)) break;
    at = at.child(key);
    if (dot == std::string_view::npos) {
      at.fail(rest.substr(end + 2));
      return;
    }
    path.remove_prefix(dot + 1);
  }
  ConfigNode(section).fail(error.message);
}

}  // namespace

void bind(ConfigNode& node, uint32_t gnb_id, uint8_t gnb_id_bits, CellConfig& cell, SiConfig& si) {
  CellSettings settings;
  uint16_t band = 0;
  uint16_t scs_khz = 0;
  node.required("band", band, {78, 78});
  node.required("scs_khz", scs_khz, {30, 30});
  node.required("bandwidth_mhz", settings.bandwidth_mhz, {20, 40});
  node.required("dl_carrier_center_arfcn", settings.dl_carrier_center_arfcn);
  bind_ssb_place(node, settings);
  node.required("phys_cell_id", settings.phys_cell_id, {0, 1007});

  ConfigNode plmn = node.child("plmn");
  uint8_t mcc_digits = 0;
  bind_digits(plmn, "mcc", 3, settings.plmn.mcc, mcc_digits);
  bind_digits(plmn, "mnc", 2, settings.plmn.mnc, settings.plmn.mnc_digits);
  node.required("tac", settings.tac, {1, 0xFFFFFF});
  const unsigned cell_id_bits = 36U - gnb_id_bits;
  uint32_t cell_id = 0;
  node.required("cell_id", cell_id, {0, (1U << cell_id_bits) - 1});
  settings.nr_cell_identity = uint64_t{gnb_id} << cell_id_bits | cell_id;
  bind_slices(node, settings.slices);

  node.optional("max_ue", settings.max_ue, {1, kMaxUe});
  node.optional("prach_root_sequence_index", settings.prach_root_sequence_index, {0, 137});
  node.required("tx_power_dbm", settings.tx_power_dbm, {-30, 60});
  // Beyond these limits the samples alone use up the EVM of 3.5 % that TS 38.104 V17.23.0 Table
  // 6.5.2.2-1 leaves to 256QAM. Above: with a = sqrt(2) * 10^(-L / 20) standard deviations from 0
  // to the clipping, EVM^2 = 2 * ((1 + a^2) * Q(a) - a * phi(a)) for a Gaussian signal; 2.8 % at
  // -6 dBFS. Below: 12 bits of the DAC, EVM^2 = 2 * (2^-11)^2 / 12 / 10^(L / 10); 3.2 % at -44.
  node.optional("dl_rms_dbfs", settings.dl_rms_dbfs, {-44, -6});
  node.optional("preamble_target_power_dbm", settings.preamble_target_power_dbm, {-202, -60});
  node.optional("p0_nominal_pusch_dbm", settings.p0_nominal_pusch_dbm, {-202, 24});
  node.optional("p0_nominal_pucch_dbm", settings.p0_nominal_pucch_dbm, {-202, 24});
  node.optional("q_rx_lev_min_dbm", settings.q_rx_lev_min_dbm, {-140, -44});
  node.optional("default_paging_cycle_frames", settings.default_paging_cycle_frames, {32, 256});
  node.optional("ims_emergency_support", settings.ims_emergency_support);
  ConfigNode sib2 = node.child("sib2");
  sib2.optional("enabled", si.sib2);
  sib2.optional("period_frames", si.period_frames, {8, 512});
  sib2.optional("window_slots", si.window_slots, {5, 1280});

  // Their absence is reported already; the rules below would only add noise.
  if (!node.has("bandwidth_mhz") || !node.has("dl_carrier_center_arfcn") || !node.has("tac") ||
      mcc_digits == 0 || settings.plmn.mnc_digits == 0) {
    return;
  }
  const Result<CellConfig> made = make_cell(settings);
  if (!made) {
    report(node, made.error());
    return;
  }
  cell = made.value();
  if (const Result<Bytes> sib1 = encode_sib1(cell, si); !sib1) report(node, sib1.error());
}

}  // namespace gstack::ran::rrc
