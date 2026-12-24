#pragma once

#include <cstdint>
#include <vector>

#include "common/result.h"
#include "common/rt/rt_path.h"
#include "common/time/slot_point.h"
#include "phy/api/messages.h"

namespace gstack::gnb {

// What the radio does in a slot of the TDD period.
struct SlotPlan {
  uint16_t dl_symbols = 0, ul_symbols = 0;  // bit i: OFDM symbol i
  // A burst that is on air when the slot begins ends at this sample, with the zeros of its tail
  // (platform.md 1.3); 0: there is none.
  uint32_t burst_end = 0;
  bool burst_continues = false;  // it goes on in the next slot
};

// Slots on the sample axis (platform.md 2.5) and their directions. Slots are counted without
// wrapping, see slot_point().
class CellTiming {
 public:
  struct Config {
    uint32_t sample_rate_hz = 0, slot_samples = 0;
    uint32_t n_ta_offset_tc = 0;
    uint32_t tx_lead_samples = 0, tx_tail_samples = 0;
    phy::TddPattern tdd{};
  };
  // Bursts follow from the pattern alone: the antenna switches at the same places in every period,
  // whatever is sent.
  static Result<CellTiming> create(const Config& config);

  GSTACK_RT uint32_t slot_samples() const noexcept { return slot_samples_; }
  GSTACK_RT uint32_t tx_lead_samples() const noexcept { return tx_lead_; }  // zeros before a burst
  GSTACK_RT const SlotPlan& plan(int64_t slot) const noexcept {
    return plans_[slot_index(slot_point(slot)) % plans_.size()];
  }

  // The UL window of a slot begins N_TA,offset before its first DL sample.
  GSTACK_RT SampleTime rx_start(int64_t slot) const noexcept {
    return slot_start_sample(slot, slot_samples_) - n_ta_;
  }
  GSTACK_RT int64_t rx_slot(SampleTime t) const noexcept {
    return slot_count_at(t + n_ta_, slot_samples_);
  }

 private:
  CellTiming() = default;

  uint32_t slot_samples_ = 0, tx_lead_ = 0;
  int64_t n_ta_ = 0;
  std::vector<SlotPlan> plans_;  // one TDD period
};

}  // namespace gstack::gnb
