#pragma once

#include <atomic>
#include <memory>
#include <vector>

#include "common/buffer/region.h"
#include "common/exec/executor.h"
#include "common/metrics/metrics.h"
#include "common/result.h"
#include "common/rt/rt_path.h"
#include "common/trace/trace.h"
#include "phy/api/l1.h"
#include "phy/common/resource_grid.h"
#include "phy/processor/cpu_l1_rings.h"
#include "phy/processor/queues.h"
#include "phy/processor/ul_decoding.h"
#include "phy/processor/ul_front_end.h"
#include "phy/processor/ul_indications.h"
#include "phy/processor/ul_intake.h"
#include "phy/uplink/harq_buffer.h"

namespace gstack::phy {

// The UL of CpuL1 (phy.md 5.4, 6.1, 6.4): what runs in l1-rx and l1-ul, between l1_ctl and l1_ack.
//
// l1-rx, the loop of UlIntake, takes phy_ul, rx_chunk and l1_ctl. Before an element of l1_ctl it
// finishes what the other two hold; then it passes the element on in ul_job.
// l1-ul receives the slots that come from there and decodes their TBs on the LDPC workers, one slot
// after the other, while the decoding of several slots may overlap. When everything before a
// control element is finished, it writes the type to l1_ack and wakes CpuL1Rings::dl. The
// CellContext of a Config is valid until the answer to the next one.
class CpuUplink {
 public:
  // Part of L1::open(): allocates everything and starts the workers, which end with the object. The
  // two loops start afterwards. ports and rings outlive the object.
  static Result<std::unique_ptr<CpuUplink>> open(const L1Options& options, const L1Ports& ports,
                                                 CpuL1Rings& rings);

  // With another decoder.
  static Result<std::unique_ptr<CpuUplink>> open(const L1Options& options, const L1Ports& ports,
                                                 CpuL1Rings& rings,
                                                 std::unique_ptr<UlLdpcBackEnd> back_end);

  // The loops of the two threads. They sleep in their Notifiers and end when they see stop: l1-ul
  // behind l1-rx, and only when no LDPC job is left.
  GSTACK_RT void run_rx(const std::atomic<bool>& stop) noexcept;
  GSTACK_RT void run_ul(const std::atomic<bool>& stop) noexcept;

  // One round of each loop; false: there was nothing to do. The tests call them without threads.
  GSTACK_RT bool serve_rx() noexcept { return intake_.serve(); }
  GSTACK_RT bool serve_ul() noexcept;

 private:
  CpuUplink(const L1Options& options, const L1Ports& ports, CpuL1Rings& rings,
            MappedRegion soft_buffers, std::unique_ptr<UlLdpcBackEnd> back_end);

  GSTACK_RT bool serve_job() noexcept;
  GSTACK_RT void receive() noexcept;
  GSTACK_RT void configure(const CellContext& cell) noexcept;
  // Writes the answer that waits for the end of all jobs.
  GSTACK_RT void acknowledge() noexcept;
  GSTACK_RT void give_back_grid(uint8_t grid) noexcept;

  const L1Ports ports_;
  CpuL1Rings& rings_;
  metrics::Histogram& duration_us_;
  const trace::EventId event_;

  std::vector<ResourceGrid> grids_;
  UlIntake intake_;

  // Of l1-ul.
  UlIndications indications_;
  MappedRegion soft_buffers_;
  HarqBuffer harq_;
  SerialExecutor completions_;
  std::unique_ptr<UlLdpcBackEnd> back_end_;  // its threads end before completions_
  UlFrontEnd front_end_;
  UlDecoding decoding_;
  UlSlotJob job_{};
  const FoundPuschs nothing_;
  bool owns_pool_ = false;
  bool has_answer_ = false;  // acknowledge() is due
  L1Control::Type answer_{};
};

}  // namespace gstack::phy
