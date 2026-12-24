#pragma once

#include <array>
#include <cstdint>

#include "common/rt/rt_path.h"
#include "common/time/slot_point.h"
#include "ran/api/config.h"
#include "ran/mac/sched/grid/cell_layout.h"
#include "ran/mac/sched/grid/rb_mask.h"

namespace gstack::ran {

// REGs of the DL (one RB in one symbol) for kGridSlots slots from the one that is scheduled. It
// holds PDCCH, whose CORESETs overlap, and PDSCH; SSB and all but DL symbols are closed from the
// start. CSI-RS take single REs and close nothing: every PDSCH has CellLayout::csi_rs_in() in
// PdschPdu.reserved.
//
// Find, then add: an add_*() of something that is not free is a programming error.
class DlGrid {
 public:
  explicit DlGrid(const CellLayout& layout) noexcept : layout_(layout) {}
  DlGrid(const DlGrid&) = delete;
  DlGrid& operator=(const DlGrid&) = delete;

  // At the start of every tick, before anything else: the slot to schedule. After a gap, for
  // example Stop and Start, all reservations are gone.
  GSTACK_RT void advance(SlotPoint slot) noexcept;

  // PRBs that are free in all symbols of the PDSCH; none if the slot has 8 PDSCHs already. RB sets
  // of a DCI 1_0 in the common search space lie in CellLayout.coreset0 as well.
  GSTACK_RT RbMask pdsch_free(SlotPoint slot, const TimeAlloc& time) const noexcept;
  // Whether the PRBs of the PDSCH are free after the VRB-to-PRB mapping. Without interleaving it is
  // enough to choose from pdsch_free().
  GSTACK_RT bool is_pdsch_free(SlotPoint slot, const PdschRbs& rbs,
                               const TimeAlloc& time) const noexcept;
  GSTACK_RT void add_pdsch(SlotPoint slot, const PdschRbs& rbs, const TimeAlloc& time) noexcept;

  // The first n_symbols symbols of the slot; for PdcchAllocator
  GSTACK_RT RbMask pdcch_busy(SlotPoint slot, uint8_t n_symbols) const noexcept;
  GSTACK_RT bool is_pdcch_free(SlotPoint slot, const RbMask& prbs,
                               uint8_t n_symbols) const noexcept;
  GSTACK_RT void add_pdcch(SlotPoint slot, const RbMask& prbs, uint8_t n_symbols) noexcept;

 private:
  struct Slot {
    std::array<RbMask, kSymbolsPerSlot> busy;
    uint8_t n_pdsch;
  };

  const Slot& at(SlotPoint slot) const noexcept;
  Slot& at(SlotPoint slot) noexcept;
  void clear(SlotPoint slot) noexcept;
  static RbMask busy_in(const Slot& slot, uint8_t start_symbol, uint8_t n_symbols) noexcept;
  static void take(Slot& slot, const RbMask& prbs, uint8_t start_symbol,
                   uint8_t n_symbols) noexcept;

  const CellLayout& layout_;
  bool started_ = false;
  SlotPoint now_{};
  std::array<Slot, kGridSlots> slots_{};
};

}  // namespace gstack::ran
