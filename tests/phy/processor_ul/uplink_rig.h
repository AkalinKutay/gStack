#pragma once

// CpuUplink without its threads: the test calls the rounds of both loops, keeps the jobs of the
// LDPC decoder for as long as it likes and has the clock in its hands.

#include <gtest/gtest.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "common/buffer/notifier.h"
#include "common/buffer/pool.h"
#include "common/exec/executor.h"
#include "common/rt/thread_plan.h"
#include "common/time/slot_clock.h"
#include "common/types.h"
#include "phy/api/l1.h"
#include "phy/api/messages.h"
#include "phy/api/rings.h"
#include "phy/ldpc/decoder.h"
#include "phy/processor/control_cell.h"
#include "phy/processor/cpu_l1_rings.h"
#include "phy/processor/ul_decoding.h"
#include "phy/processor/ul_uplink.h"
#include "tests/phy/backend/signal.h"
#include "tests/phy/ldpc_decoder/decoder_test_util.h"

namespace gstack::phy::test {

// Keeps every job until the test lets it end. The code blocks are decoded for real.
class DelayedDecoder final : public UlLdpcBackEnd, public LdpcDecoder {
 public:
  using Fits = std::function<bool(std::span<const UlPlanSlot>, bool alone)>;
  struct Request {  // one call of fits()
    std::vector<UlPlanSlot> slots;
    bool alone;
    UlBusyWindows windows;  // that were set at this time
  };

  DelayedDecoder() { jobs_.reserve(kMaxLdpcJobs); }

  bool submit(LdpcJob& job) noexcept override;
  bool fits(std::span<const UlPlanSlot> slots, bool alone) const noexcept override;
  LdpcDecoder& decoder() noexcept override { return *this; }
  void set_busy(const UlBusyWindows& windows) noexcept override { windows_ = windows; }
  void report() noexcept override { ++reports_; }

  // Those that have not ended, in the order of their submission.
  std::span<LdpcJob* const> jobs() const noexcept { return jobs_; }
  // Decodes the first n_blocks code blocks of a job, says NotDecoded for the others and ends it.
  // Returns whether all blocks are right.
  bool finish(size_t job, size_t n_blocks = kMaxCb);

  void refuse(size_t jobs) { n_refused_ = jobs; }  // the next ones
  // Instead of "everything fits".
  void set_fits(Fits fits) { fits_ = std::move(fits); }
  // The calls of fits() since the last take.
  std::vector<Request> take_requests() { return std::exchange(requests_, {}); }
  const UlBusyWindows& windows() const noexcept { return windows_; }
  size_t reports() const noexcept { return reports_; }

 private:
  SteppedDecoder real_;
  InlineExecutor inline_;
  LdpcJob work_{};
  std::vector<LdpcJob*> jobs_;
  size_t n_refused_ = 0;
  Fits fits_;
  mutable std::vector<Request> requests_;
  UlBusyWindows windows_;
  size_t reports_ = 0;
};

struct RigOptions {
  uint32_t tb_ul_blocks = 64;
  bool realtime = true;  // stepped: the rings are read only together with a control element
  uint16_t max_ue = 0;   // of open(); 0: that of the cell
  uint32_t workers = 0;  // threads of the plan for the LDPC decoder
  // realtime: it goes on by itself, and set_time() can only put it forward.
  SlotClock::Mode clock = SlotClock::Mode::stepped;
};

// What lies around the UL of CpuL1: the rings, the memory and the clock of one cell, and l1-dl.
class UlSurroundings {
 public:
  static constexpr uint32_t kRingSlots = 20;

  explicit UlSurroundings(const ConfigRequest& cell, const RigOptions& options = {});
  UlSurroundings(const UlSurroundings&) = delete;
  UlSurroundings& operator=(const UlSurroundings&) = delete;
  // Nobody has a right to a block of tb_ul any more.
  ~UlSurroundings();

  const ConfigRequest& cell() const noexcept { return context_->config; }
  const CellContext& context() const noexcept { return *context_; }
  uint32_t slot_samples() const noexcept { return context_->slot_samples; }
  L1Options options() const noexcept;
  L1Ports ports() noexcept;

  void control(L1Control::Type type);  // writes l1_ctl
  std::vector<L1Control::Type> take_answers();

  // --- Time ---
  // So many microseconds after the start of the slot.
  void set_time(int64_t slot, int64_t us);

  // --- L2 ---
  void write(const UlTtiRequest& request);
  // A request without PDUs.
  static UlTtiRequest request(int64_t slot);
  std::vector<PhyIndication> take_ul();
  std::vector<PhyIndication> take_rx();
  size_t used_blocks() const;  // of tb_ul

  // --- Radio ---
  // Writes the samples of a slot, antenna after antenna, to their place in the ring.
  void put_samples(int64_t slot, std::span<const cs16> samples);
  // Tells L1 of a part of the slot. lost: of the samples in it.
  void tell(int64_t slot, uint32_t first, uint32_t count, uint32_t lost = 0);
  void tell_slot(int64_t slot, uint32_t lost = 0) { tell(slot, 0, slot_samples(), lost); }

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
  CpuL1Rings rings{{.dl = 0, .rx = 0, .ul = 0}};

 private:
  const RigOptions options_;
  rt::ThreadPlan plan_;
  std::unique_ptr<CellContext> context_;
  AlignedVector<std::byte> tb_dl_memory_, tb_ul_memory_;
  std::unique_ptr<BufferPool> tb_dl_, tb_ul_;
};

class UplinkRig : public UlSurroundings {
 public:
  explicit UplinkRig(const ConfigRequest& cell, const RigOptions& options = {});
  // Every job has ended.
  ~UplinkRig();

  DelayedDecoder& decoder() noexcept { return *decoder_; }

  // Config and Start with their answers. The first slot that can be received is the one behind the
  // slot on air.
  void start();

  // Both loops until nothing is left to do.
  void run();

 private:
  DelayedDecoder* decoder_;  // belongs to uplink_
  std::unique_ptr<CpuUplink> uplink_;
};

// The samples of an UL slot: signals in the frequency domain, added up, with white noise.
class SlotSignal {
 public:
  explicit SlotSignal(const ConfigRequest& cell);

  // The signal as it leaves the UE, with elements of unit power.
  std::vector<cf32> modulate(int64_t slot, const ResourceGrid& grid) const;
  void clear();
  void add(std::span<const cf32> samples);
  // snr_db: of an element of unit power.
  std::vector<cs16> receive(double snr_db, uint64_t seed) const;

 private:
  backend::Carrier carrier_;
  std::vector<cf32> sum_;
};

}  // namespace gstack::phy::test
