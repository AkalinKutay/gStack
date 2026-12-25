#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "common/buffer/buffer_ptr.h"
#include "common/buffer/notifier.h"
#include "common/buffer/pool.h"
#include "common/rt/thread_plan.h"
#include "common/time/slot_clock.h"
#include "common/types.h"
#include "phy/api/l1.h"
#include "phy/api/messages.h"
#include "phy/api/rings.h"

namespace gstack::phy::test {

// A new transmission of mapping type A with two CDM groups without data; the TB has the size of
// TS 38.214 5.1.3.2 for all of its REs.
struct PdschShape {
  uint16_t start_rb, n_rb;
  uint8_t start_symbol, n_symbols;
  uint16_t dmrs_symbol_mask;
  uint8_t qam_order;
  uint16_t code_rate_x10240;
};
PdschPdu make_pdsch(const ConfigRequest& cell, const PdschShape& shape, uint16_t pdu_index);

// A CORESET over the whole carrier in the first symbols of the slot, not interleaved.
PdcchPdu make_coreset(const ConfigRequest& cell, uint8_t n_symbols);
DciPdu make_dci(const ConfigRequest& cell, uint8_t cce_index, uint8_t aggregation_level);

// What src/gnb puts around L1: rings, memory, pools and a clock for one cell. The time is that of
// the test, or CLOCK_MONOTONIC.
class Rig {
 public:
  static constexpr uint32_t kRingSlots = 20, kTbBlocks = 64;

  explicit Rig(const ConfigRequest& config, SlotClock::Mode mode = SlotClock::Mode::stepped);
  Rig(const Rig&) = delete;
  Rig& operator=(const Rig&) = delete;
  // L1 is gone: nobody has a right to a block of the pools any more.
  ~Rig();

  // The limits that the cell needs, with threads that have no CPU and no priority of their own.
  L1Options options(bool realtime) const noexcept;
  L1Ports ports() noexcept;

  uint32_t slot_samples() const noexcept { return slot_samples_; }
  // Stepped clock: so many microseconds after the start of the slot.
  void set_time(int64_t slot, int64_t us) noexcept;

  // A message for the slot without a PDU but the SsbPdu where the cell sends an SSB.
  DlSlotRequest empty_message(int64_t slot) const;
  // The same with a PDSCH above the SSB, its DCI and an UL grant. The block of the TB is free again
  // as soon as L1 has dropped its right.
  DlSlotRequest message(int64_t slot);
  // A block of tb_dl; the pool belongs to the thread that has made the rig.
  BufferPtr acquire_tb();
  // As in ran-slot; the ring has room.
  void write(const DlSlotRequest& message);
  // Blocks of tb_dl to which somebody has a right.
  size_t blocks_in_use() const;

  std::vector<TxSlot> take_tx_slots();
  std::vector<PhyIndication> take_dl_indications();

  const ConfigRequest cell;
  PhyCtlRing phy_ctl;
  PhyDlRing phy_dl;
  PhyUlRing phy_ul;
  IndRxRing ind_rx;
  IndUlRing ind_ul;
  IndDlRing ind_dl;
  RxChunkRing rx_chunk;
  TxSlotRing tx_slot;
  SlotClock clock;
  Notifier ran_slot{0}, radio_tx{0};
  std::atomic<bool> running{false};
  AlignedVector<cs16> rx_samples, tx_samples;

 private:
  uint32_t slot_samples_;
  rt::ThreadPlan plan_;
  AlignedVector<std::byte> tb_dl_memory_, tb_ul_memory_;
  std::unique_ptr<BufferPool> tb_dl_, tb_ul_;
};

}  // namespace gstack::phy::test
