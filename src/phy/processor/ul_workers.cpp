#include "phy/processor/ul_workers.h"

#include <algorithm>
#include <bit>
#include <string>
#include <string_view>
#include <utility>

#include "common/log/log.h"
#include "common/types.h"

namespace gstack::phy {
namespace {

// phy.md 5.4: beyond this, two slots of 40 MHz do not get 8 iterations under full load.
constexpr double kMaxSlowdown = 1.2;

}  // namespace

std::vector<UlWorkerSeat> ul_worker_seats(const rt::ThreadPlan& plan) {
  const rt::CpuSet& l1_ul = plan.find("l1-ul")->cpus;
  const rt::CpuSet& l1_rx = plan.find("l1-rx")->cpus;
  std::vector<UlWorkerSeat> seats;
  for (const rt::ThreadSpec& thread : plan.threads) {
    if (!thread.name.starts_with("l1-worker/")) {
      continue;
    }
    // Without realtime there is no mask, and nothing tells the class of the core.
    const auto cpu = static_cast<uint8_t>(std::countr_zero(thread.cpus.to_ullong()));
    const bool is_e = thread.cpus.any() && plan.e.cpus[cpu];
    seats.push_back({.spec = {.cpu = cpu,
                              .core = is_e ? CoreClass::E : CoreClass::P,
                              .khz = is_e ? plan.e.khz : plan.p.khz},
                     .thread = &thread,
                     .with_l1_ul = (thread.cpus & l1_ul).any(),
                     .with_l1_rx = (thread.cpus & l1_rx).any()});
  }
  return seats;
}

UlWorkers::UlWorkers(std::vector<UlWorkerSeat> seats) : seats_(std::move(seats)) {
  for (const UlWorkerSeat& seat : seats_) {
    steals_.push_back(&metrics::gauge("pool_steals", std::to_string(seat.spec.cpu)));
  }
}

Result<std::unique_ptr<UlWorkers>> UlWorkers::create(const L1Options& options,
                                                     const SlotClock& clock) {
  std::unique_ptr<UlWorkers> workers(new UlWorkers(
      options.realtime ? ul_worker_seats(*options.threads) : std::vector<UlWorkerSeat>{}));
  std::vector<WorkerSpec> specs;
  std::vector<rt::ThreadSpec> threads;
  for (const UlWorkerSeat& seat : workers->seats_) {
    specs.push_back(seat.spec);
    threads.push_back(*seat.thread);
  }
  Result<std::unique_ptr<WorkerPool>> pool = WorkerPool::create(specs, threads, clock);
  if (!pool) {
    return pool.error();
  }
  workers->pool_ = std::move(pool).value();
  Result<std::unique_ptr<CpuLdpcDecoder>> decoder =
      CpuLdpcDecoder::create(options.ldpc_backend, *workers->pool_, specs, clock);
  if (!decoder) {
    return decoder.error();
  }
  workers->decoder_ = std::move(decoder).value();
  if (const double slowdown = workers->decoder_->slowdown(); slowdown > kMaxSlowdown) {
    GSTACK_LOG(phy, warn,
               "ldpc decoder is slow, a full uplink will get fewer iterations slowdown={}",
               slowdown);
  }
  return workers;
}

void UlWorkers::set_busy(const UlBusyWindows& windows) noexcept {
  const auto earlier = [](const BusyWindow& a, const BusyWindow& b) noexcept {
    return a.begin_ns < b.begin_ns;
  };
  for (size_t i = 0; i < seats_.size(); ++i) {
    const UlWorkerSeat& worker = seats_[i];
    if (!worker.with_l1_ul && !worker.with_l1_rx) {
      continue;
    }
    std::array<BusyWindow,
               decltype(windows.l1_ul)::capacity() + decltype(windows.l1_rx)::capacity()>
        all{};
    const std::span ul(windows.l1_ul.data(), worker.with_l1_ul ? windows.l1_ul.size() : 0);
    const std::span rx(windows.l1_rx.data(), worker.with_l1_rx ? windows.l1_rx.size() : 0);
    std::merge(ul.begin(), ul.end(), rx.begin(), rx.end(), all.begin(), earlier);
    pool_->set_calendar(i, std::span(all).first(ul.size() + rx.size()));
  }
}

void UlWorkers::report() noexcept {
  for (size_t i = 0; i < steals_.size(); ++i) {
    steals_[i]->set(static_cast<double>(pool_->steals(i)));
  }
}

}  // namespace gstack::phy
