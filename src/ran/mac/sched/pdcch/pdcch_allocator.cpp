#include "ran/mac/sched/pdcch/pdcch_allocator.h"

#include <bit>

namespace gstack::ran {
namespace {

constexpr uint16_t kRegsPerCce = 6;  // one symbol: also RBs

// TS 38.213 V17.14.0 Table 10.1-1
constexpr uint8_t type0_candidates(uint8_t aggregation_level) noexcept {
  return aggregation_level == 4 ? 4 : aggregation_level == 8 ? 2 : aggregation_level == 16 ? 1 : 0;
}

}  // namespace

PdcchAllocator::PdcchAllocator(const CellLayout& layout, DlGrid& grid) noexcept
    : layout_(layout), grid_(grid) {
  const CellConfig& cell = layout.cell;
  constexpr uint8_t kInterleaver = 2;  // R; L is 6 (phy.md 2.2)
  Coreset coreset{};
  coreset.pdu.bwp_start_crb =
      static_cast<uint16_t>(cell.phy.offset_to_carrier + cell.coreset0_start_rb);
  coreset.pdu.bwp_size = cell.coreset0_n_rb;
  coreset.pdu.n_symbols = 1;
  coreset.pdu.cce_reg_mapping = phy::kCceRegInterleaved;
  coreset.pdu.reg_bundle_size = kRegsPerCce;
  coreset.pdu.interleaver_size = kInterleaver;
  coreset.pdu.shift_index = cell.phy.phys_cell_id;
  coreset.pdu.coreset_type = phy::kCoreset0;
  coreset.pdu.precoder_granularity = phy::kPrecoderRegBundle;
  coreset.n_cce = static_cast<uint8_t>(cell.coreset0_n_rb / kRegsPerCce);
  // TS 38.211 V17.11.0 7.3.2.2: CCE x = c R + r is REG bundle (r C + c + n_shift) mod N.
  const size_t n_columns = size_t{coreset.n_cce} / kInterleaver;
  for (size_t cce = 0; cce < coreset.n_cce; ++cce) {
    const size_t bundle =
        (cce % kInterleaver * n_columns + cce / kInterleaver + cell.phy.phys_cell_id) %
        coreset.n_cce;
    coreset.cces[cce] = RbMask::range(cell.coreset0_start_rb + bundle * kRegsPerCce, kRegsPerCce);
  }
  coresets_.push_back(coreset);
}

void PdcchAllocator::set_ue(UeIndex ue, Rnti c_rnti, const PdcchConfig& config) noexcept {
  // PDSCH starts in symbol 1 (2.2).
  GSTACK_ASSERT(config.coreset_symbols == 1 && config.coreset_id != 0);
  GSTACK_ASSERT(static_cast<size_t>(ue) < kMaxUe);
  uint8_t place = 1;
  while (place < coresets_.size() &&
         coresets_[place].pdu.freq_domain_bitmap != config.coreset_rb_bitmap) {
    ++place;
  }
  if (place == coresets_.size()) {
    Coreset coreset{};
    coreset.pdu.bwp_start_crb = layout_.cell.phy.offset_to_carrier;
    coreset.pdu.bwp_size = layout_.cell.phy.carrier_n_rb;
    coreset.pdu.n_symbols = 1;
    coreset.pdu.freq_domain_bitmap = config.coreset_rb_bitmap;
    coreset.pdu.cce_reg_mapping = phy::kCceRegNonInterleaved;
    coreset.pdu.reg_bundle_size = kRegsPerCce;
    coreset.pdu.interleaver_size = 2;  // not read
    coreset.pdu.coreset_type = phy::kCoresetOther;
    coreset.pdu.precoder_granularity = phy::kPrecoderRegBundle;
    // Group 0 is the first one of 6 CRBs that lies in the bandwidth part, TS 38.213 V17.14.0 10.1.
    const size_t offset = layout_.cell.phy.offset_to_carrier;
    const size_t first = (offset + kRegsPerCce - 1) / kRegsPerCce * kRegsPerCce - offset;
    for (uint64_t groups = config.coreset_rb_bitmap; groups != 0;) {
      const auto group = static_cast<size_t>(std::countl_zero(groups)) - (64 - 45);
      groups &= ~(uint64_t{1} << (44 - group));
      GSTACK_ASSERT(coreset.n_cce < kMaxCce);
      const RbMask prbs = RbMask::range(first + group * kRegsPerCce, kRegsPerCce);
      GSTACK_ASSERT(prbs.without(layout_.carrier).empty() && "CORESET outside of the carrier");
      coreset.cces[coreset.n_cce++] = prbs;
    }
    coresets_.push_back(coreset);
  }
  ues_[static_cast<size_t>(ue)] = {.c_rnti = c_rnti,
                                   .coreset = place,
                                   .coreset_id = config.coreset_id,
                                   .candidates = config.candidates,
                                   .scrambling_id = config.dmrs_scrambling_id};
}

std::optional<PdcchPlace> PdcchAllocator::find(SlotPoint slot, const Coreset& coreset,
                                               uint32_t hash, uint8_t aggregation_level,
                                               uint8_t n_candidates,
                                               const RbMask& keep_free) const noexcept {
  const RbMask closed = grid_.pdcch_busy(slot, coreset.pdu.n_symbols) | keep_free;
  for (const uint8_t first : cce_candidates(hash, coreset.n_cce, aggregation_level, n_candidates)) {
    RbMask prbs;
    for (size_t cce = first; cce < size_t{first} + aggregation_level; ++cce) {
      prbs |= coreset.cces[cce];
    }
    if (!prbs.intersects(closed)) {
      return PdcchPlace{.space = SearchSpace::Common,
                        .ue = kNoUe.index,
                        .first_cce = first,
                        .aggregation_level = aggregation_level,
                        .prbs = prbs};
    }
  }
  return std::nullopt;
}

std::optional<PdcchPlace> PdcchAllocator::find_common(SlotPoint slot, SearchSpace space,
                                                      uint8_t aggregation_level,
                                                      const RbMask& keep_free) const noexcept {
  GSTACK_ASSERT(space != SearchSpace::UeSpecific);
  uint8_t n_candidates = 0;
  if (space == SearchSpace::Type0) {
    // TS 38.213 V17.14.0 13 with searchSpaceZero 0 and SSB 0: n0 = 0 and the slot after it, in
    // even frames
    const bool is_monitored = slot.sfn % 2 == 0 && slot.slot < 2;
    n_candidates = is_monitored ? type0_candidates(aggregation_level) : uint8_t{0};
  } else if (aggregation_level == 4) {
    n_candidates = layout_.cell.css_al4_candidates;
  } else if (aggregation_level == 8) {
    n_candidates = layout_.cell.css_al8_candidates;
  }
  std::optional<PdcchPlace> place =
      find(slot, coresets_[0], kCssHash, aggregation_level, n_candidates, keep_free);
  if (place) {
    place->space = space;
  }
  return place;
}

std::optional<PdcchPlace> PdcchAllocator::find_ue(SlotPoint slot, UeIndex ue,
                                                  uint8_t aggregation_level,
                                                  const RbMask& keep_free) const noexcept {
  GSTACK_ASSERT(static_cast<size_t>(ue) < kMaxUe && std::has_single_bit(aggregation_level) &&
                aggregation_level <= 16);
  const Ue& config = ues_[static_cast<size_t>(ue)];
  GSTACK_ASSERT(config.coreset != 0 && "UE without PdcchConfig");
  std::optional<PdcchPlace> place =
      find(slot, coresets_[config.coreset], uss_hash(config.c_rnti, config.coreset_id, slot.slot),
           aggregation_level,
           config.candidates[static_cast<size_t>(std::countr_zero(aggregation_level))], keep_free);
  if (place) {
    place->space = SearchSpace::UeSpecific;
    place->ue = ue;
  }
  return place;
}

void PdcchAllocator::add(SlotPoint slot, const PdcchPlace& place, Rnti rnti,
                         const DciPayload& payload, Pdcchs& pdcchs) noexcept {
  const bool is_common = place.space != SearchSpace::UeSpecific;
  const Ue* ue = is_common ? nullptr : &ues_[static_cast<size_t>(place.ue)];
  const Coreset& coreset = coresets_[is_common ? 0 : ue->coreset];
  grid_.add_pdcch(slot, place.prbs, coreset.pdu.n_symbols);

  phy::PdcchPdu* pdu = nullptr;
  for (phy::PdcchPdu& present : pdcchs) {
    if (present.coreset_type == coreset.pdu.coreset_type &&
        present.freq_domain_bitmap == coreset.pdu.freq_domain_bitmap) {
      pdu = &present;
    }
  }
  if (pdu == nullptr) {
    pdcchs.push_back(coreset.pdu);
    pdu = &pdcchs[pdcchs.size() - 1];
  }
  // TS 38.211 V17.11.0 7.3.2.3: pdcch-DMRS-ScramblingID and the C-RNTI only in a UE-specific search
  // space
  pdu->dci.push_back(
      {.rnti = rnti,
       .scrambling_id = is_common ? layout_.cell.phy.phys_cell_id : ue->scrambling_id,
       .scrambling_rnti = is_common ? Rnti{0} : ue->c_rnti,
       .cce_index = place.first_cce,
       .aggregation_level = place.aggregation_level,
       .power_offset_db = 0,
       .payload_bits = payload.n_bits,
       .payload = payload.bits});
}

}  // namespace gstack::ran
