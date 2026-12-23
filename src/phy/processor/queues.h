#pragma once

#include <cstdint>
#include <type_traits>

#include "common/buffer/spsc_ring.h"
#include "common/time/slot_point.h"
#include "phy/api/messages.h"
#include "phy/common/limits.h"

// Rings between the threads of CpuL1 (phy.md 6.1, 6.4).
namespace gstack::phy {

struct CellContext;  // tables of one configuration; never changes after Config has built it

inline constexpr uint8_t kUlGrids = 4, kNoGrid = 0xFF;

// NOLINTNEXTLINE(cppcoreguidelines-pro-type-member-init): a message as in phy/api/messages.h
struct UlSlotJob {
  enum class Type : uint8_t { Slot, Late, Config, Start, Stop, Step } type;
  uint8_t grid;                // Slot: 0 ... kUlGrids - 1, passed on with the job; else kNoGrid
  uint32_t lost_samples;       // of the slot; if any, every PDU ends as NotProcessed
  bool has_next;               // Slot only: slot + 1 is an UL slot and its request is here
  const CellContext* context;  // Config only
  UlTtiRequest request;        // Slot and Late
  UlTtiRequest next;           // with has_next: only for the joint iteration plan (phy.md 5.4)
};
static_assert(std::is_trivially_copyable_v<UlSlotJob>);

// A control request on its way through the threads: l1-dl -> l1-rx -> l1-ul -> l1-dl. Step is
// the end of an L1::step(): when it is back, every thread has emptied its rings.
struct L1Control {
  enum class Type : uint8_t { Config, Start, Stop, Step } type;
  const CellContext* context;  // Config only
};
static_assert(std::is_trivially_copyable_v<L1Control>);

using L1CtlRing = SpscRing<L1Control, 4>;        // l1_ctl: l1-dl -> l1-rx
using UlJobRing = SpscRing<UlSlotJob, 8>;        // ul_job: l1-rx -> l1-ul
using GridFreeRing = SpscRing<uint8_t, 8>;       // grid_free: l1-ul -> l1-rx; grid number
using L1AckRing = SpscRing<L1Control::Type, 4>;  // l1_ack: l1-ul -> l1-dl; the request done
using L1StepRing = SpscRing<SlotPoint, 1>;       // l1_step: caller of step() -> l1-dl; dl_due

// The plan has room for every PUSCH of a slot. phy/ldpc does not see phy/api (phy.md 7), so this is
// the first place that knows both limits.
static_assert(kMaxPlanTb == kMaxPusch);

}  // namespace gstack::phy
