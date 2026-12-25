#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <optional>

#include "common/result.h"
#include "common/rt/thread.h"
#include "common/rt/thread_plan.h"
#include "common/time/slot_clock.h"
#include "gnb/front_end/cell_timing.h"
#include "gnb/front_end/front_end_metrics.h"
#include "gnb/front_end/l1_link.h"
#include "gnb/front_end/radio_evt.h"
#include "gnb/front_end/radio_monitor.h"
#include "gnb/front_end/radio_rx.h"
#include "gnb/front_end/radio_shared.h"
#include "gnb/front_end/radio_tx.h"
#include "phy/api/l1.h"
#include "phy/api/messages.h"
#include "radio/api/radio.h"

namespace gstack::gnb {

struct FrontEndConfig {
  radio::RadioConfig radio;                          // with the carrier; also for every restart
  SlotClock::Mode time = SlotClock::Mode::realtime;  // radio.time
  phy::TddPattern tdd{};
  uint32_t n_ta_offset_tc = 25'600;
  uint8_t dl_lead_slots = 2;
  // A DL slot that is not in tx_slot this long before it is on air goes out as zeros (2.6).
  uint32_t tx_cutoff_us = 250;
};

// The threads between the radio and L1: radio-rx, radio-tx and, in realtime mode, radio-evt
// (platform.md 1.3, 2.6, 3.3, 3.5). All calls come from the set-up thread.
//
// Start-up: SlotClock, L1Link, make_radio(), create(), open(), make_l1() with the `realtime` that
// open() returned, L1::open(), start(). Then the set-up thread stays in wait_status():
//   degraded   no new UEs until the state is `running` again; the cell goes on
//   restart    stop the cell - its ticks go on without the radio until L1 has cleared
//              L1Link::running -, then restart() until it succeeds or is_exhausted(), then start
//              the cell again
class FrontEnd {
 public:
  // radio, clock and link outlive the object; the clock is not observed by anybody else.
  static Result<std::unique_ptr<FrontEnd>> create(const FrontEndConfig& config,
                                                  const rt::ThreadPlan& plan, radio::Radio& radio,
                                                  SlotClock& clock, L1Link& link);
  ~FrontEnd();
  FrontEnd(const FrontEnd&) = delete;
  FrontEnd& operator=(const FrontEnd&) = delete;

  Result<radio::RadioCaps> open();
  // Once; afterwards restart() begins a new stream. l1 is open and outlives the object. The first
  // slot received is SFN 0, slot 0.
  Result<void> start(phy::L1& l1);
  // Ends the threads and the stream. In stepped mode ran-slot has to run until it returned.
  void stop() noexcept;

  // One attempt to open and start the same radio again, on the same time axis. The cell has to be
  // stopped. In stepped mode it first lets the ticks without the device come to their end, so that
  // the new stream begins with the same slot every time.
  Result<void> restart();
  // restart() has given up and will not help any more, the process should end: the radio failed for
  // the third time within 60 s, or its stream is at the end (RestartCause::stream_ended). A failure
  // is an attempt that did not succeed, or a stream begun by restart() that did not last for 60 s.
  bool is_exhausted() const noexcept { return exhausted_; }

  RadioStatus status() const noexcept { return shared_.status.load(std::memory_order_acquire); }
  // Returns when the status is no longer `seen`, or after timeout_ms. Logs every change.
  RadioStatus wait_status(RadioStatus seen, uint32_t timeout_ms) noexcept;

 private:
  FrontEnd(const FrontEndConfig& config, const CellTiming& timing, radio::Radio& radio,
           SlotClock& clock, L1Link& link);

  bool stepped() const noexcept { return config_.time == SlotClock::Mode::stepped; }
  Result<void> start_at(int64_t slot);
  Result<void> start_threads();
  void wait_for_last_tick() noexcept;
  Result<void> reopen();
  void note_failure() noexcept;

  const FrontEndConfig config_;
  const CellTiming timing_;
  radio::Radio& radio_;
  SlotClock& clock_;
  L1Link& link_;
  FrontEndMetrics metrics_;
  RadioShared shared_;
  std::optional<rt::ThreadSpec> rx_spec_, tx_spec_, evt_spec_;

  uint32_t packet_samples_ = 0;  // 0: not open
  std::optional<RadioRx> rx_;
  std::optional<RadioTx> tx_;
  std::optional<RadioEvt> evt_;
  bool started_ = false;
  std::optional<rt::Thread> rx_thread_, tx_thread_, evt_thread_;

  std::optional<int64_t> restarted_ns_;                // begin of a stream of restart()
  std::array<std::optional<int64_t>, 2> failures_ns_;  // the last ones, newest first
  bool exhausted_ = false;
};

}  // namespace gstack::gnb
