#include "phy/ldpc/cpu/cpu_decoder.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <memory>
#include <string>
#include <string_view>

#include "common/arch/arch.h"
#include "phy/ldpc/cpu/block_decoder.h"
#include "phy/ldpc/cpu/calibration.h"
#include "phy/ldpc/cpu/core_speed.h"

namespace gstack::phy {
namespace {

constexpr size_t kMaxPlanGroups = 2 * kMaxPlanTb;  // two UL slots

double ns_per_cycle(const WorkerSpec& spec) noexcept { return 1e6 / spec.khz; }

}  // namespace

struct alignas(kCacheLine) CpuLdpcDecoder::Worker {
  detail::BlockDecoder decoder;
  const LdpcCostModel* model = nullptr;
  double ns_per_cycle = 0;       // at the fixed frequency; 0 without workers
  std::atomic<double> ratio{1};  // written by the worker itself
  metrics::Gauge* metric = nullptr;
};

Result<std::unique_ptr<CpuLdpcDecoder>> CpuLdpcDecoder::create(std::string_view backend,
                                                               WorkerPool& pool,
                                                               std::span<const WorkerSpec> workers,
                                                               const SlotClock& clock) {
  const arch::CpuFeatures& cpu = arch::cpu_features();
  if (!(backend.empty() || (backend == "avx2" && cpu.avx2) || (backend == "neon" && cpu.neon))) {
    return Error{Errc::invalid_argument,
                 "ldpc_backend: '" + std::string(backend) + "' does not run on this machine"};
  }
  return std::make_unique<CpuLdpcDecoder>(pool, workers, clock,
                                          detail::measure_costs(pool, workers));
}

CpuLdpcDecoder::CpuLdpcDecoder(WorkerPool& pool, std::span<const WorkerSpec> workers,
                               const SlotClock& clock, const LdpcCosts& costs)
    : pool_(pool),
      clock_(clock),
      costs_(costs),
      stepped_(workers.empty()),
      rejected_(metrics::counter("pool_reject")),
      workers_(std::make_unique<Worker[]>(std::max<size_t>(workers.size(), 1))) {
  GSTACK_ASSERT(workers.size() <= WorkerPool::kMaxWorkers);
  workers_[0].model = &costs_.p;
  for (size_t i = 0; i < workers.size(); ++i) {
    Worker& worker = workers_[i];
    worker.model = workers[i].core == CoreClass::P ? &costs_.p : &costs_.e;
    worker.ns_per_cycle = ns_per_cycle(workers[i]);
    worker.metric = &metrics::gauge("ldpc_cycle_ratio", std::to_string(workers[i].cpu));
    worker.metric->set(1);
  }
}

CpuLdpcDecoder::~CpuLdpcDecoder() {
  for (const Running& running : running_) {
    GSTACK_ASSERT(!running.taken.load(std::memory_order_acquire) && "a job is still running");
  }
}

bool CpuLdpcDecoder::submit(LdpcJob& job) noexcept {
  GSTACK_ASSERT(!job.cbs.empty());
  // acquire: the end of the previous job, whose completion may have run on another thread.
  Running* const running = std::find_if(running_.begin(), running_.end(), [](const Running& r) {
    return !r.taken.load(std::memory_order_acquire);
  });
  if (running == running_.end()) {
    rejected_.add();
    return false;
  }
  const uint8_t z_index = lifting_index(job.lifting_size);
  // relaxed: set by this thread.
  const uint8_t limit = job.iteration_limit.load(std::memory_order_relaxed);
  const auto cycles = [&](const LdpcCostModel& model, uint8_t iterations) noexcept {
    return model.cycles(job.base_graph, z_index, job.active_rows, iterations);
  };
  const uint8_t least = std::min(limit, kMinLdpcIterations);
  PoolTask task{.fn = {},
                .cycles_p = cycles(costs_.p, limit),
                .cycles_e = cycles(costs_.e, limit),
                .min_cycles_p = cycles(costs_.p, least),
                .min_cycles_e = cycles(costs_.e, least),
                .deadline_ns = job.deadline_ns};
  std::array<PoolTask, kMaxCb> tasks{};
  for (size_t i = 0; i < job.cbs.size(); ++i) {
    task.fn = [this, running, i](uint32_t worker) noexcept { run(*running, i, worker); };
    tasks[i] = task;
  }
  running->job = &job;
  running->join.arm(static_cast<uint32_t>(job.cbs.size()), *job.completion,
                    [running](uint32_t producer) noexcept {
                      // The job may be submitted again, or be gone, as soon as its on_done runs.
                      Task done = running->job->on_done;
                      running->taken.store(false, std::memory_order_release);
                      done(producer);
                    });
  // relaxed: reaches the workers with the tasks, and only this thread looks for free entries.
  running->taken.store(true, std::memory_order_relaxed);
  if (!pool_.submit(std::span(tasks).first(job.cbs.size()))) {
    running->taken.store(false, std::memory_order_relaxed);
    rejected_.add();
    return false;
  }
  return true;
}

bool CpuLdpcDecoder::fits(std::span<const UlPlanSlot> slots, bool alone) const noexcept {
  if (stepped_) {
    return true;
  }
  GSTACK_ASSERT(slots.size() <= kMaxPlanGroups / kMaxPlanTb);
  std::array<PoolGroup, kMaxPlanGroups> groups;  // NOLINT(cppcoreguidelines-pro-type-member-init)
  std::array<uint64_t, kMaxPlanGroups> limits;   // NOLINT(cppcoreguidelines-pro-type-member-init)
  size_t count = 0;
  for (const UlPlanSlot& slot : slots) {
    for (size_t i = 0; i < slot.tbs.size(); ++i) {
      const UlPlanTb& tb = slot.tbs[i];
      if ((slot.accepted >> i & 1) == 0 || tb.n_cb == 0) {
        continue;
      }
      const uint8_t z_index = lifting_index(tb.lifting_size);
      groups[count] = {
          .ready_ns = tb.ready_ns,
          .cycles_p = costs_.p.cycles(tb.base_graph, z_index, tb.active_rows, slot.limit),
          .cycles_e = costs_.e.cycles(tb.base_graph, z_index, tb.active_rows, slot.limit),
          .count = tb.n_cb};
      limits[count] = slot.deadline_ns;
      ++count;
    }
  }
  std::array<uint64_t, kMaxPlanGroups> finish_ns;  // NOLINT(cppcoreguidelines-pro-type-member-init)
  pool_.estimate(std::span(groups).first(count), finish_ns, alone);
  for (size_t g = 0; g < count; ++g) {
    if (finish_ns[g] > limits[g]) {
      return false;
    }
  }
  return true;
}

double CpuLdpcDecoder::cycle_ratio(size_t worker) const noexcept {
  return workers_[worker].ratio.load(std::memory_order_relaxed);
}

double CpuLdpcDecoder::slowdown() const noexcept {
  return std::max(detail::slowest_corner(costs_.p, CoreClass::P),
                  detail::slowest_corner(costs_.e, CoreClass::E));
}

void CpuLdpcDecoder::run(Running& running, size_t cb, uint32_t worker) noexcept {
  LdpcJob& job = *running.job;
  decode(job, job.cbs[cb], workers_[worker]);
  // release: the result is there for whoever sees the block as finished.
  job.cbs_left.fetch_sub(1, std::memory_order_release);
  // From here on the job and this entry may belong to somebody else.
  running.join.complete_one(worker);
}

// Rule 5 of phy.md 5.4: nothing begins that would end behind the deadline at the known speed.
void CpuLdpcDecoder::decode(const LdpcJob& job, LdpcCodeBlock& block, Worker& worker) noexcept {
  block.status = CbStatus::NotDecoded;
  block.iterations = 0;
  if (job.cancel.load(std::memory_order_acquire)) {
    return;
  }
  const uint64_t begin = arch::ticks();
  const auto now_ns = static_cast<uint64_t>(clock_.now_ns());
  if (now_ns > job.deadline_ns) {
    return;
  }
  const auto left_ns = static_cast<double>(job.deadline_ns - now_ns);
  // In the stepped mode decoding takes no time.
  const auto elapsed_ns = [this](uint64_t from, uint64_t to) noexcept {
    return stepped_ ? 0.0 : static_cast<double>(arch::ticks_to_ns(to - from));
  };
  const uint8_t z_index = lifting_index(job.lifting_size);
  const auto model_ns = [&](uint8_t iterations) noexcept {
    return worker.ns_per_cycle *
           worker.model->cycles(job.base_graph, z_index, job.active_rows, iterations);
  };
  const double ratio = worker.ratio.load(std::memory_order_relaxed);
  const uint8_t least =
      std::min(job.iteration_limit.load(std::memory_order_acquire), kMinLdpcIterations);
  if (model_ns(least) * ratio > left_ns) {
    return;
  }
  // At least 1 ns: the speed is measured in units of it.
  const double iteration_ns = std::max((model_ns(8) - model_ns(4)) / 4, 1.0);

  worker.decoder.start(job, block.llr);
  uint64_t last = arch::ticks();
  detail::IterationTime iteration;
  while (true) {
    worker.decoder.iterate();
    const bool valid = worker.decoder.crc_holds();
    ++block.iterations;
    const uint64_t now = arch::ticks();
    iteration.add(now - last);
    last = now;
    if (valid) {
      worker.decoder.write(block.bits);
      block.status = CbStatus::Ok;
      break;
    }
    if (block.iterations >= job.iteration_limit.load(std::memory_order_acquire)) {
      block.status = CbStatus::CrcFail;
      break;
    }
    if (job.cancel.load(std::memory_order_acquire)) {
      break;
    }
    const double next_ns = std::max(iteration_ns * ratio, elapsed_ns(0, iteration.shortest()));
    if (elapsed_ns(begin, now) + next_ns > left_ns) {
      break;
    }
  }
  if (stepped_) {
    return;
  }
  const double learned = detail::next_speed_ratio(
      ratio, block.iterations, elapsed_ns(0, iteration.undisturbed()) / iteration_ns,
      elapsed_ns(begin, last) / std::max(model_ns(block.iterations), 1.0));
  // relaxed: a single value.
  worker.ratio.store(learned, std::memory_order_relaxed);
  worker.metric->set(learned);
  pool_.report_ratio(static_cast<size_t>(&worker - workers_.get()),
                     static_cast<uint32_t>(learned * 65536));
}

}  // namespace gstack::phy
