#pragma once

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>

#include "common/buffer/pool.h"
#include "common/rt/rt_path.h"
#include "common/time/slot_point.h"
#include "phy/api/messages.h"
#include "ran/api/types.h"
#include "ran/mac/dci/dci.h"
#include "ran/mac/harq/harq_entity.h"
#include "ran/mac/sched/grid/cell_layout.h"
#include "ran/mac/sched/grid/dl_grid.h"
#include "ran/mac/sched/pdcch/pdcch_allocator.h"
#include "ran/mac/tables/tbs.h"

namespace gstack::ran {

// TS 38.321 V17.15.0 Table 7.1-1
inline constexpr Rnti kPRnti = 0xFFFE, kSiRnti = 0xFFFF;

// DMRS symbols of a PDSCH or PUSCH of mapping type A with one front-loaded symbol in symbol 2,
// dmrs-AdditionalPosition pos2 and no hopping: TS 38.211 V17.11.0 Tables 7.4.1.1.2-3 and
// 6.4.1.1.3-3, which agree here. Before RRC and with DCI 0_0 and 1_0 it is always pos2
// (TS 38.214 V17.16.0 5.1.6.2, 6.2.2). end_symbol: l_d, the first symbol after the allocation.
GSTACK_RT constexpr uint16_t dmrs_symbols_pos2(uint32_t end_symbol) noexcept {
  return end_symbol >= 13   ? 1U << 2 | 1U << 7 | 1U << 11
         : end_symbol >= 10 ? 1U << 2 | 1U << 6 | 1U << 9
         : end_symbol >= 8  ? 1U << 2 | 1U << 7
                            : 1U << 2;
}

// The PDSCHs that DCI 1_0 schedules in a common search space for UEs that the cell does not know
// yet: system information, paging, RAR and Msg4 (ran-protocols.md 2.4 to 2.6). They lie in CORESET
// 0, not interleaved, and use QPSK, because nobody has reported a channel quality.
//
// Such a UE knows nothing of the CSI-RS and expects data in their REs: TS 38.211 V17.11.0 7.3.1.5
// spares them only for C-RNTI and the like. So a slot with CSI-RS has none of these PDSCHs.
class CommonPdsch {
 public:
  struct Plan {
    SlotPoint slot;
    TimeAlloc time;
    PdschAlloc alloc;  // for the DCI
    uint8_t n_data_symbols;
    uint32_t tb_bytes;
  };
  struct Sending {
    Rnti rnti;
    bool sib1;
    uint8_t rv;
    bool new_data;
  };
  static constexpr uint32_t kMaxSiBytes = 2976 / 8;  // TS 38.214 V17.16.0 5.1.3.2
  static constexpr uint8_t kMaxMcs = 9;              // the last one with QPSK

  CommonPdsch(const CellLayout& layout, const TbsTable& tbs, DlGrid& grid, PdcchAllocator& pdcch,
              BufferPool& tb_dl) noexcept;

  const FallbackDci& dci() const noexcept { return dci_; }

  // Whether the slot has room for one at all, and no CSI-RS
  GSTACK_RT bool is_open(SlotPoint slot) const noexcept;
  // The lowest MCS that has RBs for a TB of at least `bytes`, and the fewest RBs. nullopt: not in
  // this slot. The time is that of the longest entry of CellConfig.pdsch_alloc.
  GSTACK_RT std::optional<Plan> plan(SlotPoint slot, size_t bytes,
                                     size_t max_tb_bytes = SIZE_MAX) const noexcept;
  // The same with the default table A of the Type0-PDCCH common search space
  GSTACK_RT std::optional<Plan> plan_sib1(SlotPoint slot, size_t bytes) const noexcept;
  // Other RBs for the same TB; nullopt also if the slot is shorter than the first one.
  GSTACK_RT std::optional<Plan> plan_repetition(SlotPoint slot, const HarqTb& tb) const noexcept;

  // The first level of the list that has a free candidate, none of its PRBs in keep_free
  GSTACK_RT std::optional<PdcchPlace> find_pdcch(SlotPoint slot, SearchSpace space,
                                                 std::initializer_list<uint8_t> levels,
                                                 const RbMask& keep_free = {}) const noexcept;

  // A block of the size of the TB; empty if the pool is.
  GSTACK_RT BufferPtr block(uint32_t tb_bytes) noexcept;
  // Takes the RBs and appends the PDSCH and its TB, whose right it takes over, to the request.
  GSTACK_RT void add(const Plan& plan, const Sending& sending, BufferRef tb,
                     phy::DlSlotRequest& request) noexcept;

 private:
  std::optional<Plan> fit(SlotPoint slot, const TimeAlloc& time, uint8_t time_alloc, size_t bytes,
                          size_t max_tb_bytes) const noexcept;

  const CellLayout& layout_;
  const TbsTable& tbs_;
  DlGrid& grid_;
  PdcchAllocator& pdcch_;
  BufferPool& tb_dl_;
  FallbackDci dci_;
  uint32_t tbs_lbrm_bytes_;
};

}  // namespace gstack::ran
