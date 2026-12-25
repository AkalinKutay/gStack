#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>

#include "common/buffer/notifier.h"
#include "common/buffer/spsc_ring.h"
#include "common/rt/rt_path.h"
#include "common/time/slot_clock.h"
#include "common/types.h"
#include "gnb/front_end/cell_timing.h"
#include "gnb/front_end/front_end_metrics.h"
#include "gnb/front_end/l1_link.h"
#include "gnb/front_end/radio_monitor.h"
#include "phy/api/l1.h"
#include "radio/api/radio.h"

namespace gstack::gnb {

inline constexpr int64_t kNoSlot = std::numeric_limits<int64_t>::max();

// Between the radio threads. The set-up thread resets it while they do not run.
struct RadioShared {
  static constexpr size_t kHistory = 32;  // slots; radio-rx is never that far ahead of radio-tx

  // --- radio-rx -> radio-tx ---
  // First slot of the running cell: the target of its first tick. kNoSlot: no tick yet.
  alignas(kCacheLine) std::atomic<int64_t> first_target{kNoSlot};
  // The device is given up; radio-tx takes it into account from slot rx_failed_from on.
  std::atomic<RestartCause> rx_failure{RestartCause::none};
  std::atomic<int64_t> rx_failed_from{kNoSlot};
  // Stepped mode: L1::step() returned for all slots up to stepped_to. radio-tx sees the cell as it
  // was after the step of the slot it is at, however late it gets there: cell_from holds the first
  // slot of a running cell, else kNoSlot.
  std::atomic<int64_t> stepped_to{0};
  std::array<std::atomic<int64_t>, kHistory> cell_from{};

  // --- radio-tx -> radio-rx ---
  alignas(kCacheLine) std::atomic<int64_t> tx_done{0};  // radio-tx is done with all slots before
  std::atomic<bool> tx_failed{false};                   // transmit() reported device_error
  Notifier rx_wake;                                     // radio-rx when it does not receive

  // --- Radio events: from radio-evt, in stepped mode from radio-rx, to radio-tx ---
  // 100 ms of late packets, the longest transmit() may block. What does not fit is only missing in
  // slot_lost_tx: far fewer losses start the radio again.
  SpscRing<radio::RadioEvent, 1024> events;

  // --- radio-tx -> set-up thread ---
  std::atomic<RadioStatus> status{RadioStatus{}};
  Notifier status_changed;  // the only one of the set-up thread

  // --- radio-rx -> set-up thread ---
  // Stepped mode: the device is given up, the cell is off and the last tick has been made.
  std::atomic<bool> rx_drained{false};

  std::atomic<bool> radio_stopped{false};  // see stop_radio()

  // Stepped mode: Radio::stop() ends a receive() that waits for samples nobody will send. radio-tx
  // and the set-up thread may want it at the same time; the first one does it.
  void stop_radio(radio::Radio& radio) noexcept {
    if (!radio_stopped.exchange(true, std::memory_order_acq_rel)) radio.stop();
  }
};

// What the loops work with; fixed while they run.
struct RadioEnvironment {
  radio::Radio& radio;
  SlotClock& clock;
  const CellTiming& timing;
  L1Link& link;
  phy::L1& l1;
  RadioShared& shared;
  FrontEndMetrics& metrics;
  bool stepped;
  uint32_t packet_samples;  // RadioCaps::rx_packet_samples
  int32_t tick_to_target;   // dl_lead_slots + 1
  int64_t tx_cutoff_ns;
};

// Counts an event and hands it to radio-tx, which keeps the state of the radio.
GSTACK_RT void forward_event(const radio::RadioEvent& event, const RadioEnvironment& env) noexcept;

}  // namespace gstack::gnb
