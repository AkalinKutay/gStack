#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>

#include "common/rt/rt_path.h"
#include "common/time/slot_point.h"
#include "common/types.h"

namespace gstack::ran {

// Accumulated TPC commands, TS 38.213 V17.14.0 Tables 7.1.1-1 and 7.2.1-1, in dB; the place is the
// value of the field.
inline constexpr int8_t kTpcDb[4] = {-1, 0, 1, 3};
inline constexpr uint8_t kTpcNone = 1;

// Closed loop for the PUSCH or the PUCCH of a UE (ran-protocols.md 2.9). It filters the received
// SINR and knows which slots a command counts from: until a transmission with it was heard there is
// no second one, so a command is never given twice for the same error.
class PowerLoop {
 public:
  // slot: of the PUSCH or PUCCH
  GSTACK_RT void on_sinr(SlotPoint slot, float sinr_db) noexcept {
    if (!sinr_db_) {
      sinr_db_ = sinr_db;
    }
    if (pending_db_ != 0 && slot_distance(slot, counts_from_) >= 0) {
      *sinr_db_ += static_cast<float>(pending_db_);
      pending_db_ = 0;
    }
    constexpr float kWeight = 0.25F;  // 4 transmissions, about 10 ms of continuous traffic
    *sinr_db_ += kWeight * (sinr_db - *sinr_db_);
  }
  // nullopt: nothing was heard yet
  GSTACK_RT std::optional<float> sinr_db() const noexcept { return sinr_db_; }
  GSTACK_RT int8_t pending_db() const noexcept { return pending_db_; }

  // Field value for a DCI whose command counts from the slot on. below, above: distances in dB to
  // the ends of the range that the SINR may be in; negative: it is inside.
  GSTACK_RT uint8_t command(SlotPoint counts_from, float below, float above) noexcept {
    constexpr float kWindowDb = 1;  // (2.9)
    if (!sinr_db_ || pending_db_ != 0) {
      return kTpcNone;
    }
    const uint8_t field = below > 3 ? 3 : below > kWindowDb ? 2 : above > kWindowDb ? 0 : kTpcNone;
    pending_db_ = kTpcDb[field];
    counts_from_ = counts_from;
    return field;
  }

 private:
  std::optional<float> sinr_db_;
  int8_t pending_db_ = 0;
  SlotPoint counts_from_{};
};

}  // namespace gstack::ran
