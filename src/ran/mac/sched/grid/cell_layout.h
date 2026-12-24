#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "common/result.h"
#include "common/rt/rt_path.h"
#include "common/time/slot_point.h"
#include "common/types.h"
#include "phy/api/messages.h"
#include "ran/api/config.h"
#include "ran/mac/sched/grid/rb_mask.h"
#include "ran/mac/tables/slot_timing.h"

// What the configuration of the cell fixes on the resource grid (ran-protocols.md 2.4, 2.13). Made
// once at start-up and constant from then on. All RBs are PRBs of the carrier, which is also the
// only bandwidth part.
namespace gstack::ran {

// Slots of the grid: 20 ms, the period of the SSB and of the periodic CSI-RS. A slot has the place
// slot_index() mod kGridSlots.
inline constexpr size_t kGridSlots = 40;
inline constexpr uint8_t kSymbolsPerSlot = 14;
// PRBs at either edge of the carrier that only PUCCH uses while a UE has one there (2.13)
inline constexpr uint16_t kPucchBandRbs = 4;

GSTACK_RT constexpr size_t grid_place(SlotPoint slot) noexcept {
  return slot_index(slot) % kGridSlots;
}

struct PrachOccasion {  // one in every frame
  uint8_t slot;
  uint8_t start_symbol, n_symbols;
  RbRange rb;
};

struct CellLayout {
  CellConfig cell{};
  SlotTiming timing{};
  RbMask carrier, coreset0;
  // By grid place and symbol: closed for PDCCH and PDSCH, that is SSB and symbols that are not DL
  std::array<std::array<RbMask, kSymbolsPerSlot>, kGridSlots> dl_closed;
  // By grid place: for PdschPdu.reserved
  std::array<StaticVector<phy::ReservedRe, phy::kMaxReserved>, kGridSlots> csi_rs;
  std::array<bool, kGridSlots> is_ul{};  // only UL symbols
  PrachOccasion prach{};
  // By slot of the TDD period: from the last DL slot that can still have its HARQ-ACK in this UL
  // slot; 0: none has.
  std::array<uint8_t, kSlotsPerFrame> last_ack_lead{};

  GSTACK_RT std::span<const phy::ReservedRe> csi_rs_in(SlotPoint slot) const noexcept {
    const auto& list = csi_rs[grid_place(slot)];
    return {list.data(), list.size()};
  }
  GSTACK_RT bool has_ssb(SlotPoint slot) const noexcept;
};

// invalid_argument: a value of the cell that this scheduler has no layout for; the text names it.
Result<CellLayout> make_cell_layout(const CellConfig& cell);

// K1 of a PDSCH in the slot. The dedicated one is SlotTiming.dl[].k1; Msg4 takes the same if it
// leaves the UE enough time, else the first one that does. 0: no HARQ-ACK is possible.
GSTACK_RT uint8_t k1_of_msg4(const DlSlotTiming& slot) noexcept;

// --- PDSCH -------------------------------------------------------------------------------------

// RBs as a DCI gives them. vrb: PdschAlloc.rb, Dci11.rb, FreqAlloc
struct PdschRbs {
  RbRange vrb;
  uint8_t vrb_context;  // PdschPdu.vrb_context: phy::kVrb*
  bool interleaved;     // in bundles of 2 RBs; not with kVrbDedicated
};
// The PRBs after the VRB-to-PRB mapping of TS 38.211 V17.11.0 7.3.1.6. Empty: the RBs are not in
// the carrier or, for a common search space, not in CORESET 0.
GSTACK_RT RbMask pdsch_prbs(const CellLayout& layout, const PdschRbs& rbs) noexcept;

// PDSCH of SIB1: row 1 of the default table A, TS 38.214 V17.16.0 Table 5.1.2.1.1-2 for
// dmrs-TypeA-Position 2. Value 0 of the field in the DCI.
inline constexpr TimeAlloc kSib1PdschAlloc{.k = 0, .start_symbol = 2, .n_symbols = 12};

// Place in a list of time domain allocations; kNoRow: it is not there.
template <size_t N>
GSTACK_RT uint8_t find_time_alloc(const StaticVector<TimeAlloc, N>& list,
                                  const TimeAlloc& alloc) noexcept {
  for (size_t row = 0; row < list.size(); ++row) {
    if (list[row].k == alloc.k && list[row].start_symbol == alloc.start_symbol &&
        list[row].n_symbols == alloc.n_symbols) {
      return static_cast<uint8_t>(row);
    }
  }
  return kNoRow;
}

// The longest PDSCH that a DL slot has room for, and its place in the lists of the DCI formats:
// CellConfig.pdsch_alloc for 1_0 in the common search space, UeL2Config.pdsch.alloc for 1_1
// (TS 38.214 V17.16.0 Table 5.1.2.1.1-1). kNoRow: not in the list; no PDSCH if not even in the
// first one.
struct PdschTime {
  TimeAlloc alloc;
  uint8_t field_1_0, field_1_1;
};
// ue: nullptr if it has no configuration yet
GSTACK_RT PdschTime pdsch_time(const CellLayout& layout, SlotPoint slot,
                               const UeL2Config* ue) noexcept;

}  // namespace gstack::ran
