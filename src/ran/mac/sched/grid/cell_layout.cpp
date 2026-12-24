#include "ran/mac/sched/grid/cell_layout.h"

#include <algorithm>
#include <bit>
#include <optional>

namespace gstack::ran {
namespace {

Error bad(const char* what) { return {Errc::invalid_argument, what}; }

uint8_t dl_symbols(const phy::TddPattern& tdd, size_t slot) noexcept {
  const size_t s = slot % tdd.period_slots;
  return s < tdd.dl_slots ? kSymbolsPerSlot : s == tdd.dl_slots ? tdd.dl_symbols : uint8_t{0};
}
bool is_ul_slot(const phy::TddPattern& tdd, size_t slot) noexcept {
  return slot % tdd.period_slots >= size_t{tdd.period_slots} - tdd.ul_slots;
}

// CRBs that the SSB touches: 20, one more if it does not start with one (2.4).
RbMask ssb_prbs(const phy::ConfigRequest& phy) noexcept {
  const size_t first = phy.ssb.offset_to_point_a / 2U - phy.offset_to_carrier;
  return RbMask::range(first, phy.ssb.k_ssb == 0 ? 20 : 21);
}

void close_ssb(CellLayout& layout) noexcept {
  const phy::SsbConfig& ssb = layout.cell.phy.ssb;
  const RbMask prbs = ssb_prbs(layout.cell.phy);
  for (size_t start = 0; start < kGridSlots; start += size_t{2} * ssb.period_ms) {
    for (size_t block = 0; block < 8; ++block) {
      if ((uint32_t{ssb.position_bitmap} >> (7 - block) & 1U) == 0) {
        continue;
      }
      // Case C, TS 38.213 V17.14.0 4.1: symbols {2, 8} + 14 n
      const size_t slot = start + (ssb.half_frame == 0 ? 0U : 10U) + block / 2;
      const size_t symbol = block % 2 == 0 ? 2 : 8;
      for (size_t i = 0; i < 4; ++i) {
        layout.dl_closed[slot][symbol + i] |= prbs;
      }
    }
  }
}

// REs of a CSI-RS resource in one RB, TS 38.211 V17.11.0 7.4.1.5.3
struct CsiRsRes {
  uint16_t symbol_mask, re_mask;
};
// nullopt: not a resource of Table 7.4.1.5.3-1, or one in every second RB, which ReservedRe has no
// field for. What it is for (TRS, NZP, ZP) makes no difference: no PDSCH uses its REs.
std::optional<CsiRsRes> csi_rs_res(const phy::CsiRsPdu& pdu) noexcept {
  // The CDM groups of a row are the product of some subcarriers and some symbols. n_k: number of
  // k_i, one for each bit of the bitmap; n_symbols: from l_0 on; at_l1: two more from l_1 on.
  struct Row {
    uint8_t n_k, n_symbols;
    bool at_l1;
  };
  constexpr std::array<Row, 18> kRows = {{{1, 1, false},
                                          {1, 1, false},
                                          {1, 1, false},
                                          {1, 1, false},
                                          {1, 2, false},
                                          {4, 1, false},
                                          {2, 2, false},
                                          {2, 2, false},
                                          {6, 1, false},
                                          {3, 2, false},
                                          {4, 2, false},
                                          {4, 2, false},
                                          {3, 2, true},
                                          {3, 2, true},
                                          {3, 4, false},
                                          {4, 2, true},
                                          {4, 2, true},
                                          {4, 4, false}}};
  if (pdu.row == 0 || pdu.row > kRows.size() ||
      pdu.density != (pdu.row == 1 ? phy::kDensityThree : phy::kDensityOne)) {
    return std::nullopt;
  }
  const Row& row = kRows[pdu.row - 1U];
  // Bit number f of the bitmap is subcarrier step * f; a group has `width` subcarriers. Row 1
  // repeats k_0 at k_0 + 4 and k_0 + 8, row 4 has a second group next to the first one.
  const uint32_t step = pdu.row <= 2 ? 1 : pdu.row == 4 ? 4 : 2;
  const uint32_t group = pdu.row == 1   ? 0b0001'0001'0001
                         : pdu.row == 2 ? 0b1
                         : pdu.row == 4 ? 0b1111
                                        : 0b11;
  const uint32_t n_bits = pdu.row == 1 ? 4 : 12 / step;
  if (pdu.freq_bitmap >> n_bits != 0 || std::popcount(pdu.freq_bitmap) != row.n_k) {
    return std::nullopt;
  }
  uint32_t res = 0;
  for (uint32_t bits = pdu.freq_bitmap; bits != 0; bits &= bits - 1) {
    res |= group << (step * static_cast<uint32_t>(std::countr_zero(bits)));
  }
  if (pdu.l0 >= kSymbolsPerSlot || (row.at_l1 && pdu.l1 >= kSymbolsPerSlot)) {
    return std::nullopt;
  }
  const uint32_t symbols =
      ((1U << row.n_symbols) - 1) << pdu.l0 | (row.at_l1 ? 0b11U << pdu.l1 : 0U);
  if (symbols >> kSymbolsPerSlot != 0) {
    return std::nullopt;
  }
  return CsiRsRes{.symbol_mask = static_cast<uint16_t>(symbols),
                  .re_mask = static_cast<uint16_t>(res)};
}

Result<void> add_csi_rs(CellLayout& layout) {
  for (const phy::PeriodicCsiRs& csi_rs : layout.cell.phy.periodic_csi_rs) {
    const std::optional<CsiRsRes> res = csi_rs_res(csi_rs.pdu);
    if (!res) {
      return bad("CSI-RS: not a row of TS 38.211 Table 7.4.1.5.3-1 with REs in every RB");
    }
    if (csi_rs.period_slots == 0 || kGridSlots % csi_rs.period_slots != 0) {
      return bad("CSI-RS: the period must divide 40 slots");
    }
    if ((res->symbol_mask & 1U) != 0) {
      return bad("CSI-RS: not in the symbol of the PDCCH");
    }
    for (size_t slot = csi_rs.offset_slots % csi_rs.period_slots; slot < kGridSlots;
         slot += csi_rs.period_slots) {
      if (!layout.csi_rs[slot].try_push_back({.start_crb = csi_rs.pdu.start_crb,
                                              .n_rb = csi_rs.pdu.n_rb,
                                              .symbol_mask = res->symbol_mask,
                                              .re_mask = res->re_mask})) {
        return bad("CSI-RS: more than 8 in a slot");
      }
    }
  }
  return {};
}

// TS 38.211 V17.11.0 Table 6.3.3.2-3: these two are in subframe 9 of every frame, one occasion in
// the second slot (5.3.2).
Result<PrachOccasion> find_prach(const CellConfig& cell) {
  const phy::PrachConfig& prach = cell.phy.prach;
  PrachOccasion occasion{.slot = 19, .start_symbol = 9, .n_symbols = 4, .rb = {}};
  if (prach.config_index == 159) {
    occasion.start_symbol = 0;
    occasion.n_symbols = 12;
  } else if (prach.config_index != 100) {
    return bad("prach-ConfigurationIndex: 100 or 159");
  }
  constexpr uint16_t kRbs = 12;  // Table 6.3.3.2-1: L_RA = 139 at 30 kHz on 30 kHz
  if (prach.n_fdm != 1 || prach.freq_start_crb < cell.phy.offset_to_carrier + kPucchBandRbs) {
    return bad("PRACH: one occasion above the PUCCH band");
  }
  occasion.rb = {static_cast<uint16_t>(prach.freq_start_crb - cell.phy.offset_to_carrier), kRbs};
  if (occasion.rb.start + kRbs + kPucchBandRbs >= cell.phy.carrier_n_rb ||
      !is_ul_slot(cell.phy.tdd, occasion.slot)) {
    return bad("PRACH: outside of the PUSCH region");
  }
  return occasion;
}

Result<void> check(const CellConfig& cell) {
  const phy::ConfigRequest& phy = cell.phy;
  if (phy.carrier_n_rb > kMaxCarrierPrb || phy.carrier_n_rb <= 4 * kPucchBandRbs) {
    return bad("carrier: at most 106 RBs");
  }
  if (cell.coreset0_n_rb == 0 || cell.coreset0_n_rb % 12 != 0 ||
      cell.coreset0_start_rb + cell.coreset0_n_rb > phy.carrier_n_rb) {
    return bad("CORESET 0: not in the carrier");
  }
  if (phy.ssb.period_ms == 0 || kGridSlots % (size_t{2} * phy.ssb.period_ms) != 0) {
    return bad("SSB: the period must divide 20 ms");
  }
  const uint32_t ssb_start = phy.ssb.offset_to_point_a / 2U;
  if (phy.ssb.offset_to_point_a % 2 != 0 || ssb_start < phy.offset_to_carrier ||
      ssb_start - phy.offset_to_carrier + (phy.ssb.k_ssb == 0 ? 20U : 21U) > phy.carrier_n_rb) {
    return bad("SSB: not in the carrier");
  }
  if (cell.search_space_zero != 0) {
    return bad("searchSpaceZero: 0");  // 2.5
  }
  if (cell.pucch_resource_common != 1) {
    return bad("pucch-ResourceCommon: 1");  // 2.13
  }
  return {};
}

}  // namespace

bool CellLayout::has_ssb(SlotPoint slot) const noexcept {
  const phy::SsbConfig& ssb = cell.phy.ssb;
  const size_t in_period = grid_place(slot) % (size_t{2} * ssb.period_ms);
  const size_t first = ssb.half_frame == 0 ? 0 : 10;
  return in_period >= first && in_period < first + 4 &&
         (uint32_t{ssb.position_bitmap} >> (6 - 2 * (in_period - first)) & 0b11U) != 0;
}

Result<CellLayout> make_cell_layout(const CellConfig& cell) {
  if (const Result<void> checked = check(cell); !checked) {
    return checked.error();
  }
  const Result<SlotTiming> timing = make_slot_timing(cell);
  if (!timing) {
    return timing.error();
  }
  const Result<PrachOccasion> prach = find_prach(cell);
  if (!prach) {
    return prach.error();
  }
  CellLayout layout{};
  layout.cell = cell;
  layout.timing = timing.value();
  layout.prach = prach.value();
  layout.carrier = RbMask::range(0, cell.phy.carrier_n_rb);
  layout.coreset0 = RbMask::range(cell.coreset0_start_rb, cell.coreset0_n_rb);
  for (size_t slot = 0; slot < kGridSlots; ++slot) {
    for (size_t symbol = dl_symbols(cell.phy.tdd, slot); symbol < kSymbolsPerSlot; ++symbol) {
      layout.dl_closed[slot][symbol] = layout.carrier;
    }
    layout.is_ul[slot] = is_ul_slot(cell.phy.tdd, slot);
  }
  close_ssb(layout);
  if (const Result<void> added = add_csi_rs(layout); !added) {
    return added.error();
  }

  const size_t period = layout.timing.period_slots;
  for (size_t slot = 0; slot < period; ++slot) {
    const DlSlotTiming& dl = layout.timing.dl[slot];
    for (const uint8_t k1 : {dl.k1, k1_of_msg4(dl)}) {
      if (k1 != 0) {
        uint8_t& lead = layout.last_ack_lead[(slot + k1) % period];
        lead = lead == 0 ? k1 : std::min(lead, k1);
      }
    }
  }
  return layout;
}

uint8_t k1_of_msg4(const DlSlotTiming& slot) noexcept {
  const auto& values = slot.k1_values_msg4;
  if (std::find(values.begin(), values.end(), slot.k1) != values.end()) {
    return slot.k1;
  }
  return values.empty() ? uint8_t{0} : values[0];
}

RbMask pdsch_prbs(const CellLayout& layout, const PdschRbs& rbs) noexcept {
  const bool dedicated = rbs.vrb_context == phy::kVrbDedicated;
  GSTACK_ASSERT(!(dedicated && rbs.interleaved) && "no vrb-ToPRB-Interleaver");
  const size_t first = dedicated ? 0 : layout.cell.coreset0_start_rb;
  const size_t size = dedicated ? layout.cell.phy.carrier_n_rb : layout.cell.coreset0_n_rb;
  const size_t start = rbs.vrb.start;
  const size_t end = start + rbs.vrb.n_rb;
  if (end > size) {
    return {};
  }
  if (!rbs.interleaved) {
    return RbMask::range(first + start, end - start);
  }
  // Bundles of 2 RBs start with an even CRB, those of the type 0 search space with the CORESET.
  constexpr size_t kBundle = 2;
  const size_t cut = rbs.vrb_context == phy::kVrbType0Css
                         ? 0
                         : (layout.cell.phy.offset_to_carrier + first) % kBundle;
  const size_t n_bundles = (size + cut + kBundle - 1) / kBundle;
  const size_t n_columns = n_bundles / 2;
  RbMask prbs;
  for (size_t vrb = start; vrb < end; ++vrb) {
    const size_t j = (vrb + cut) / kBundle;
    const size_t to = j == n_bundles - 1 ? j : j % 2 * n_columns + j / 2;
    prbs |= RbMask::range(first + to * kBundle + (vrb + cut) % kBundle - cut, 1);
  }
  return prbs;
}

PdschTime pdsch_time(const CellLayout& layout, SlotPoint slot, const UeL2Config* ue) noexcept {
  const uint8_t row = layout.timing.dl_at(slot).pdsch_row;
  if (row == kNoRow) {
    return {.alloc = {}, .field_1_0 = kNoRow, .field_1_1 = kNoRow};
  }
  const TimeAlloc& alloc = layout.cell.pdsch_alloc[row];
  return {.alloc = alloc,
          .field_1_0 = row,
          .field_1_1 = ue == nullptr ? kNoRow : find_time_alloc(ue->pdsch.alloc, alloc)};
}

}  // namespace gstack::ran
