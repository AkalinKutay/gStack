#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <span>

#include "common/buffer/notifier.h"
#include "common/buffer/pool.h"
#include "common/buffer/region.h"
#include "common/result.h"
#include "common/rt/rt_path.h"
#include "common/rt/thread_plan.h"
#include "common/time/slot_clock.h"
#include "common/types.h"
#include "gnb/front_end/step_gate.h"
#include "phy/api/l1.h"
#include "phy/api/rings.h"

namespace gstack::gnb {

// What src/gnb puts between L1, ran-slot and the radio threads (phy.md 6.1, 6.5; platform.md 3.5).
// Set up once; outlives L1 and FrontEnd.
class L1Link {
 public:
  static constexpr uint32_t kSampleRingSlots = 20;

  static Result<std::unique_ptr<L1Link>> create(uint32_t slot_samples, const rt::ThreadPlan& plan);

  // For L1::open().
  phy::L1Ports ports(BufferPool& tb_dl, BufferPool& tb_ul, const SlotClock& clock) noexcept;

  // The place of a slot in the sample rings. It is used again 20 slots later. Before a slot is
  // written, its writer calls free_slots() of the ring that carries the slots, rx_chunk or tx_slot:
  // the acquire in it orders the new samples after all that the reader has read before it popped
  // its latest element.
  //
  // tx_slot: radio-tx pops a slot after it has sent the samples, so L1 can tell from free_slots()
  // whether the place is free, and leaves the new slot out if it is not.
  // rx_chunk: l1-rx pops a chunk before it reads the samples. The next chunks order them, of which
  // there are several within 20 slots.
  GSTACK_RT std::span<cs16> rx_samples(int64_t slot) const noexcept { return at(rx_, slot); }
  GSTACK_RT std::span<cs16> tx_samples(int64_t slot) const noexcept { return at(tx_, slot); }

  phy::PhyCtlRing phy_ctl;
  phy::PhyDlRing phy_dl;
  phy::PhyUlRing phy_ul;
  phy::IndSlotRing ind_slot;
  phy::IndRxRing ind_rx;
  phy::IndUlRing ind_ul;
  phy::IndDlRing ind_dl;
  phy::IndTxRing ind_tx;
  phy::RxChunkRing rx_chunk;
  phy::TxSlotRing tx_slot;

  Notifier ran_slot, radio_tx;  // the only one of each of these threads
  std::atomic<bool> running{false};
  StepGate step_gate;  // stepped mode only

 private:
  L1Link(uint32_t slot_samples, uint32_t ran_slot_spin_us, uint32_t radio_tx_spin_us,
         MappedRegion rx_memory, MappedRegion tx_memory);
  std::span<cs16> at(std::span<cs16> ring, int64_t slot) const noexcept;

  uint32_t slot_samples_;
  MappedRegion rx_memory_, tx_memory_;
  std::span<cs16> rx_, tx_;
};

}  // namespace gstack::gnb
