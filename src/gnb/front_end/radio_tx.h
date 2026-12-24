#pragma once

#include <atomic>
#include <cstdint>

#include "common/rt/rt_path.h"
#include "common/trace/trace.h"
#include "common/types.h"
#include "gnb/front_end/radio_monitor.h"
#include "gnb/front_end/radio_shared.h"
#include "phy/api/rings.h"

namespace gstack::gnb {

// Loop of radio-tx: hands every slot to the radio, in order, and is the only place that decides
// whether a DL slot was on air (platform.md 3.5). A slot that L1 did not deliver until the cutoff
// goes out as zeros, so the burst and the antenna switch stay as they are. ran-slot learns of every
// slot that was not on air by one SlotMissed. Keeps the state of the radio.
class RadioTx {
 public:
  explicit RadioTx(const RadioEnvironment& env);

  // Set-up thread, while the loop does not run. slot: the first one that is sent.
  void start(int64_t slot) noexcept;

  // One slot. false: the thread is to end.
  GSTACK_RT bool run_once(const std::atomic<bool>& stop) noexcept;

 private:
  bool wait_for_step(int64_t slot, const std::atomic<bool>& stop) noexcept;
  GSTACK_RT int64_t cutoff_ns(int64_t slot) const noexcept;
  // Realtime mode, a slot without DL symbols: without a cell it is not sent before its cutoff. A
  // cell that starts meanwhile may need it for the lead of its first burst.
  GSTACK_RT void wait_without_cell(int64_t slot, const std::atomic<bool>& stop) noexcept;
  // The slot from L1. nullptr: it did not come until the cutoff, or it never will.
  GSTACK_RT const phy::TxSlot* take(int64_t slot, const std::atomic<bool>& stop) noexcept;
  // First slot that the cell sends, as far as slot `now` can know. kNoSlot: there is no cell.
  GSTACK_RT int64_t first_of_cell(int64_t now) const noexcept;
  GSTACK_RT radio::TxChunk make_chunk(int64_t slot, bool has_samples, int64_t cell) const noexcept;
  // false: the thread is to end.
  GSTACK_RT bool send(const radio::TxChunk& chunk, int64_t slot, bool expected,
                      const std::atomic<bool>& stop) noexcept;
  bool end_reception(int64_t slot, const std::atomic<bool>& stop) noexcept;

  GSTACK_RT void apply_events(int64_t now) noexcept;
  GSTACK_RT void apply(const radio::RadioEvent& event) noexcept;
  GSTACK_RT void lose_slot(int64_t slot) noexcept;
  GSTACK_RT void report_missed(int64_t slot) noexcept;
  GSTACK_RT void publish(RadioStatus status) noexcept;

  RadioEnvironment env_;
  const AlignedVector<cs16> zeros_;  // one slot
  const trace::EventId transmit_event_;
  RadioMonitor monitor_;
  RadioStatus published_;

  int64_t first_ = 0, next_ = 0;
  phy::TxSlot from_l1_{};
  bool has_from_l1_ = false;                     // taken from the ring, but not sent yet
  bool burst_open_ = false;                      // the device waits for the rest of a burst
  bool resumes_ = false;                         // after a late slot the radio starts it again
  bool device_down_ = false;                     // given up; no calls any more
  bool missed_reported_ = false;                 // for the slot at hand
  StaticVector<radio::RadioEvent, 256> events_;  // stepped mode: not due yet
};

}  // namespace gstack::gnb
