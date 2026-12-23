#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>

#include "common/buffer/notifier.h"
#include "common/buffer/pool.h"
#include "common/result.h"
#include "common/time/slot_clock.h"
#include "common/types.h"
#include "phy/api/messages.h"
#include "phy/api/rings.h"

namespace gstack::rt {
struct ThreadPlan;  // common/rt/thread_plan.h
}  // namespace gstack::rt

namespace gstack::phy {

// Upper limits, fixed at start-up: L1 sizes its memory and FFT plans by them and rejects a
// ConfigRequest beyond them (phy.md 6.5).
struct L1Options {
  uint16_t max_ue;                // 32
  uint8_t max_ul_harq;            // 16
  uint16_t max_carrier_n_rb;      // 106
  uint16_t max_fft_size;          // 1536
  uint32_t max_sample_rate_hz;    // 46 080 000
  uint8_t max_n_tx, max_n_rx;     // 1, 1 (tests: 2 RX)
  bool realtime;                  // of the radio (platform.md 3.3); false: stepped mode, see step()
  const rt::ThreadPlan* threads;  // L1 finds its threads by name (platform.md 4.9)
  std::string_view ldpc_backend;  // CpuL1 only: "avx2" | "neon"; empty: by architecture
};

// What src/gnb sets up and owns; everything outlives L1.
struct L1Ports {
  PhyCtlRing& phy_ctl;
  PhyDlRing& phy_dl;
  PhyUlRing& phy_ul;
  IndRxRing& ind_rx;
  IndUlRing& ind_ul;
  IndDlRing& ind_dl;
  RxChunkRing& rx_chunk;
  TxSlotRing& tx_slot;
  std::span<cs16> rx_samples, tx_samples;  // rings of whole slots
  BufferPool& tb_dl;                       // owned by ran-slot, L1 only reads
  BufferPool& tb_ul;                       // owned by the thread of L1 that writes ind_ul
  const SlotClock& clock;
  Notifier& ran_slot;          // after writing a Control indication
  Notifier& radio_tx;          // after writing tx_slot
  std::atomic<bool>& running;  // written by L1 only; src/gnb makes slot ticks while it is set
};

// An L1 back end: CpuL1 or CudaL1. The contract is in phy.md 6.4 and 6.5. There is no virtual call
// in the slot path: producers fetch both notifiers once, after open().
class L1 {
 public:
  virtual ~L1() = default;
  // Once, at start-up; allocates everything and starts the threads.
  [[nodiscard]] virtual Result<void> open(const L1Ports&) = 0;
  virtual void close() noexcept = 0;             // after Stop
  virtual Notifier& dl_notifier() noexcept = 0;  // for writers of phy_ctl and phy_dl
  virtual Notifier& ul_notifier() noexcept = 0;  // for writers of phy_ul and rx_chunk

  // Stepped mode only, where no result may depend on the speed of the machine. L1 measures no time
  // there and reads its rings only inside this call, whatever the notifiers say. The call stands
  // for the last moment of the DL messages of every slot up to dl_due. When it returns, everything
  // that was in the rings has been handled and answered: the TxSlot of every DL slot up to dl_due
  // (a slot without a message is built from the state of L1, with LateRequest), all results of the
  // UL slots in rx_chunk, the ControlResponse as the last element. One thread calls it, while
  // nobody writes to the rings or reads the ind_* ones; rx_chunk holds whole slots. The first
  // DL slot of a cell is the one after dl_due of the call that handles its Start. phy.md 6.5 has
  // the order inside the call.
  // Exception: the clock stands still inside the call, so for a Stop that arrives during decoding
  // ControlResponse{Stop} may be left to a later step(). The driver waits for it: it advances the
  // clock and calls step() until the response is there.
  virtual void step(SlotPoint dl_due) noexcept = 0;

  // Longest time from the last message of a slot to tx_slot, wake-up included; valid after Config.
  [[nodiscard]] virtual uint32_t dl_budget_us() const noexcept = 0;
};

// backend: "cpu" | "cuda"; an error if it was not built.
Result<std::unique_ptr<L1>> make_l1(std::string_view backend, const L1Options&);

}  // namespace gstack::phy
