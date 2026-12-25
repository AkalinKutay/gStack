#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

#include "common/exec/worker_pool.h"
#include "common/rt/rt_path.h"
#include "common/time/slot_clock.h"
#include "common/time/slot_point.h"
#include "common/types.h"
#include "phy/api/messages.h"
#include "phy/processor/control_cell.h"
#include "phy/uplink/pusch_grant.h"

namespace gstack::phy {

// A PUSCH that L1 can receive.
struct GrantedPusch {
  const PuschPdu* pdu;
  const PuschGrant* grant;
};

// An UL slot whose request is here and whose samples are still to come.
struct ComingSlot {
  const UlTtiRequest* request;
  std::span<const GrantedPusch> puschs;  // those of the request that are valid
};

// When l1-ul and l1-rx keep the LDPC workers on their CPUs from running.
struct UlBusyWindows {
  StaticVector<BusyWindow, 1> l1_ul;
  StaticVector<BusyWindow, kSymbolsPerSlot + 2> l1_rx;  // ascending
};

// The time table of UL decoding (phy.md 5.4): when a TB can start, when it has to end, and what the
// two threads of the UL do meanwhile. All in ns of SlotClock::now_ns(), with the worst durations of
// the budget there; a wake-up takes 37 us.
class UlSchedule {
 public:
  explicit UlSchedule(const SlotClock& clock) noexcept : clock_(clock) {}

  GSTACK_RT void configure(const CellContext& cell) noexcept;

  GSTACK_RT int64_t start_ns(SlotPoint slot) const noexcept;
  // t_son: no code block runs any longer. What is left until the tick pusch_due is for the report.
  GSTACK_RT int64_t deadline_ns(SlotPoint pusch_due) const noexcept;
  // The iteration plan has to end earlier, by what its calendar does not know.
  GSTACK_RT int64_t plan_deadline_ns(SlotPoint pusch_due) const noexcept;

  // RM_i: rate dematching and HARQ combining of a TB in l1-ul.
  GSTACK_RT static int64_t rate_recovery_ns(const PuschPdu& pdu, const PuschGrant& grant) noexcept;

  // When l1-ul can begin with the rate dematching of the slot if its samples come at once.
  GSTACK_RT int64_t earliest_ready_ns(const ComingSlot& coming) const noexcept;

  // coming: the next UL slot, whose samples are taken to come as late as they may; nullptr: none.
  // prach_ns: when l1-rx has begun with the PRACH of the slot before; 0: it has none.
  GSTACK_RT UlBusyWindows busy_windows(const ComingSlot* coming, int64_t prach_ns) const noexcept;

 private:
  struct Budget {
    int64_t ofdm_symbol_ns, pusch_ns, prach_ns;
  };

  // The front end of l1-ul up to the UCI of the last PUSCH.
  int64_t front_end_ns(const UlTtiRequest& request) const noexcept;

  const SlotClock& clock_;
  Budget budget_{};
  const CellContext* cell_ = nullptr;
};

}  // namespace gstack::phy
