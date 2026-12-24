#include "ran/mac/sched/broadcast/common_pdsch.h"

#include <algorithm>
#include <bit>
#include <utility>

namespace gstack::ran {
namespace {

PdschRbs rbs_of(const PdschAlloc& alloc, bool sib1) noexcept {
  return {.vrb = alloc.rb,
          .vrb_context = sib1 ? phy::kVrbType0Css : phy::kVrbCss,
          .interleaved = alloc.vrb_interleaved};
}

uint8_t data_symbols(const TimeAlloc& time) noexcept {
  const uint32_t end = uint32_t{time.start_symbol} + time.n_symbols;
  return static_cast<uint8_t>(time.n_symbols - std::popcount(dmrs_symbols_pos2(end)));
}

}  // namespace

CommonPdsch::CommonPdsch(const CellLayout& layout, const TbsTable& tbs, DlGrid& grid,
                         PdcchAllocator& pdcch, BufferPool& tb_dl) noexcept
    : layout_(layout),
      tbs_(tbs),
      grid_(grid),
      pdcch_(pdcch),
      tb_dl_(tb_dl),
      dci_(css_fallback_dci(layout.cell).value()),
      // Without any effect on TBs this small (ran-protocols.md 2.4), but L1 wants it.
      tbs_lbrm_bytes_(tbs_lbrm(layout.cell.phy.carrier_n_rb, 1, 6) / 8) {}

bool CommonPdsch::is_open(SlotPoint slot) const noexcept {
  return layout_.timing.dl_at(slot).pdsch_row != kNoRow && layout_.csi_rs_in(slot).empty();
}

std::optional<CommonPdsch::Plan> CommonPdsch::fit(SlotPoint slot, const TimeAlloc& time,
                                                  uint8_t time_alloc, size_t bytes,
                                                  size_t max_tb_bytes) const noexcept {
  const RbMask free = grid_.pdsch_free(slot, time) & layout_.coreset0;
  const size_t longest = longest_run(free).n_rb;
  const uint8_t n_data_symbols = data_symbols(time);
  for (uint8_t mcs = 0; mcs <= kMaxMcs && longest != 0; ++mcs) {
    const auto sizes = tbs_.by_prb(McsTable::Qam64, mcs, n_data_symbols).first(longest);
    const auto size = std::lower_bound(sizes.begin(), sizes.end(), bytes);
    if (size == sizes.end() || *size > max_tb_bytes) {
      continue;
    }
    const RbRange prb = *first_run(free, static_cast<uint16_t>(size - sizes.begin() + 1));
    return Plan{.slot = slot,
                .time = time,
                .alloc = {.rb = {static_cast<uint16_t>(prb.start - layout_.cell.coreset0_start_rb),
                                 prb.n_rb},
                          .time_alloc = time_alloc,
                          .vrb_interleaved = false,
                          .mcs = mcs},
                .n_data_symbols = n_data_symbols,
                .tb_bytes = *size};
  }
  return std::nullopt;
}

std::optional<CommonPdsch::Plan> CommonPdsch::plan(SlotPoint slot, size_t bytes,
                                                   size_t max_tb_bytes) const noexcept {
  if (!is_open(slot)) {
    return std::nullopt;
  }
  const PdschTime time = pdsch_time(layout_, slot, nullptr);
  return fit(slot, time.alloc, time.field_1_0, bytes, max_tb_bytes);
}

std::optional<CommonPdsch::Plan> CommonPdsch::plan_sib1(SlotPoint slot,
                                                        size_t bytes) const noexcept {
  return is_open(slot) ? fit(slot, kSib1PdschAlloc, 0, bytes, kMaxSiBytes) : std::nullopt;
}

std::optional<CommonPdsch::Plan> CommonPdsch::plan_repetition(SlotPoint slot,
                                                              const HarqTb& tb) const noexcept {
  if (!is_open(slot)) {
    return std::nullopt;
  }
  const PdschTime time = pdsch_time(layout_, slot, nullptr);
  if (data_symbols(time.alloc) != tb.n_data_symbols) {
    return std::nullopt;
  }
  const std::optional<RbRange> prb =
      first_run(grid_.pdsch_free(slot, time.alloc) & layout_.coreset0, tb.n_rb);
  if (!prb) {
    return std::nullopt;
  }
  return Plan{.slot = slot,
              .time = time.alloc,
              .alloc = {.rb = {static_cast<uint16_t>(prb->start - layout_.cell.coreset0_start_rb),
                               prb->n_rb},
                        .time_alloc = time.field_1_0,
                        .vrb_interleaved = false,
                        .mcs = tb.mcs},
              .n_data_symbols = tb.n_data_symbols,
              .tb_bytes = tb.size_bytes};
}

std::optional<PdcchPlace> CommonPdsch::find_pdcch(SlotPoint slot, SearchSpace space,
                                                  std::initializer_list<uint8_t> levels,
                                                  const RbMask& keep_free) const noexcept {
  for (const uint8_t level : levels) {
    if (const std::optional<PdcchPlace> place = pdcch_.find_common(slot, space, level, keep_free)) {
      return place;
    }
  }
  return std::nullopt;
}

BufferPtr CommonPdsch::block(uint32_t tb_bytes) noexcept {
  BufferPtr block = tb_dl_.try_acquire();
  if (block) {
    block.set_window(0, tb_bytes);
  }
  return block;
}

void CommonPdsch::add(const Plan& plan, const Sending& sending, BufferRef tb,
                      phy::DlSlotRequest& request) noexcept {
  grid_.add_pdsch(plan.slot, rbs_of(plan.alloc, sending.sib1), plan.time);
  const phy::ConfigRequest& phy = layout_.cell.phy;
  const ModCod modcod = mcs_modcod(McsTable::Qam64, plan.alloc.mcs);
  phy::PdschPdu pdu{};
  pdu.rnti = sending.rnti;
  pdu.pdu_index = static_cast<uint16_t>(request.dl_tti.pdsch.size());
  pdu.new_data = sending.new_data;
  pdu.bwp_start_crb = phy.offset_to_carrier;
  pdu.bwp_size = phy.carrier_n_rb;
  pdu.mcs_index = plan.alloc.mcs;
  pdu.mcs_table = phy::kMcsTable64Qam;
  pdu.qam_order = modcod.qam_order;
  pdu.code_rate_x10240 = modcod.code_rate_x10240;
  pdu.rv = sending.rv;
  pdu.tb_size_bytes = plan.tb_bytes;
  pdu.tb_scaling = phy::kTbScaling1;
  pdu.ldpc_base_graph = ldpc_base_graph(8 * plan.tb_bytes, modcod.code_rate_x10240);
  pdu.tbs_lbrm_bytes = tbs_lbrm_bytes_;
  pdu.data_scrambling_id = phy.phys_cell_id;
  pdu.n_layers = 1;
  pdu.ref_point = sending.sib1 ? phy::kRefPointCoreset0 : phy::kRefPointCrb0;
  pdu.dmrs_symbol_mask = dmrs_symbols_pos2(uint32_t{plan.time.start_symbol} + plan.time.n_symbols);
  pdu.dmrs_type = phy::kDmrsType1;
  pdu.dmrs_scrambling_id = phy.phys_cell_id;
  pdu.n_cdm_groups_no_data = 2;
  pdu.dmrs_ports = 1;
  pdu.freq.type = phy::kFreqAllocRange;
  pdu.freq.start_vrb = plan.alloc.rb.start;
  pdu.freq.n_vrb = plan.alloc.rb.n_rb;
  pdu.vrb_interleaved = plan.alloc.vrb_interleaved;
  pdu.vrb_bundle_size = 2;
  pdu.vrb_context = sending.sib1 ? phy::kVrbType0Css : phy::kVrbCss;
  pdu.coreset_start_prb = layout_.cell.coreset0_start_rb;
  pdu.n_bwp_init_rb = layout_.cell.coreset0_n_rb;
  pdu.start_symbol = plan.time.start_symbol;
  pdu.n_symbols = plan.time.n_symbols;
  pdu.rate_match_ssb = !sending.sib1;
  request.dl_tti.pdsch.push_back(pdu);
  request.tx_data.tbs.push_back({.pdu_index = pdu.pdu_index, .tb = tb});
}

}  // namespace gstack::ran
