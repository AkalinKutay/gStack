#include "phy/processor/ul_decoding.h"

#include <algorithm>
#include <atomic>
#include <utility>

#include "common/trace/trace.h"
#include "phy/ldpc/ul_plan.h"
#include "phy/uplink/pusch_decoding.h"

namespace gstack::phy {
namespace {

// Before SFN 0 a stepped clock is negative.
uint64_t to_unsigned(int64_t ns) noexcept {
  return static_cast<uint64_t>(std::max<int64_t>(ns, 0));
}

}  // namespace

UlDecoding::UlDecoding(UlLdpcBackEnd& back_end, SerialExecutor& completions, HarqBuffer& harq,
                       UlIndications& indications, const SlotClock& clock)
    : back_end_(back_end),
      decoder_(back_end.decoder()),
      completions_(completions),
      harq_(harq),
      indications_(indications),
      clock_(clock),
      schedule_(clock),
      rejected_(metrics::counter("pool_reject")),
      capped_(metrics::counter("ldpc_iter_capped")),
      deadline_hits_(metrics::counter("deadline_hit")),
      no_soft_buffer_(metrics::counter("ul_soft_buffer_exhausted")),
      due_missed_(metrics::counter("ul_due_missed")),
      due_margin_us_(metrics::histogram("ul_due_margin_us")) {}

void UlDecoding::configure(const CellContext& cell) noexcept {
  GSTACK_ASSERT(is_idle());
  cell_ = &cell;
  schedule_.configure(cell);
}

void UlDecoding::decode(const UlTtiRequest& request, const FoundPuschs& found,
                        const ComingSlot* coming, int64_t prach_ns) noexcept {
  is_awaiting_ = coming != nullptr;
  if (is_awaiting_) {
    awaited_ = coming->request->slot;
  }
  back_end_.set_busy(schedule_.busy_windows(coming, prach_ns));
  if (!found.empty()) {
    const UlPlanSlot result = plan(request, found, coming);
    for (size_t i = 0; i < found.size(); ++i) {
      start(request, found[i], (result.accepted >> i & 1) != 0, result.limit);
    }
  }
  raise_limit();
}

void UlDecoding::skip(SlotPoint slot) noexcept {
  if (is_awaiting_ && slot == awaited_) {
    is_awaiting_ = false;
    back_end_.set_busy({});
    raise_limit();
  }
}

// ready_ns: when l1-ul can begin with this TB, and afterwards with the next one.
void UlDecoding::add(UlPlanSlot& slot, const GrantedPusch& pusch,
                     int64_t& ready_ns) const noexcept {
  ready_ns += UlSchedule::rate_recovery_ns(*pusch.pdu, *pusch.grant);
  UlPlanTb tb = plan_tb(*pusch.pdu, *pusch.grant, harq_);
  tb.ready_ns = to_unsigned(ready_ns);
  slot.tbs.push_back(tb);
}

UlPlanSlot UlDecoding::plan(const UlTtiRequest& request, const FoundPuschs& found,
                            const ComingSlot* coming) const noexcept {
  std::array<UlPlanSlot, 2> slots;
  slots[0].deadline_ns = to_unsigned(schedule_.plan_deadline_ns(request.pusch_due));
  int64_t ready_ns = clock_.now_ns();
  for (const FoundPusch& pusch : found) {
    add(slots[0], pusch.granted, ready_ns);
  }
  const bool has_next = coming != nullptr && !coming->puschs.empty();
  if (has_next) {
    slots[1].deadline_ns = to_unsigned(schedule_.plan_deadline_ns(coming->request->pusch_due));
    ready_ns = schedule_.earliest_ready_ns(*coming);
    for (const GrantedPusch& pusch : coming->puschs) {
      add(slots[1], pusch, ready_ns);
    }
  }
  plan_ul(std::span(slots).first(has_next ? 2 : 1), cell_->config.ldpc_max_iterations,
          [this](std::span<const UlPlanSlot> plan) noexcept { return decoder_.fits(plan, false); });
  return slots[0];
}

void UlDecoding::start(const UlTtiRequest& request, const FoundPusch& pusch, bool is_accepted,
                       uint8_t limit) noexcept {
  const PuschPdu& pdu = *pusch.granted.pdu;
  const PuschGrant& grant = *pusch.granted.grant;
  HarqRecord* const record = harq_.record_for(pdu, grant);
  if (record == nullptr) {  // nothing is kept, so L2 has to ask for the same transmission again
    no_soft_buffer_.add();
    indications_.crc(request.slot, crc_not_processed(pdu));
    return;
  }
  combine(grant, pusch.ul_sch, *record);
  if (!record->tb) {
    indications_.error(request.slot, ErrorCode::PoolExhausted, pdu);
    indications_.crc(request.slot, pusch.crc);
    return;
  }

  Decoding* tb = &refused_;
  if (is_accepted) {
    tb = std::find_if(running_.begin(), running_.end(),
                      [](const Decoding& d) noexcept { return d.record == nullptr; });
    if (tb == running_.end()) {
      rejected_.add();
      tb = &refused_;
    }
  }
  tb->record = record;
  tb->crc = pusch.crc;
  tb->slot = request.slot;
  tb->due = request.pusch_due;
  describe_job(*record, tb->job);
  if (tb != &refused_) {
    tb->job.deadline_ns = to_unsigned(schedule_.deadline_ns(request.pusch_due));
    // relaxed: submit() publishes the job.
    tb->job.iteration_limit.store(limit, std::memory_order_relaxed);
    tb->job.completion = &completions_;
    tb->job.on_done = [this, tb](uint32_t) noexcept {
      ended_.push_back(static_cast<uint8_t>(tb - running_.data()));
      for (size_t i = ended_.size() - 1; i > 0; --i) {
        if (slot_distance(running_[ended_[i - 1]].due, tb->due) <= 0) {
          return;
        }
        std::swap(ended_[i - 1], ended_[i]);
      }
    };
    if (decoder_.submit(tb->job)) {
      ++n_running_;
      return;
    }
  }
  finish(*tb);  // no code block is decoded
}

void UlDecoding::finish(Decoding& tb) noexcept {
  BufferRef data{};
  const bool has_data = conclude(tb.job, *tb.record, harq_, tb.crc, data);
  tb.record = nullptr;
  if (has_data) {
    indications_.crc_and_data(tb.slot, tb.crc, data);
  } else {
    indications_.crc(tb.slot, tb.crc);
  }
  const int64_t margin_ns = schedule_.start_ns(tb.due) - clock_.now_ns();
  due_margin_us_.record(to_unsigned(margin_ns) / 1'000);
  if (margin_ns < 0) {  // the histogram has only a 0 for it
    due_missed_.add();
  }
  if (tb.crc.deadline_hit) {
    deadline_hits_.add();
    trace::trigger("deadline_hit");
  }
}

// The ends come sorted by worker. A TB of the next slot in front would take the time that is left
// for the report of the one before.
bool UlDecoding::finish_ended() noexcept {
  if (completions_.run_pending() == 0) {
    return false;
  }
  for (const uint8_t place : ended_) {
    Decoding& tb = running_[place];
    --n_running_;
    if (tb.job.iteration_limit.load(std::memory_order_relaxed) <
        cell_->config.ldpc_max_iterations) {
      capped_.add();
    }
    finish(tb);
  }
  ended_.clear();
  return true;
}

bool UlDecoding::collect() noexcept {
  if (!finish_ended()) {
    return false;
  }
  if (is_idle()) {
    back_end_.report();
  }
  raise_limit();
  return true;
}

void UlDecoding::cancel() noexcept {
  is_awaiting_ = false;
  static_cast<void>(finish_ended());
  harq_.release_all();
}

// The time that a slot has not used goes to the one behind it, as soon as that is the only one left
// (phy.md 4.1, 5.4). Not while another one is to come, for which the plan has left it.
void UlDecoding::raise_limit() noexcept {
  if (is_awaiting_) {
    return;
  }
  const uint8_t max_iterations = cell_->config.ldpc_max_iterations;
  UlPlanSlot slot;
  slot.limit = max_iterations;
  const Decoding* first = nullptr;
  const uint64_t now_ns = to_unsigned(clock_.now_ns());
  // relaxed: this thread is the only one that writes them.
  const auto is_decoding = [](const Decoding& tb) noexcept {
    return tb.record != nullptr && !tb.job.cancel.load(std::memory_order_relaxed);
  };
  for (const Decoding& tb : running_) {
    if (!is_decoding(tb)) {
      continue;
    }
    if (first == nullptr) {
      first = &tb;
      slot.deadline_ns = to_unsigned(schedule_.plan_deadline_ns(tb.due));
      slot.limit = tb.job.iteration_limit.load(std::memory_order_relaxed);
    } else if (tb.slot != first->slot) {
      return;
    }
    slot.tbs.push_back({.ready_ns = now_ns,
                        .active_rows = tb.job.active_rows,
                        .lifting_size = tb.job.lifting_size,
                        .base_graph = tb.job.base_graph,
                        // acquire: pairs with the worker that has finished a code block.
                        .n_cb = tb.job.cbs_left.load(std::memory_order_acquire)});
  }
  const uint8_t before = slot.limit;
  if (before >= max_iterations) {
    return;
  }
  slot.accepted = static_cast<uint8_t>((1U << slot.tbs.size()) - 1U);
  raise_ul(slot, max_iterations,
           [this](std::span<const UlPlanSlot> plan) noexcept { return decoder_.fits(plan, true); });
  if (slot.limit == before) {
    return;
  }
  for (Decoding& tb : running_) {
    if (is_decoding(tb)) {
      tb.job.iteration_limit.store(slot.limit, std::memory_order_release);
    }
  }
}

}  // namespace gstack::phy
