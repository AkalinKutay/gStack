#include "tests/ran/broadcast/cell.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>

namespace gstack::ran::test {
namespace {

phy::PeriodicCsiRs csi_rs(const CellConfig& cell, uint16_t slot, uint8_t type, uint8_t row,
                          uint16_t bitmap, uint8_t symbol, uint8_t density) {
  phy::PeriodicCsiRs result{};
  result.period_slots = 40;
  result.offset_slots = slot;
  result.pdu.n_rb = cell.phy.carrier_n_rb;
  result.pdu.type = type;
  result.pdu.row = row;
  result.pdu.freq_bitmap = bitmap;
  result.pdu.l0 = symbol;
  result.pdu.density = density;
  return result;
}

}  // namespace

std::unique_ptr<CellConfig> example_cell(int bandwidth_mhz) {
  auto cell = std::make_unique<CellConfig>();
  const bool wide = bandwidth_mhz == 40;
  phy::ConfigRequest& phy = cell->phy;
  phy.phys_cell_id = kPci;
  phy.dl_point_a_arfcn = phy.ul_point_a_arfcn = wide ? 631356 : 632016;
  phy.ssb_arfcn = 632640;
  phy.carrier_n_rb = wide ? 106 : 51;
  phy.scs_mu = 1;
  phy.n_ta_offset_tc = 25600;
  phy.dl_lead_slots = 2;
  phy.dmrs_type_a_position = 2;
  phy.tdd = {.period_slots = 10, .dl_slots = 7, .dl_symbols = 6, .ul_slots = 2, .ul_symbols = 4};
  phy.ssb.period_ms = 20;
  phy.ssb.position_bitmap = 0x80;
  phy.ssb.offset_to_point_a = wide ? 86 : 32;
  phy.ssb.k_ssb = wide ? 12 : 0;
  phy.ssb.mib = 0x123456;
  phy.prach = {.config_index = 100,
               .format = phy::kPrachFormatA2,
               .zcz_config = 14,
               .n_fdm = 1,
               .restricted_set = phy::kUnrestrictedSet,
               .scs_mu = 1,
               .root_sequence_index = 1,
               .freq_start_crb = 4};
  for (const uint16_t slot : std::array<uint16_t, 2>{11, 12}) {
    for (const uint8_t symbol : std::array<uint8_t, 2>{4, 8}) {
      phy.periodic_csi_rs.push_back(
          csi_rs(*cell, slot, phy::kCsiRsTracking, 1, 1, symbol, phy::kDensityThree));
    }
  }
  phy.periodic_csi_rs.push_back(
      csi_rs(*cell, 11, phy::kCsiRsNonZeroPower, 2, 1, 12, phy::kDensityOne));
  phy.max_ue = 32;
  phy.ul_harq_processes = 16;
  cell->trs_count = 4;
  cell->band = 78;
  cell->coreset0_index = 12;
  cell->coreset0_n_rb = 48;
  cell->coreset0_start_rb = wide ? 27 : 0;
  cell->css_al4_candidates = cell->css_al8_candidates = 1;
  cell->pdsch_alloc.push_back({.k = 0, .start_symbol = 1, .n_symbols = 13});
  cell->pdsch_alloc.push_back({.k = 0, .start_symbol = 1, .n_symbols = 5});
  for (uint8_t k2 = 1; k2 <= 8; ++k2) {
    cell->pusch_alloc.push_back({.k = k2, .start_symbol = 0, .n_symbols = 14});
  }
  cell->pucch_resource_common = 1;
  cell->ra_response_window_slots = 20;
  cell->ra_contention_resolution_ms = 64;
  cell->preamble_trans_max = 10;
  cell->time_alignment_ms = 10240;
  cell->default_paging_cycle_frames = 128;
  cell->si_modification_period_frames = 256;
  return cell;
}

Pool::Pool(uint32_t block_bytes, uint32_t count)
    : memory_(BufferPool::required_bytes(block_bytes, count)),
      pool_(BufferPool::create("test", block_bytes, count, memory_).value()) {
  pool_->bind_owner();
}

BufferPtr Pool::copy(std::span<const uint8_t> bytes) {
  BufferPtr block = pool_->try_acquire();
  GSTACK_ASSERT(block && "test: the pool is empty");
  block.set_window(0, static_cast<uint32_t>(bytes.size()));
  std::copy(bytes.begin(), bytes.end(), block.bytes().begin());
  return block;
}

Scheduler::Scheduler(const CellConfig& config, uint32_t tb_blocks)
    : tb_dl(16384, tb_blocks),
      layout(make_cell_layout(config).value()),
      dl(layout),
      ul(layout, 14),
      pdcch(layout, dl),
      pucch(layout, ul, harq),
      pdsch(layout, tbs, dl, pdcch, tb_dl.pool()) {}

void Scheduler::advance(SlotPoint slot) noexcept {
  dl.advance(slot);
  pucch.advance(slot);
}

void clear(phy::DlSlotRequest& request, SlotPoint slot) noexcept {
  request.dl_tti.slot = request.ul_dci.slot = request.tx_data.slot = slot;
  request.dl_tti.ssb.clear();
  request.dl_tti.pdcch.clear();
  request.dl_tti.pdsch.clear();
  request.dl_tti.csi_rs.clear();
  request.ul_dci.pdcch.clear();
  request.tx_data.tbs.clear();
}

void drop_tbs(phy::DlSlotRequest& request) noexcept {
  for (const phy::TxTb& tb : request.tx_data.tbs) {
    BufferPtr::adopt(tb.tb);
  }
  request.tx_data.tbs.clear();
}

// --- The UE -------------------------------------------------------------------------------------

namespace {
// TS 38.214 V17.16.0 Table 5.1.3.1-1, indices 0 to 9, all QPSK: target code rate x 1024. DCI 0_0,
// 1_0 and the RAR use this table (5.1.3.1, 6.1.4.1).
constexpr std::array<double, 10> kRates = {120, 157, 193, 251, 308, 379, 449, 526, 602, 679};
}  // namespace

template <class Pdu>
void check_basics(const CellConfig& cell, const Pdu& pdu, uint8_t mcs) {
  ASSERT_LT(mcs, kRates.size());
  EXPECT_EQ(pdu.mcs_index, mcs);
  EXPECT_EQ(pdu.mcs_table, phy::kMcsTable64Qam);
  EXPECT_EQ(pdu.qam_order, 2);
  EXPECT_EQ(pdu.code_rate_x10240, 10 * kRates.at(mcs));
  // TS 38.212 V17.13.0 6.2.2 and 7.2.2, by the MCS of the first transmission; all repetitions here
  // have the same one.
  const uint32_t bits = 8 * pdu.tb_size_bytes;
  const double rate = kRates.at(mcs) / 1024;
  const bool is_graph_2 = bits <= 292 || (bits <= 3824 && rate <= 0.67) || rate <= 0.25;
  EXPECT_EQ(pdu.ldpc_base_graph, is_graph_2 ? 2 : 1);
  // TS 38.214 V17.16.0 5.1.6.2 and 6.2.2: DMRS type 1, port 0, 2 CDM groups without data;
  // TS 38.211 V17.11.0 7.3.1.1, 7.4.1.1.1, 6.3.1.1 and 6.4.1.1.1.1: the identities of the cell
  EXPECT_EQ(pdu.dmrs_type, 1);
  EXPECT_EQ(pdu.n_cdm_groups_no_data, 2);
  EXPECT_EQ(pdu.dmrs_ports, 1);
  EXPECT_EQ(pdu.n_scid, 0);
  EXPECT_EQ(pdu.dmrs_scrambling_id, kPci);
  EXPECT_EQ(pdu.data_scrambling_id, kPci);
  // The BWP is the whole carrier (ran-protocols.md 2.13, 6.1).
  EXPECT_EQ(pdu.bwp_start_crb, cell.phy.offset_to_carrier);
  EXPECT_EQ(pdu.bwp_size, cell.phy.carrier_n_rb);
}
template void check_basics(const CellConfig&, const phy::PdschPdu&, uint8_t);
template void check_basics(const CellConfig&, const phy::PuschPdu&, uint8_t);

uint32_t reference_tbs(uint32_t n_symbols, uint32_t n_dmrs_symbols, uint32_t n_prb, uint8_t mcs) {
  // Table 5.1.3.2-1
  constexpr uint32_t kSizes[] = {
      24,   32,   40,   48,   56,   64,   72,   80,   88,   96,   104,  112,  120,  128,
      136,  144,  152,  160,  168,  176,  184,  192,  208,  224,  240,  256,  272,  288,
      304,  320,  336,  352,  368,  384,  408,  432,  456,  480,  504,  528,  552,  576,
      608,  640,  672,  704,  736,  768,  808,  848,  888,  928,  984,  1032, 1064, 1128,
      1160, 1192, 1224, 1256, 1288, 1320, 1352, 1416, 1480, 1544, 1608, 1672, 1736, 1800,
      1864, 1928, 2024, 2088, 2152, 2216, 2280, 2408, 2472, 2536, 2600, 2664, 2728, 2792,
      2856, 2976, 3104, 3240, 3368, 3496, 3624, 3752, 3824};
  // Two CDM groups without data: a DMRS symbol has none.
  const double n_re = 12.0 * (n_symbols - n_dmrs_symbols) * n_prb;
  const double n_info = n_re * kRates.at(mcs) / 1024 * 2;
  EXPECT_LE(n_info, 3824) << "test: only step 3 is here";
  const double step = std::exp2(std::max(3.0, std::floor(std::log2(n_info)) - 6));
  const double quantized = std::max(24.0, step * std::floor(n_info / step));
  return *std::lower_bound(std::begin(kSizes), std::end(kSizes), quantized);
}

namespace {

std::vector<phy::DciPdu> find_dcis(const PdcchAllocator::Pdcchs& pdcchs, SlotPoint slot,
                                   Rnti rnti) {
  std::vector<phy::DciPdu> found;
  for (const phy::PdcchPdu& pdcch : pdcchs) {
    for (const phy::DciPdu& dci : pdcch.dci) {
      if (dci.rnti != rnti) {
        continue;
      }
      EXPECT_EQ(pdcch.coreset_type, phy::kCoreset0);
      EXPECT_EQ(dci.scrambling_id, kPci);
      EXPECT_EQ(dci.scrambling_rnti, 0);
      EXPECT_TRUE(is_dl_slot(slot));
      // TS 38.213 V17.14.0 10.1 with Y = 0 and 8 CCEs. Search space 1 has one candidate of level 4
      // and one of level 8, both from CCE 0. Search space 0 has 4 and 2 (Table 10.1-1): level 4
      // from CCE 0 and 4, level 8 from CCE 0. UEs monitor it in slots 0 and 1 of even frames
      // (clause 13, Table 13-11, index 0).
      const bool type0 = rnti == kSiRnti || rnti == kPRnti;
      const bool in_type0 = type0 && slot.sfn % 2 == 0 && slot.slot < 2;
      EXPECT_TRUE(dci.aggregation_level == 4 || dci.aggregation_level == 8);
      EXPECT_TRUE(dci.cce_index == 0 ||
                  (in_type0 && dci.aggregation_level == 4 && dci.cce_index == 4));
      EXPECT_TRUE(rnti != kPRnti || in_type0);
      found.push_back(dci);
    }
  }
  return found;
}

}  // namespace

std::vector<phy::DciPdu> dcis(const phy::DlSlotRequest& request, Rnti rnti) {
  return find_dcis(request.dl_tti.pdcch, request.dl_tti.slot, rnti);
}
std::vector<phy::DciPdu> ul_dcis(const phy::DlSlotRequest& request, Rnti rnti) {
  return find_dcis(request.ul_dci.pdcch, request.dl_tti.slot, rnti);
}

DciPayload payload_of(const phy::DciPdu& dci) {
  return {.n_bits = dci.payload_bits, .bits = dci.payload};
}

std::vector<uint8_t> receive(const CellConfig& cell, const phy::DlSlotRequest& request, Rnti rnti,
                             const PdschAlloc& alloc, Pdsch kind) {
  const SlotPoint slot = request.dl_tti.slot;
  const phy::PdschPdu* pdu = nullptr;
  for (const phy::PdschPdu& each : request.dl_tti.pdsch) {
    if (each.rnti == rnti) {
      EXPECT_EQ(pdu, nullptr) << "two PDSCHs for one RNTI";
      pdu = &each;
    }
  }
  if (pdu == nullptr) {
    ADD_FAILURE() << "the DCI has no PDSCH";
    return {};
  }

  // TS 38.214 V17.16.0 Table 5.1.2.1.1-1: default table A for SIB1, whose row 1 is S = 2, L = 12
  // with dmrs-TypeA-Position pos2 (Table 5.1.2.1.1-2); the list of SIB1 for everybody else.
  const bool sib1 = kind == Pdsch::Sib1;
  uint32_t start = 2;
  uint32_t length = 12;
  if (sib1) {
    EXPECT_EQ(alloc.time_alloc, 0);
  } else {
    EXPECT_LT(alloc.time_alloc, 2);
    start = 1;
    length = alloc.time_alloc == 0 ? 13 : 5;
  }
  EXPECT_LE(start + length, slot.slot % 10 == 7 ? 6U : 14U) << "beyond the DL symbols";
  EXPECT_EQ(pdu->start_symbol, start);
  EXPECT_EQ(pdu->n_symbols, length);
  // Additional DMRS position 2: symbols 2, 7, 11 in a full slot, only 2 up to symbol 6
  const uint32_t n_dmrs = length > 5 ? 3 : 1;
  EXPECT_EQ(pdu->dmrs_symbol_mask, length > 5 ? 0b1000'1000'0100 : 0b100);
  EXPECT_EQ(pdu->ref_point, sib1 ? phy::kRefPointCoreset0 : phy::kRefPointCrb0);
  EXPECT_EQ(pdu->rate_match_ssb, !sib1);
  EXPECT_NE(pdu->tbs_lbrm_bytes, 0U);

  // Without interleaving RB n of the DCI is RB n of CORESET 0 (TS 38.211 V17.11.0 7.3.1.6).
  EXPECT_FALSE(alloc.vrb_interleaved);
  EXPECT_FALSE(pdu->vrb_interleaved);
  EXPECT_EQ(pdu->vrb_context, sib1 ? phy::kVrbType0Css : phy::kVrbCss);
  EXPECT_EQ(pdu->freq.type, phy::kFreqAllocRange);
  EXPECT_EQ(pdu->freq.start_vrb, alloc.rb.start);
  EXPECT_EQ(pdu->freq.n_vrb, alloc.rb.n_rb);
  EXPECT_EQ(pdu->coreset_start_prb, cell.coreset0_start_rb);
  EXPECT_EQ(pdu->n_bwp_init_rb, cell.coreset0_n_rb);
  EXPECT_LE(alloc.rb.start + alloc.rb.n_rb, cell.coreset0_n_rb);
  const int first_prb = cell.coreset0_start_rb + alloc.rb.start;
  const int last_prb = first_prb + alloc.rb.n_rb - 1;

  // SSB in symbols 2 to 5 of slot 0 of every even frame. Its subcarrier 120 is at ssb_arfcn; the
  // ARFCN counts 15 kHz, the RB has 12 subcarriers of 30 kHz.
  if (slot.sfn % 2 == 0 && slot.slot == 0) {
    const int first_sc_x2 =
        static_cast<int>(cell.phy.ssb_arfcn - cell.phy.dl_point_a_arfcn) - 2 * 120;
    const int ssb_first = first_sc_x2 / 24;
    const int ssb_last = (first_sc_x2 + 2 * 240 - 1) / 24;
    EXPECT_TRUE(last_prb < ssb_first || first_prb > ssb_last)
        << "PRBs " << first_prb << "-" << last_prb << ", SSB " << ssb_first << "-" << ssb_last;
  }
  // The UE does not know the CSI-RS and would take them for data (TS 38.211 V17.11.0 7.3.1.5).
  EXPECT_FALSE(slot.sfn % 2 == 0 && (slot.slot == 11 || slot.slot == 12));
  EXPECT_TRUE(pdu->reserved.empty());

  check_basics(cell, *pdu, alloc.mcs);
  EXPECT_EQ(pdu->n_layers, 1);
  EXPECT_EQ(pdu->tb_scaling, 0);
  if (pdu->new_data) {
    EXPECT_EQ(8 * pdu->tb_size_bytes, reference_tbs(length, n_dmrs, alloc.rb.n_rb, alloc.mcs));
  }

  std::vector<uint8_t> tb;
  for (const phy::TxTb& each : request.tx_data.tbs) {
    if (each.pdu_index == pdu->pdu_index) {
      EXPECT_EQ(each.tb.len, pdu->tb_size_bytes);
      const uint8_t* const bytes = each.tb.block->data() + each.tb.offset;
      tb.assign(bytes, bytes + each.tb.len);
    }
  }
  EXPECT_FALSE(tb.empty()) << "a PDSCH without TB";
  return tb;
}

}  // namespace gstack::ran::test
