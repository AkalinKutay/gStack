#include "common/exec/worker_pool.h"

#include <algorithm>
#include <atomic>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "common/arch/arch.h"
#include "common/buffer/notifier.h"
#include "common/exec/detail/pool_core.h"
#include "common/rt/guard.h"
#include "common/types.h"

namespace gstack {
namespace {

// Slower than any real core; keeps the longest duration, 2^32 cycles * ratio, within 64 bits of ns.
constexpr uint32_t kMinKhz = 1000;

}  // namespace

struct WorkerPool::Workers {
  struct Seat {  // what one thread needs
    Workers* pool;
    size_t worker;
    int64_t spin_ns;
  };

  Workers(std::span<const WorkerSpec> specs, const SlotClock& clock) noexcept
      : core(specs, clock) {}
  ~Workers();

  static void run(void* seat, const std::atomic<bool>& stop) noexcept;
  void serve(const Seat& seat, const std::atomic<bool>& stop) noexcept;

  detail::PoolCore core;
  Notifier wake{0};  // all workers sleep here; serve() polls, for as long as its own thread may
  std::vector<Seat> seats;
  std::vector<rt::Thread> threads;
};

WorkerPool::Workers::~Workers() {
  for (rt::Thread& thread : threads) {
    thread.request_stop();
  }
  wake.notify();
  threads.clear();  // joins
}

void WorkerPool::Workers::run(void* seat, const std::atomic<bool>& stop) noexcept {
  const rt::RtScope scope;
  const Seat& self = *static_cast<const Seat*>(seat);
  self.pool->serve(self, stop);
}

// The worker loop of phy.md 5.4.
GSTACK_RT void WorkerPool::Workers::serve(const Seat& seat,
                                          const std::atomic<bool>& stop) noexcept {
  while (true) {
    // In this order. A submission that the search below misses changes the count, and so does a
    // stop that is missed here. The search sees everything that was submitted before the stop.
    const uint32_t seen = wake.prepare();
    const bool last_round = stop.load(std::memory_order_acquire);
    Task task;
    if (core.next_task(seat.worker, task)) {
      task(static_cast<uint32_t>(seat.worker));
      continue;
    }
    if (core.pending() != 0) {
      // A task whose owner is late may become worth stealing. Nobody would wake this worker then.
      arch::cpu_relax();
      continue;
    }
    if (last_round) {
      return;
    }
    const uint64_t start = arch::ticks();
    while (wake.prepare() == seen) {
      if (arch::ticks_to_ns(arch::ticks() - start) >= seat.spin_ns) {
        core.fall_asleep(seat.worker);
        wake.wait(seen);
        break;
      }
      arch::cpu_relax();
    }
  }
}

Result<std::unique_ptr<WorkerPool>> WorkerPool::create(std::span<const WorkerSpec> workers,
                                                       std::span<const rt::ThreadSpec> threads,
                                                       const SlotClock& clock) {
  if (workers.size() != threads.size() || workers.size() > kMaxWorkers) {
    return Error{Errc::invalid_argument, std::to_string(workers.size()) + " workers and " +
                                             std::to_string(threads.size()) + " threads; at most " +
                                             std::to_string(kMaxWorkers) + " of each"};
  }
  for (size_t i = 0; i < workers.size(); ++i) {
    if (workers[i].khz < kMinKhz) {
      return Error{Errc::invalid_argument,
                   "worker '" + threads[i].name + "' has no valid frequency"};
    }
    const rt::CpuSet& cpus = threads[i].cpus;
    if (cpus.any() && (workers[i].cpu >= cpus.size() || !cpus[workers[i].cpu])) {
      return Error{Errc::invalid_argument, "worker '" + threads[i].name + "' is planned for CPU " +
                                               std::to_string(workers[i].cpu) +
                                               ", but its thread cannot run there"};
    }
  }
  if (workers.empty()) {
    return std::unique_ptr<WorkerPool>(new WorkerPool(clock, nullptr));
  }
  auto state = std::make_unique<Workers>(workers, clock);
  state->seats.reserve(workers.size());  // the threads keep pointers
  state->threads.reserve(workers.size());
  for (size_t i = 0; i < workers.size(); ++i) {
    state->seats.push_back({state.get(), i, int64_t{threads[i].spin_us} * 1000});
    Result<rt::Thread> thread = rt::Thread::start(threads[i], &Workers::run, &state->seats[i]);
    if (!thread) {
      return thread.error();
    }
    state->threads.push_back(std::move(thread).value());
  }
  return std::unique_ptr<WorkerPool>(new WorkerPool(clock, std::move(state)));
}

WorkerPool::WorkerPool(const SlotClock& clock, std::unique_ptr<Workers> workers) noexcept
    : clock_(clock), workers_(std::move(workers)) {}

WorkerPool::~WorkerPool() = default;

void WorkerPool::set_calendar(size_t worker, std::span<const BusyWindow> windows) noexcept {
  if (workers_ != nullptr) {
    workers_->core.set_calendar(worker, windows);
  }
}

void WorkerPool::estimate(std::span<const PoolGroup> groups, std::span<uint64_t> finish_ns,
                          bool from_idle) const noexcept {
  if (workers_ != nullptr) {
    workers_->core.estimate(groups, finish_ns, from_idle);
    return;
  }
  // The clock of the stepped mode stands still while the caller decodes: everything fits.
  GSTACK_ASSERT(finish_ns.size() >= groups.size());
  std::fill_n(finish_ns.begin(), groups.size(), static_cast<uint64_t>(clock_.now_ns()));
}

bool WorkerPool::submit(std::span<const PoolTask> tasks) noexcept {
  if (workers_ == nullptr) {
    for (const PoolTask& task : tasks) {
      Task fn = task.fn;
      fn(0);
    }
    return true;
  }
  if (!workers_->core.submit(tasks)) {
    return false;
  }
  workers_->wake.notify();
  return true;
}

bool WorkerPool::execute(Task task, uint32_t producer) noexcept {
  GSTACK_ASSERT(producer == 0);
  const PoolTask free{.fn = task};
  return submit({&free, 1});
}

void WorkerPool::report_ratio(size_t worker, uint32_t ratio_q16) noexcept {
  if (workers_ != nullptr) {
    workers_->core.report_ratio(worker, ratio_q16);
  }
}

uint64_t WorkerPool::steals(size_t worker) const noexcept {
  return workers_ != nullptr ? workers_->core.steals(worker) : 0;
}

}  // namespace gstack
