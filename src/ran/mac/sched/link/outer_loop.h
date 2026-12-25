#pragma once

#include <algorithm>
#include <cstdint>

#include "common/rt/rt_path.h"
#include "common/types.h"
#include "ran/api/types.h"
#include "ran/api/ue_config.h"
#include "ran/mac/harq/harq_entity.h"
#include "ran/mac/sched/link/sinr.h"

namespace gstack::ran {

// Outer loop link adaptation of one direction (ran-protocols.md 2.9): an offset on the SINR that
// moves with the results of initial transmissions until the share of NACKs is the target.
class OuterLoop {
 public:
  OuterLoop(float step_db, float target_bler) noexcept
      : down_(step_db), up_(step_db * target_bler / (1 - target_bler)) {
    GSTACK_ASSERT(step_db > 0 && target_bler > 0 && target_bler < 1);
  }

  // The SINR from the CQI or from the receiver, and what MCS it can be used for: the offset does
  // not leave the range in which it changes the MCS, or it would need long to come back.
  GSTACK_RT void set_sinr(float sinr_db) noexcept { sinr_db_ = sinr_db; }
  GSTACK_RT void set_range(float lowest_db, float highest_db) noexcept {
    lowest_ = lowest_db;
    highest_ = highest_db;
  }
  // What was learned is about another place, or nothing tells how the SINR is now.
  GSTACK_RT void start_over(float sinr_db) noexcept {
    sinr_db_ = sinr_db;
    offset_ = 0;
  }
  GSTACK_RT float sinr_db() const noexcept { return sinr_db_ + offset_; }
  GSTACK_RT float offset_db() const noexcept { return offset_; }

  // A new TB. at_limit: its MCS was the one for sinr_db(). An ACK for a lower one, for example
  // because of the limit on code blocks, does not show that more would do.
  GSTACK_RT void on_sent(uint8_t harq_id, bool at_limit) noexcept {
    GSTACK_ASSERT(harq_id < kMaxHarq);
    const auto bit = static_cast<uint16_t>(1U << harq_id);
    at_limit_ = static_cast<uint16_t>(at_limit ? at_limit_ | bit : at_limit_ & ~bit);
  }
  GSTACK_RT void on_result(uint8_t harq_id, Olla result) noexcept {
    GSTACK_ASSERT(harq_id < kMaxHarq);
    if (result == Olla::Nack) {
      offset_ = std::max(offset_ - down_, std::min(offset_, lowest_ - sinr_db_));
    } else if (result == Olla::Ack && (uint32_t{at_limit_} >> harq_id & 1U) != 0) {
      offset_ = std::min(offset_ + up_, std::max(offset_, highest_ - sinr_db_));
    }
  }

 private:
  float down_, up_;
  float sinr_db_ = 0, offset_ = 0;
  float lowest_ = -20, highest_ = 40;
  uint16_t at_limit_ = 0;
};

}  // namespace gstack::ran
