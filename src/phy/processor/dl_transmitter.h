#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <type_traits>

#include "common/metrics/metrics.h"
#include "common/rt/rt_path.h"
#include "common/time/slot_point.h"
#include "common/trace/trace.h"
#include "common/types.h"
#include "phy/api/l1.h"
#include "phy/api/rings.h"
#include "phy/processor/control_cell.h"
#include "phy/processor/dl_indications.h"
#include "phy/processor/dl_message.h"
#include "phy/processor/dl_slot_encoder.h"

namespace gstack::phy {

// Sends the DL slots of a running cell in order, for l1-dl: the consumer of phy_dl and the producer
// of tx_slot (phy.md 6.4). L2 writes one message for every slot with DL symbols, in order. Where
// none comes in time, the slot is made from the state of L1.
//
// Slots are counted without wrapping, see slot_point().
class DlTransmitter {
 public:
  // At start-up, see DlSlotEncoder.
  DlTransmitter(const L1Options& options, const L1Ports& ports, DlIndications& indications);

  // While the cell is off.
  GSTACK_RT void configure(const CellContext& cell) noexcept;
  // Before L1Ports::running is set: the first slot follows from the first tick.
  GSTACK_RT void start() noexcept;
  // Drops what is left in phy_dl.
  GSTACK_RT void stop() noexcept;

  // Realtime: sends all slots whose message is there or can no longer be waited for. false: there
  // is nothing to do before wake_ns(), as long as phy_dl stays empty.
  GSTACK_RT bool serve() noexcept;
  // CLOCK_MONOTONIC; INT64_MAX while the cell is off.
  GSTACK_RT int64_t wake_ns() const noexcept;

  // Stepped: due is the last slot whose message is not waited for any longer, dl_due of L1::step().
  void send_until(SlotPoint due) noexcept;

 private:
  // The last moment to begin a slot, before it is on air: the cutoff of radio-tx, 250 us, and its
  // wake-up (phy.md 6.4).
  static constexpr int64_t kCutoffNs = 250'000, kLastStartNs = 270'000;
  static constexpr size_t kTxSlots = 8;
  static_assert(std::is_same_v<TxSlotRing, SpscRing<TxSlot, kTxSlots>>);

  GSTACK_RT int64_t slot_on_air() const noexcept;
  GSTACK_RT bool has_dl(int64_t slot) const noexcept;
  GSTACK_RT int64_t next_dl(int64_t slot) const noexcept;  // this one or the next one with DL
  // Whether the message of next_ is not waited for any longer.
  GSTACK_RT bool is_overdue() const noexcept;
  // The latest slot for which L2 can have written a message.
  GSTACK_RT int64_t newest() const noexcept;

  GSTACK_RT void handle(DlMessage& message) noexcept;
  GSTACK_RT bool was_without_message(int64_t slot) const noexcept;
  // Both send next_ and go on to the slot behind it.
  GSTACK_RT void send(DlMessage& message) noexcept;
  GSTACK_RT void send_without_message() noexcept;
  GSTACK_RT void transmit(DlMessage* message) noexcept;
  // Whether next_ has a place in tx_slot and radio-tx is done with the samples that are in its
  // place of tx_samples, which has so many places.
  GSTACK_RT bool has_room(int64_t places) const noexcept;
  GSTACK_RT void advance(bool had_message) noexcept;

  const bool realtime_;
  const L1Ports ports_;
  DlIndications& indications_;
  DlSlotEncoder encoder_;
  DlMessage message_;

  metrics::Counter& late_messages_;
  metrics::Counter& late_starts_;
  metrics::Counter& dropped_;
  metrics::Histogram& duration_us_;
  const trace::EventId event_;

  const CellContext* cell_ = nullptr;
  bool is_on_ = false;
  // Realtime: the first tick has not shown yet which slot is the first one; it is not before
  // earliest_.
  bool awaits_first_ = false;
  int64_t earliest_ = 0;
  int64_t next_ = 0;              // the slot to send, with DL symbols
  uint64_t without_message_ = 0;  // bit i: slot next_ - 1 - i was sent without its message
  SlotPoint due_{};               // stepped
  std::array<int64_t, kTxSlots> written_{};  // the last slots in tx_slot, by n_written_
  size_t n_written_ = 0;
};

}  // namespace gstack::phy
