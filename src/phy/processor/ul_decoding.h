#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "common/exec/executor.h"
#include "common/metrics/metrics.h"
#include "common/rt/rt_path.h"
#include "common/time/slot_clock.h"
#include "common/time/slot_point.h"
#include "common/types.h"
#include "phy/api/messages.h"
#include "phy/common/limits.h"
#include "phy/ldpc/decoder.h"
#include "phy/processor/control_cell.h"
#include "phy/processor/ul_front_end.h"
#include "phy/processor/ul_indications.h"
#include "phy/processor/ul_schedule.h"
#include "phy/uplink/harq_buffer.h"

namespace gstack::phy {

// The LDPC decoder together with the threads that it runs on, which end with the object: every job
// has run its on_done by then. Tests have one of their own.
class UlLdpcBackEnd {
 public:
  virtual ~UlLdpcBackEnd() = default;

  virtual LdpcDecoder& decoder() noexcept = 0;
  // When l1-ul and l1-rx need the CPUs of the workers; replaces the last windows.
  GSTACK_RT virtual void set_busy(const UlBusyWindows& windows) noexcept = 0;
  // All jobs have ended: time for the metrics.
  GSTACK_RT virtual void report() noexcept = 0;
};

// The transport blocks from their LLRs to the Crc, for l1-ul (phy.md 3.3, steps 11 to 14; 5.4;
// 6.1). decode() plans the iterations for a slot together with the next one, gives the TBs to the
// decoder and returns; collect() writes the results of those that have ended since.
class UlDecoding {
 public:
  // The objects outlive this one. completions: that of l1-ul; only the decoder writes to it.
  UlDecoding(UlLdpcBackEnd& back_end, SerialExecutor& completions, HarqBuffer& harq,
             UlIndications& indications, const SlotClock& clock);

  // While is_idle(). cell stays in place until the next call.
  GSTACK_RT void configure(const CellContext& cell) noexcept;

  // found: in the order of the request; none if the samples are lost. coming: the next slot if it
  // is an UL slot whose request is here; it must be followed by decode() or skip() for that slot.
  // prach_ns: when l1-rx has begun with the PRACH of this slot; 0: it has none.
  GSTACK_RT void decode(const UlTtiRequest& request, const FoundPuschs& found,
                        const ComingSlot* coming, int64_t prach_ns) noexcept;
  // The slot is not received after all: what was left for it goes to the one before.
  GSTACK_RT void skip(SlotPoint slot) noexcept;

  // false: no job has ended.
  GSTACK_RT bool collect() noexcept;

  // Stop: what has ended keeps its result; all other jobs are cancelled, and every HARQ record is
  // closed as soon as its job ends.
  GSTACK_RT void cancel() noexcept;
  // The decoder has no job of this object.
  bool is_idle() const noexcept { return n_running_ == 0; }

 private:
  struct Decoding {  // a TB
    LdpcJob job;
    HarqRecord* record;  // nullptr: not in use
    CrcEntry crc;
    SlotPoint slot;
    SlotPoint due;
  };

  GSTACK_RT void add(UlPlanSlot& slot, const GrantedPusch& pusch, int64_t& ready_ns) const noexcept;
  GSTACK_RT UlPlanSlot plan(const UlTtiRequest& request, const FoundPuschs& found,
                            const ComingSlot* coming) const noexcept;
  // is_accepted: by the plan.
  GSTACK_RT void start(const UlTtiRequest& request, const FoundPusch& pusch, bool is_accepted,
                       uint8_t limit) noexcept;
  GSTACK_RT void finish(Decoding& tb) noexcept;
  // Finishes the jobs that have ended, those with the earliest due tick first; false: none.
  GSTACK_RT bool finish_ended() noexcept;
  GSTACK_RT void raise_limit() noexcept;

  UlLdpcBackEnd& back_end_;
  LdpcDecoder& decoder_;
  SerialExecutor& completions_;
  HarqBuffer& harq_;
  UlIndications& indications_;
  const SlotClock& clock_;
  UlSchedule schedule_;

  metrics::Counter& rejected_;
  metrics::Counter& capped_;
  metrics::Counter& deadline_hits_;
  metrics::Counter& no_soft_buffer_;
  metrics::Counter& due_missed_;
  metrics::Histogram& due_margin_us_;

  const CellContext* cell_ = nullptr;
  std::array<Decoding, kMaxLdpcJobs> running_{};
  size_t n_running_ = 0;
  StaticVector<uint8_t, kMaxLdpcJobs> ended_;  // in finish_ended(): places in running_
  Decoding refused_{};                         // a TB that never gets to the decoder
  // The slot for which the last plan has left time. Its own plan is still to come.
  bool is_awaiting_ = false;
  SlotPoint awaited_{};
};

}  // namespace gstack::phy
