#include "phy/processor/ul_uplink.h"

#include <algorithm>
#include <optional>
#include <utility>

#include "common/rt/thread_plan.h"
#include "common/types.h"
#include "phy/processor/ul_workers.h"

namespace gstack::phy {
namespace {

HarqBuffer::Limits harq_limits(const L1Options& options) noexcept {
  return {.max_ue = options.max_ue,
          .max_ul_harq = options.max_ul_harq,
          .max_carrier_n_rb = options.max_carrier_n_rb};
}

}  // namespace

Result<std::unique_ptr<CpuUplink>> CpuUplink::open(const L1Options& options, const L1Ports& ports,
                                                   CpuL1Rings& rings) {
  Result<std::unique_ptr<UlWorkers>> workers = UlWorkers::create(options, ports.clock);
  if (!workers) {
    return workers.error();
  }
  return open(options, ports, rings, std::move(workers).value());
}

Result<std::unique_ptr<CpuUplink>> CpuUplink::open(const L1Options& options, const L1Ports& ports,
                                                   CpuL1Rings& rings,
                                                   std::unique_ptr<UlLdpcBackEnd> back_end) {
  Result<MappedRegion> soft_buffers = MappedRegion::create(
      HarqBuffer::required_bytes(harq_limits(options)), options.threads->page_size);
  if (!soft_buffers) {
    return soft_buffers.error();
  }
  return std::unique_ptr<CpuUplink>(
      new CpuUplink(options, ports, rings, std::move(soft_buffers).value(), std::move(back_end)));
}

CpuUplink::CpuUplink(const L1Options& options, const L1Ports& ports, CpuL1Rings& rings,
                     MappedRegion soft_buffers, std::unique_ptr<UlLdpcBackEnd> back_end)
    : ports_(ports),
      rings_(rings),
      duration_us_(metrics::histogram("stage_us", "l1_ul")),
      event_(trace::event("l1_ul")),
      grids_(kUlGrids, ResourceGrid(options.max_n_rx, options.max_carrier_n_rb)),
      intake_(options, ports, rings, grids_),
      indications_(ports.ind_ul),
      soft_buffers_(std::move(soft_buffers)),
      harq_(harq_limits(options), soft_buffers_.bytes(), ports.tb_ul),
      completions_(WorkerPool::kMaxWorkers, rings.ul),
      back_end_(std::move(back_end)),
      front_end_(options, harq_, indications_),
      decoding_(*back_end_, completions_, harq_, indications_, ports.clock) {
  for (uint8_t grid = 0; grid < kUlGrids; ++grid) {
    give_back_grid(grid);  // l1-ul, the producer of grid_free, does not run yet
  }
}

// --- l1-rx ---------------------------------------------------------------------------------------

void CpuUplink::run_rx(const std::atomic<bool>& stop) noexcept {
  for (;;) {
    const uint32_t seen = rings_.rx.prepare();
    if (stop.load(std::memory_order_acquire)) {
      return;
    }
    if (!intake_.serve()) {
      intake_.sleep(seen);
    }
  }
}

// --- l1-ul ---------------------------------------------------------------------------------------

void CpuUplink::run_ul(const std::atomic<bool>& stop) noexcept {
  for (;;) {
    const uint32_t seen = rings_.ul.prepare();
    if (stop.load(std::memory_order_acquire)) {
      break;
    }
    if (!serve_ul()) {
      rings_.ul.wait(seen);
    }
  }
  // Without a Stop before, TBs may still be decoded.
  decoding_.cancel();
  while (!decoding_.is_idle()) {
    const uint32_t seen = rings_.ul.prepare();
    if (!decoding_.collect()) {
      rings_.ul.wait(seen);
    }
  }
}

bool CpuUplink::serve_ul() noexcept {
  // The next slot before the ends of jobs: its UCI is due earlier.
  const bool has_job = serve_job();
  const bool has_ended = decoding_.collect();
  if (has_answer_ && decoding_.is_idle()) {
    acknowledge();
  }
  return has_job || has_ended;
}

bool CpuUplink::serve_job() noexcept {
  if (has_answer_ || !rings_.ul_job.try_pop(job_)) {
    return false;
  }
  const auto answer = [this](L1Control::Type type) noexcept {
    has_answer_ = true;
    answer_ = type;
  };
  switch (job_.type) {
    case UlSlotJob::Type::Slot:
      receive();
      return true;
    case UlSlotJob::Type::Late:
      for (const HarqRelease& release : job_.request.harq_release) {
        harq_.release(release);
      }
      front_end_.close(job_.request);
      decoding_.skip(job_.request.slot);
      break;
    case UlSlotJob::Type::Config:
      configure(*job_.context);
      answer(L1Control::Type::Config);
      break;
    case UlSlotJob::Type::Start:
      answer(L1Control::Type::Start);
      break;
    case UlSlotJob::Type::Stop:
      decoding_.cancel();
      answer(L1Control::Type::Stop);
      break;
    case UlSlotJob::Type::Step:
      answer(L1Control::Type::Step);
      break;
  }
  rings_.rx.notify();  // see UlIntake::pass()
  return true;
}

void CpuUplink::receive() noexcept {
  const UlTtiRequest& request = job_.request;
  const int64_t begin_ns = ports_.clock.now_ns();
  const trace::Scope scope(event_, slot_index(request.slot));
  for (const HarqRelease& release : request.harq_release) {
    harq_.release(release);
  }
  const bool is_lost = job_.lost_samples != 0;
  if (is_lost) {
    front_end_.close(request);
  }
  const FoundPuschs& found = is_lost ? nothing_ : front_end_.receive(request, grids_[job_.grid]);
  give_back_grid(job_.grid);
  std::optional<ComingSlot> coming;
  if (job_.has_next) {
    coming = {.request = &job_.next, .puschs = front_end_.examine(job_.next)};
  }
  // l1-rx has begun with the PRACH when it had passed on the slot.
  decoding_.decode(request, found, coming ? &*coming : nullptr,
                   is_lost || request.prach.empty() ? 0 : begin_ns);
  duration_us_.record(static_cast<uint64_t>(ports_.clock.now_ns() - begin_ns) / 1'000);
}

void CpuUplink::configure(const CellContext& cell) noexcept {
  if (!owns_pool_) {
    ports_.tb_ul.bind_owner();
    owns_pool_ = true;
  }
  // The cell is off and all grids are back.
  for (ResourceGrid& grid : grids_) {
    grid.resize(cell.config.n_rx, cell.config.carrier_n_rb);
  }
  front_end_.configure(cell);
  decoding_.configure(cell);
}

void CpuUplink::acknowledge() noexcept {
  has_answer_ = false;
  GSTACK_ASSERT(rings_.l1_ack.try_push(answer_));
  rings_.dl.notify();
}

void CpuUplink::give_back_grid(uint8_t grid) noexcept {
  GSTACK_ASSERT(rings_.grid_free.try_push(grid));
}

}  // namespace gstack::phy
