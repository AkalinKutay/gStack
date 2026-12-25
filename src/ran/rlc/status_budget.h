#pragma once

#include <cstdint>
#include <optional>

#include "common/rt/rt_path.h"
#include "common/time/slot_point.h"

namespace gstack::ran::rlc {

// The work that all bearers of the cell together may put into STATUS PDUs in one slot. A peer can
// make every bearer it has owe a long report at the same time; those that find nothing left wait
// for the next slot. MAC asks the bearers in the same order in every slot, so the first ones could
// use up all of it each time: while others wait, a bearer that has had its turn gets no second one.
class StatusBudget {
 public:
  // In bytes written and words of the window searched. A report begins as long as this is not used
  // up. The largest one is 2048 bytes and some 3400 words: the 2048 of the window, and two more for
  // each of 681 NACKs.
  static constexpr uint32_t kWorkPerSlot = 6144;

  // Whether a bearer may make its report now. last_turn: kept by the bearer for this object, 0 at
  // first.
  GSTACK_RT bool admit(uint64_t& last_turn, SlotPoint slot) noexcept {
    if (slot_ != slot) {
      slot_ = slot;
      work_ = 0;
      others_wait_ = refused_;
      refused_ = false;
      round_ += others_wait_ ? 0U : 1U;
    }
    const bool had_turn = last_turn == round_;
    if (work_ >= kWorkPerSlot || (had_turn && others_wait_)) {
      refused_ = refused_ || !had_turn;
      return false;
    }
    last_turn = round_;
    return true;
  }
  GSTACK_RT void spend(uint32_t work) noexcept { work_ += work; }

  uint32_t work_in_slot() const noexcept { return work_; }

 private:
  std::optional<SlotPoint> slot_;
  uint32_t work_ = 0;
  uint64_t round_ = 0;  // ends with a slot in which nobody had to wait for the first turn in it
  bool others_wait_ = false, refused_ = false;  // from the slot before, in this one
};

}  // namespace gstack::ran::rlc
