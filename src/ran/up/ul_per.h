#pragma once

#include <cstdint>

#include "common/rt/rt_path.h"
#include "ran/api/up.h"

namespace gstack::ran::up {

// Notification control of a GBR DRB (ran-protocols.md 2.4.1): compares the UL SDUs that are missing
// in the sequence of COUNT with the packet error rate of the flow, once per averaging window.
class UlPerMonitor {
 public:
  enum class Change : uint8_t { None, NotFulfilled, Fulfilled };

  GSTACK_RT void open(const UlPerTarget& target, bool rlc_am, uint16_t epoch,
                      uint64_t now_us) noexcept;
  // Another target starts a new window. What was reported last stays valid.
  GSTACK_RT void reconfigure(const UlPerTarget& target, uint64_t now_us) noexcept;

  GSTACK_RT void on_sdu(uint16_t epoch, uint32_t count) noexcept {
    if (epoch != epoch_) {
      epoch_ = epoch;
      next_count_ = rlc_am_ ? next_count_ : 0;  // 4.5
    }
    lost_ += count - next_count_;
    ++received_;
    next_count_ = count + 1;
  }
  // NotFulfilled after one window above the rate, Fulfilled after two in a row that keep it. A
  // window without data says nothing.
  GSTACK_RT Change tick(uint64_t now_us) noexcept;

 private:
  void start_window(uint64_t now_us) noexcept;

  UlPerTarget target_{};
  bool rlc_am_ = false;
  uint16_t epoch_ = 0;
  uint32_t next_count_ = 0;
  uint32_t received_ = 0, lost_ = 0;
  uint64_t window_end_us_ = 0;
  bool fulfilled_ = true;
  uint8_t good_windows_ = 0;  // while not fulfilled
};

}  // namespace gstack::ran::up
