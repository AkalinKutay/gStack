#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "common/metrics/metrics.h"
#include "common/rt/rt_path.h"
#include "common/trace/trace.h"
#include "common/types.h"
#include "phy/api/l1.h"
#include "phy/api/messages.h"
#include "phy/common/resource_grid.h"
#include "phy/ofdm/demodulator.h"
#include "phy/processor/control_cell.h"
#include "phy/processor/cpu_l1_rings.h"
#include "phy/processor/queues.h"
#include "phy/uplink/prach_detector.h"

namespace gstack::phy {

// The work of l1-rx (phy.md 6.1, 6.4): brings the samples of every UL slot together with its
// request, demodulates the OFDM symbols as they arrive, gives the slot to l1-ul and looks for
// PRACH. Requests that no slot waits for any more go to l1-ul as Late. The consumer of phy_ul,
// rx_chunk and l1_ctl, the producer of ul_job and ind_rx.
//
// Slots are counted without wrapping, see slot_point().
class UlIntake {
 public:
  // At start-up. grids: kUlGrids of them, whose numbers go around in ul_job and grid_free; they and
  // rings outlive the object.
  UlIntake(const L1Options& options, const L1Ports& ports, CpuL1Rings& rings,
           std::span<ResourceGrid> grids);

  // Takes what the rings hold; in stepped mode only together with an element of l1_ctl. false:
  // nothing.
  GSTACK_RT bool serve() noexcept;
  // Until the Notifier of l1-rx has counted beyond seen, or there is something to do without that.
  GSTACK_RT void sleep(uint32_t seen) noexcept;

 private:
  // The request at the head of phy_ul.
  struct Head {
    UlTtiRequest request;
    int64_t slot;
    bool is_usable;  // false: MsgSlotErr has been written
  };
  // The slot whose samples are arriving.
  struct Reception {
    int64_t slot;
    uint32_t n_samples;   // that have arrived
    bool is_expected;     // its request has been looked for
    bool is_received;     // and was there
    uint8_t grid;         // kNoGrid: none was free
    uint8_t next_symbol;  // to demodulate
  };

  GSTACK_RT int64_t slot_on_air() const noexcept;
  GSTACK_RT int64_t stop_limit_ns() const noexcept;
  GSTACK_RT bool take_rings() noexcept;
  GSTACK_RT void handle(const L1Control& control) noexcept;
  GSTACK_RT void finish_stop() noexcept;

  // --- Requests

  // Makes sure that head_ is the next request; false: phy_ul is empty.
  GSTACK_RT bool has_head() noexcept;
  GSTACK_RT bool belongs_to_slot(const UlTtiRequest& request) const noexcept;
  // The moment at which the request of a slot has to be there. If it is, it goes to awaited_.
  GSTACK_RT void look_for(int64_t slot) noexcept;
  // Passes on all requests up to this slot.
  GSTACK_RT bool pass_late(int64_t last_slot) noexcept;
  GSTACK_RT void pass_late(const UlTtiRequest& request) noexcept;

  // --- Samples

  GSTACK_RT void take(const RxChunk& chunk) noexcept;
  GSTACK_RT void begin_slot() noexcept;
  // The UL symbols that are complete with so many samples of the slot. false: the samples are lost,
  // see is_overwritten().
  GSTACK_RT bool demodulate(uint32_t n_samples) noexcept;
  GSTACK_RT void finish_slot() noexcept;
  // The request of the slot behind the one in reception_, if it is there; else nullptr.
  GSTACK_RT const UlTtiRequest* next_request() noexcept;
  GSTACK_RT void find_preambles() noexcept;
  GSTACK_RT size_t ring_slots() const noexcept;  // of rx_samples
  GSTACK_RT std::span<const cs16> samples_of(int64_t slot, size_t antenna) const noexcept;
  // Whether this thread is so late that the place of the slot can hold samples of another one.
  // Whoever reads samples asks before and afterwards.
  GSTACK_RT bool is_overwritten(int64_t slot) const noexcept;

  GSTACK_RT void pass(const UlSlotJob& job) noexcept;
  GSTACK_RT void pass(UlSlotJob::Type type, const CellContext* context) noexcept;
  GSTACK_RT void error(SlotPoint slot, ErrorCode code, PduType type, uint32_t pdu) noexcept;
  GSTACK_RT void push(const PhyIndication& indication) noexcept;

  const bool realtime_;
  const L1Ports ports_;
  CpuL1Rings& rings_;
  const std::span<ResourceGrid> grids_;
  OfdmDemodulator demodulator_;
  PrachDetector prach_;
  PrachDetections preambles_;

  metrics::Counter& no_grid_;
  metrics::Counter& dropped_;
  metrics::Histogram& symbol_us_;
  metrics::Histogram& prach_us_;
  const trace::EventId prach_event_;

  const CellContext* cell_ = nullptr;
  bool is_on_ = false;        // between Start and Stop
  bool is_stopping_ = false;  // Stop waits for the end of the slot in reception_

  bool has_head_ = false;
  Head head_{};
  int64_t sought_ = 0;  // the last slot whose request was looked for
  bool has_awaited_ = false;
  UlTtiRequest awaited_{};  // the request of sought_, until its samples come
  Reception reception_{};
  UlTtiRequest request_{};  // of the slot in reception_, if it is received
  UlSlotJob job_{};         // too large for the stack to be cleared every time
};

}  // namespace gstack::phy
