#include "ran/mac/sched/grid/dl_grid.h"

namespace gstack::ran {

void DlGrid::clear(SlotPoint slot) noexcept {
  const size_t place = grid_place(slot);
  slots_[place].busy = layout_.dl_closed[place];
  slots_[place].n_pdsch = 0;
}

void DlGrid::advance(SlotPoint slot) noexcept {
  const bool next = started_ && slot_distance(slot, now_) == 1;
  started_ = true;
  now_ = slot;
  for (size_t i = next ? kGridSlots - 1 : 0; i < kGridSlots; ++i) {
    clear(slot + static_cast<int32_t>(i));
  }
}

const DlGrid::Slot& DlGrid::at(SlotPoint slot) const noexcept {
  const int32_t ahead = slot_distance(slot, now_);
  GSTACK_ASSERT(ahead >= 0 && ahead < static_cast<int32_t>(kGridSlots) &&
                "slot is not in the grid");
  return slots_[grid_place(slot)];
}
DlGrid::Slot& DlGrid::at(SlotPoint slot) noexcept {
  const int32_t ahead = slot_distance(slot, now_);
  GSTACK_ASSERT(ahead >= 0 && ahead < static_cast<int32_t>(kGridSlots) &&
                "slot is not in the grid");
  return slots_[grid_place(slot)];
}

RbMask DlGrid::busy_in(const Slot& slot, uint8_t start_symbol, uint8_t n_symbols) noexcept {
  GSTACK_ASSERT(start_symbol + n_symbols <= kSymbolsPerSlot);
  RbMask busy;
  for (size_t symbol = start_symbol; symbol < size_t{start_symbol} + n_symbols; ++symbol) {
    busy |= slot.busy[symbol];
  }
  return busy;
}

void DlGrid::take(Slot& slot, const RbMask& prbs, uint8_t start_symbol,
                  uint8_t n_symbols) noexcept {
  GSTACK_ASSERT(!prbs.empty() && !busy_in(slot, start_symbol, n_symbols).intersects(prbs) &&
                "RBs are not free");
  for (size_t symbol = start_symbol; symbol < size_t{start_symbol} + n_symbols; ++symbol) {
    slot.busy[symbol] |= prbs;
  }
}

RbMask DlGrid::pdsch_free(SlotPoint slot, const TimeAlloc& time) const noexcept {
  const Slot& at_slot = at(slot);
  if (at_slot.n_pdsch == phy::kMaxPdsch || time.n_symbols == 0) {
    return {};
  }
  return layout_.carrier.without(busy_in(at_slot, time.start_symbol, time.n_symbols));
}

bool DlGrid::is_pdsch_free(SlotPoint slot, const PdschRbs& rbs,
                           const TimeAlloc& time) const noexcept {
  const RbMask prbs = pdsch_prbs(layout_, rbs);
  return !prbs.empty() && prbs.without(pdsch_free(slot, time)).empty();
}

void DlGrid::add_pdsch(SlotPoint slot, const PdschRbs& rbs, const TimeAlloc& time) noexcept {
  Slot& at_slot = at(slot);
  GSTACK_ASSERT(at_slot.n_pdsch < phy::kMaxPdsch);
  take(at_slot, pdsch_prbs(layout_, rbs), time.start_symbol, time.n_symbols);
  ++at_slot.n_pdsch;
}

RbMask DlGrid::pdcch_busy(SlotPoint slot, uint8_t n_symbols) const noexcept {
  return busy_in(at(slot), 0, n_symbols);
}
bool DlGrid::is_pdcch_free(SlotPoint slot, const RbMask& prbs, uint8_t n_symbols) const noexcept {
  return !pdcch_busy(slot, n_symbols).intersects(prbs);
}

void DlGrid::add_pdcch(SlotPoint slot, const RbMask& prbs, uint8_t n_symbols) noexcept {
  take(at(slot), prbs, 0, n_symbols);
}

}  // namespace gstack::ran
