#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>

#include "common/exec/join.h"
#include "common/exec/worker_pool.h"
#include "common/metrics/metrics.h"
#include "common/result.h"
#include "common/rt/rt_path.h"
#include "common/time/slot_clock.h"
#include "common/types.h"
#include "phy/common/limits.h"
#include "phy/ldpc/cpu/cost_model.h"
#include "phy/ldpc/decoder.h"

namespace gstack::phy {

struct LdpcCosts {  // the model of a class without workers stays 0
  LdpcCostModel p, e;
};

// The LDPC decoder of CpuL1: one PoolTask per code block on the workers of a WorkerPool
// (phy.md 4.1, 5.4). With a pool without workers, submit() decodes in the caller and time stands
// still, as in the rest of the stepped mode.
//
// Pool and clock must outlive the decoder. Every accepted job must have run its on_done before the
// decoder ends. The pool must end before the executors of the jobs and their Notifier do.
class CpuLdpcDecoder final : public LdpcDecoder {
 public:
  // backend: ldpc_backend of the configuration, "avx2" or "neon"; empty: the one of this machine.
  // workers: those of the pool, in the same order. Measures the costs on all of them, for about
  // 0.3 s; the pool must have nothing else to do. Not for the real-time path.
  [[nodiscard]] static Result<std::unique_ptr<CpuLdpcDecoder>> create(
      std::string_view backend, WorkerPool& pool, std::span<const WorkerSpec> workers,
      const SlotClock& clock);

  // With known costs.
  CpuLdpcDecoder(WorkerPool& pool, std::span<const WorkerSpec> workers, const SlotClock& clock,
                 const LdpcCosts& costs);
  ~CpuLdpcDecoder() override;

  [[nodiscard]] GSTACK_RT bool submit(LdpcJob& job) noexcept override;
  [[nodiscard]] GSTACK_RT bool fits(std::span<const UlPlanSlot> slots,
                                    bool alone) const noexcept override;

  // Any thread. Measured time of an iteration relative to the model, at least 1: r_i of phy.md 5.4
  // and the metric ldpc_cycle_ratio{cpu}.
  [[nodiscard]] double cycle_ratio(size_t worker) const noexcept;

  [[nodiscard]] const LdpcCosts& costs() const noexcept { return costs_; }

  // The costs relative to the cycles printed in phy.md 5.3, the worst of the values for base graph
  // 1 and Z_c = 384. Above 1.2, the 40 MHz load of 5.4 does not fit with 8 iterations: a warning at
  // start-up.
  [[nodiscard]] double slowdown() const noexcept;

 private:
  struct Worker;
  struct Running {  // an accepted job
    JoinCounter join;
    LdpcJob* job = nullptr;
    std::atomic<bool> taken{false};
  };

  GSTACK_RT void run(Running& running, size_t cb, uint32_t worker) noexcept;
  GSTACK_RT void decode(const LdpcJob& job, LdpcCodeBlock& block, Worker& worker) noexcept;

  WorkerPool& pool_;
  const SlotClock& clock_;
  const LdpcCosts costs_;
  const bool stepped_;
  metrics::Counter& rejected_;
  std::unique_ptr<Worker[]> workers_;
  std::array<Running, kMaxLdpcJobs> running_;
};

}  // namespace gstack::phy
