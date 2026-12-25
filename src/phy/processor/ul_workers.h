#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "common/exec/worker_pool.h"
#include "common/metrics/metrics.h"
#include "common/result.h"
#include "common/rt/rt_path.h"
#include "common/rt/thread_plan.h"
#include "common/time/slot_clock.h"
#include "phy/api/l1.h"
#include "phy/ldpc/cpu/cpu_decoder.h"
#include "phy/ldpc/decoder.h"
#include "phy/processor/ul_decoding.h"

namespace gstack::phy {

// A thread l1-worker/N of the plan.
struct UlWorkerSeat {
  WorkerSpec spec;
  const rt::ThreadSpec* thread;  // in the plan
  bool with_l1_ul, with_l1_rx;   // on the CPU of that thread
};
// All of them, in the order of the plan, which has l1-ul and l1-rx as well.
[[nodiscard]] std::vector<UlWorkerSeat> ul_worker_seats(const rt::ThreadPlan& plan);

// The LDPC decoder on the threads l1-worker/N of the plan (phy.md 5.4). In stepped mode, or if the
// plan has none of them, the TBs are decoded in l1-ul while the time stands still.
class UlWorkers final : public UlLdpcBackEnd {
 public:
  // At start-up: measures the costs of the decoder for about 0.3 s. clock outlives the object.
  static Result<std::unique_ptr<UlWorkers>> create(const L1Options& options,
                                                   const SlotClock& clock);

  LdpcDecoder& decoder() noexcept override { return *decoder_; }
  GSTACK_RT void set_busy(const UlBusyWindows& windows) noexcept override;
  GSTACK_RT void report() noexcept override;

 private:
  explicit UlWorkers(std::vector<UlWorkerSeat> seats);

  const std::vector<UlWorkerSeat> seats_;
  std::vector<metrics::Gauge*> steals_;  // by worker
  std::unique_ptr<WorkerPool> pool_;     // outlives the decoder
  std::unique_ptr<CpuLdpcDecoder> decoder_;
};

}  // namespace gstack::phy
