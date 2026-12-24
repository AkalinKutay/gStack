#pragma once

#include <cstdint>
#include <span>

#include "common/rt/rt_path.h"
#include "common/types.h"
#include "phy/common/limits.h"

// Joint iteration plan of the UL slots that wait for the LDPC decoder (phy.md 4.1). The rule is the
// same for CpuL1 and CudaL1; only the estimate of the decoding time, Fits, belongs to the back end.
namespace gstack::phy {

inline constexpr uint8_t kMinLdpcIterations = 4;

struct UlPlanTb {
  uint64_t ready_ns;     // earliest start of decoding
  uint64_t active_rows;  // bit r: row r of the base graph
  uint16_t lifting_size;
  uint8_t base_graph;
  uint8_t n_cb;  // only the code blocks still to decode; in raise_ul those still unfinished
};

// NOLINTNEXTLINE(cppcoreguidelines-pro-type-member-init): filled in by the caller
struct UlPlanSlot {
  uint64_t deadline_ns;                    // limit of the plan for the end of decoding
  StaticVector<UlPlanTb, kMaxPlanTb> tbs;  // in the priority order of L2
  // Results of plan_ul; raise_ul starts from the values of the running slot and changes limit only.
  uint8_t accepted;  // bit i: tbs[i] is decoded
  uint8_t limit;     // iterations per code block
};

namespace detail {

// The largest common limit that fits; the smallest one if none does.
template <class Fits>
[[nodiscard]] bool set_common_limit(std::span<UlPlanSlot> slots, uint8_t max_iterations,
                                    const Fits& fits) noexcept {
  const std::span<const UlPlanSlot> plan(slots);
  for (uint8_t limit = max_iterations;; --limit) {
    for (UlPlanSlot& slot : slots) {
      slot.limit = limit;
    }
    if (fits(plan)) {
      return true;
    }
    if (limit == kMinLdpcIterations) {
      return false;
    }
  }
}

// Takes TBs one by one, in slot and priority order, as long as the plan fits with 4 iterations: the
// limit that set_common_limit left behind when nothing fitted.
template <class Fits>
void accept_what_fits(std::span<UlPlanSlot> slots, const Fits& fits) noexcept {
  const std::span<const UlPlanSlot> plan(slots);
  for (UlPlanSlot& slot : slots) {
    slot.accepted = 0;
  }
  for (UlPlanSlot& slot : slots) {
    for (size_t i = 0; i < slot.tbs.size(); ++i) {
      const auto bit = static_cast<uint8_t>(1U << i);
      slot.accepted = static_cast<uint8_t>(slot.accepted | bit);
      if (!fits(plan)) {
        slot.accepted = static_cast<uint8_t>(slot.accepted & ~bit);
      }
    }
  }
}

// Raises the limit of one slot while the whole plan still fits.
template <class Fits>
void raise_limit(std::span<const UlPlanSlot> plan, UlPlanSlot& slot, uint8_t max_iterations,
                 const Fits& fits) noexcept {
  while (slot.limit < max_iterations) {
    ++slot.limit;
    if (!fits(plan)) {
      --slot.limit;
      return;
    }
  }
}

}  // namespace detail

// Sets accepted and limit of the slot that is about to be submitted and, if known, the one after
// it. fits(std::span<const UlPlanSlot>): with the limit of each slot, do its accepted TBs end by
// its deadline_ns? Work submitted before is part of the state behind fits, not of slots.
// One call of fits if everything fits. At most 31 for two slots if fewer iterations never end
// later; the assignment to the CPU workers can break that rule (phy.md 4.1), then at most 34.
template <class Fits>
GSTACK_RT void plan_ul(std::span<UlPlanSlot> slots, uint8_t max_iterations,
                       const Fits& fits) noexcept {
  GSTACK_ASSERT(max_iterations >= kMinLdpcIterations);
  for (UlPlanSlot& slot : slots) {
    slot.accepted = static_cast<uint8_t>((1U << slot.tbs.size()) - 1U);
  }
  if (!detail::set_common_limit(slots, max_iterations, fits)) {
    detail::accept_what_fits(slots, fits);
    // 4 iterations fit now, or nothing is left; either way the limits are valid afterwards.
    static_cast<void>(detail::set_common_limit(slots, max_iterations, fits));
  }
  // The slack goes to the first slot: the second one can still get what the first leaves over, by
  // raise_ul, but not the other way round (orin-nx.md 4.7).
  for (UlPlanSlot& slot : slots) {
    detail::raise_limit(slots, slot, max_iterations, fits);
  }
}

// The running slot is now the only one in the back end: gives it the time that the other one left.
// The limit never falls.
template <class Fits>
GSTACK_RT void raise_ul(UlPlanSlot& running, uint8_t max_iterations, const Fits& fits) noexcept {
  detail::raise_limit({&running, 1}, running, max_iterations, fits);
}

}  // namespace gstack::phy
