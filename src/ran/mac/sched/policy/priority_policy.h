#pragma once

#include <cstdint>
#include <span>

#include "common/rt/rt_path.h"
#include "common/time/slot_point.h"
#include "ran/api/interfaces.h"

namespace gstack::ran {

// The default policy (ran-protocols.md 2.4, 2.4.1): classes A to C in their order, then class D by
// priority level and, for equal levels, proportional fair: the rate the UE would have now over the
// average of what it got.
class PriorityPolicy final : public ISchedulerPolicy {
 public:
  GSTACK_RT void rank_dl(std::span<const UeSchedState> ues, SlotPoint slot,
                         StaticVector<UeIndex, kMaxUe>& out) noexcept override;
  GSTACK_RT void rank_ul(std::span<const UeSchedState> ues, SlotPoint slot,
                         StaticVector<UeIndex, kMaxUe>& out) noexcept override;
};

}  // namespace gstack::ran
