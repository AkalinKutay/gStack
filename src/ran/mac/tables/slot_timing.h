#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "common/result.h"
#include "common/rt/rt_path.h"
#include "common/time/slot_point.h"
#include "common/types.h"
#include "ran/api/config.h"

// Which slot may refer to which, made once from the TDD pattern (ran-protocols.md 2.2, 2.3).
// Tables are by the slot in the TDD period; K1, K2 and the leads count slots.
namespace gstack::ran {

inline constexpr uint8_t kMaxK1 = 8;  // dl-DataToUL-ACK is {1 ... 8}, as in DCI format 1_0
inline constexpr uint8_t kNoRow = 0xFF;

struct DlSlotTiming {
  uint8_t pdsch_row = 0;  // of CellConfig.pdsch_alloc: the longest that fits; kNoRow: no DL data
  // The K1 the scheduler uses: UL slots get equal shares of the DL slots and a later PDSCH is never
  // acknowledged before an earlier one (TS 38.214 V17.16.0 5.1). 0: no HARQ feedback is possible.
  uint8_t k1 = 0;
  StaticVector<uint8_t, kMaxK1> k1_values;       // all that leave the UE enough time
  StaticVector<uint8_t, kMaxK1> k1_values_msg4;  // the same for the PDSCH of Msg4
  // Rows of CellConfig.pusch_alloc: for a grant in DCI format 0_0 or 0_1 in this slot
  StaticVector<uint8_t, 8> pusch_rows;
  // and for the grant in an RAR whose PDSCH is in this slot. Msg3 is in slot n + K2 + kMsg3Delta.
  StaticVector<uint8_t, 8> msg3_rows;
};
inline constexpr uint8_t kMsg3Delta = 3;  // TS 38.214 V17.16.0 Table 6.1.2.1.1-5, 30 kHz

struct UlSlotTiming {
  uint8_t last_grant_lead;  // from the last DL slot that can grant a PUSCH here; 0: none can
  uint8_t pusch_due_lead;   // to the tick k* (2.3), UlTtiRequest.pusch_due; 0: no PUSCH here
};

struct SlotTiming {
  uint8_t period_slots = 0;
  std::array<DlSlotTiming, kSlotsPerFrame> dl;
  std::array<UlSlotTiming, kSlotsPerFrame> ul{};

  GSTACK_RT const DlSlotTiming& dl_at(SlotPoint slot) const noexcept {
    return dl[size_t{slot.slot} % period_slots];
  }
  GSTACK_RT const UlSlotTiming& ul_at(SlotPoint slot) const noexcept {
    return ul[size_t{slot.slot} % period_slots];
  }
};

// invalid_argument: a TDD pattern that is none or leaves no DL slot with HARQ feedback or no grant.
Result<SlotTiming> make_slot_timing(const CellConfig& cell);

}  // namespace gstack::ran
