#pragma once

#include <array>
#include <cstdint>
#include <optional>

#include "common/rt/rt_path.h"
#include "common/time/slot_point.h"
#include "common/types.h"
#include "phy/api/messages.h"
#include "ran/api/types.h"
#include "ran/api/ue_config.h"
#include "ran/mac/dci/cce.h"
#include "ran/mac/dci/dci.h"
#include "ran/mac/sched/grid/cell_layout.h"
#include "ran/mac/sched/grid/dl_grid.h"

namespace gstack::ran {

// The search spaces of ran-protocols.md 2.4 and 2.5.
enum class SearchSpace : uint8_t {
  Type0,       // id 0 in CORESET 0: SIB1 and paging, only in slots 0 and 1 of even frames
  Common,      // id 1 in CORESET 0, every slot: RAR, Msg3, Msg4, other SI and fallback DCIs
  UeSpecific,  // id 2 in CORESET 1, every slot: DCI 0_1 and 1_1
};

struct PdcchPlace {
  SearchSpace space = SearchSpace::Common;
  UeIndex ue = kNoUe.index;  // UeSpecific
  uint8_t first_cce = 0, aggregation_level = 0;
  RbMask prbs;
};

// Finds a candidate for a DCI. The two CORESETs overlap in the same symbol, so occupancy is kept by
// REG in the DlGrid.
class PdcchAllocator {
 public:
  using Pdcchs = StaticVector<phy::PdcchPdu, phy::kMaxPdcch>;

  PdcchAllocator(const CellLayout& layout, DlGrid& grid) noexcept;
  PdcchAllocator(const PdcchAllocator&) = delete;
  PdcchAllocator& operator=(const PdcchAllocator&) = delete;

  // Again with every new C-RNTI or PdcchConfig. The configurations of all UEs together have at most
  // 2 different CORESETs; the gNB uses one (2.4).
  GSTACK_RT void set_ue(UeIndex ue, Rnti c_rnti, const PdcchConfig& config) noexcept;

  // First free candidate of the aggregation level; nullopt: there is none. A candidate with a PRB
  // in keep_free is passed over: DL is scheduled first, and without a place held back for it the
  // last UL grant for a slot can find the CORESET full. find_common(): also for a C-RNTI
  GSTACK_RT std::optional<PdcchPlace> find_common(SlotPoint slot, SearchSpace space,
                                                  uint8_t aggregation_level,
                                                  const RbMask& keep_free = {}) const noexcept;
  GSTACK_RT std::optional<PdcchPlace> find_ue(SlotPoint slot, UeIndex ue, uint8_t aggregation_level,
                                              const RbMask& keep_free = {}) const noexcept;

  // Takes the REGs and appends the DCI to a list of the DlSlotRequest: dl_tti.pdcch for DL
  // assignments, paging and PDCCH orders, ul_dci.pdcch for UL grants.
  GSTACK_RT void add(SlotPoint slot, const PdcchPlace& place, Rnti rnti, const DciPayload& payload,
                     Pdcchs& pdcchs) noexcept;

 private:
  static constexpr size_t kMaxCce = 18;  // 106 RBs in one symbol: 17
  struct Coreset {
    phy::PdcchPdu pdu{};  // without DCI
    uint8_t n_cce = 0;
    std::array<RbMask, kMaxCce> cces;
  };
  struct Ue {
    Rnti c_rnti;
    uint8_t coreset;  // place in coresets_
    uint8_t coreset_id;
    std::array<uint8_t, 5> candidates;
    uint16_t scrambling_id;
  };

  std::optional<PdcchPlace> find(SlotPoint slot, const Coreset& coreset, uint32_t hash,
                                 uint8_t aggregation_level, uint8_t n_candidates,
                                 const RbMask& keep_free) const noexcept;

  const CellLayout& layout_;
  DlGrid& grid_;
  StaticVector<Coreset, phy::kMaxPdcch> coresets_;  // CORESET 0 first
  std::array<Ue, kMaxUe> ues_{};
};

}  // namespace gstack::ran
