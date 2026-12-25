#include "gnb/front_end/radio_tx.h"

#include <span>

#include "phy/api/messages.h"

namespace gstack::gnb {

using radio::RadioEventType;
using radio::TxChunk;
using radio::TxStatus;

RadioTx::RadioTx(const RadioEnvironment& env)
    : env_(env), zeros_(env.timing.slot_samples()), transmit_event_(trace::event("transmit")) {}

void RadioTx::start(int64_t slot) noexcept {
  first_ = next_ = slot;
  burst_open_ = false;
  resumes_ = false;
  device_down_ = false;
  events_.clear();
  while (env_.shared.events.size() != 0) {
    radio::RadioEvent event{};
    static_cast<void>(env_.shared.events.try_pop(event));
  }
  monitor_.reset();
  publish({});
}

bool RadioTx::run_once(const std::atomic<bool>& stop) noexcept {
  const int64_t slot = next_;
  if (stop.load(std::memory_order_acquire)) return false;
  if (env_.stepped && !wait_for_step(slot, stop)) return false;

  const bool has_dl = env_.timing.plan(slot).dl_symbols != 0;
  const phy::TxSlot* from_l1 = nullptr;
  if (has_dl) {
    from_l1 = find(slot, stop);
  } else if (!env_.stepped) {
    wait_without_cell(slot, stop);
  }
  if (stop.load(std::memory_order_acquire)) return false;
  const int64_t cell = first_of_cell(slot);
  apply_events(slot);

  missed_reported_ = false;
  const bool of_cell = has_dl && slot >= cell;
  if (of_cell && from_l1 == nullptr) {
    env_.metrics.dl_slot_missed.add();
    trace::trigger("dl_slot_missed");
    report_missed(slot);
  }
  const TxChunk chunk = make_chunk(slot, from_l1 != nullptr, cell);
  const bool on_air = chunk.n_active != 0 && chunk.active[0].begin == 0;
  if (of_cell && !on_air) {  // the lead of this burst did not go out: it begins one slot later
    lose_slot(slot);
    report_missed(slot);
  }
  // What L1 delivered before the cell stopped still counts.
  const bool expected = of_cell || (from_l1 != nullptr && on_air);
  const bool goes_on = send(chunk, slot, expected, stop);
  // Not before: from here on L1 may write to the samples of this slot again (l1_link.h).
  if (from_l1 != nullptr) static_cast<void>(env_.link.tx_slot.try_pop(from_l1_));
  if (!goes_on) return false;
  publish(monitor_.update(slot));

  ++next_;
  if (env_.stepped) {
    env_.shared.tx_done.store(next_, std::memory_order_release);
    env_.shared.rx_wake.notify();
  }
  return true;
}

bool RadioTx::wait_for_step(int64_t slot, const std::atomic<bool>& stop) noexcept {
  for (;;) {
    const uint32_t seen = env_.link.radio_tx.prepare();
    if (stop.load(std::memory_order_acquire)) return false;
    if (env_.shared.stepped_to.load(std::memory_order_acquire) >= slot) return true;
    env_.link.radio_tx.wait(seen);
  }
}

int64_t RadioTx::cutoff_ns(int64_t slot) const noexcept {
  return env_.clock.slot_start_ns(slot) - env_.tx_cutoff_ns;
}

void RadioTx::wait_without_cell(int64_t slot, const std::atomic<bool>& stop) noexcept {
  const int64_t cutoff = cutoff_ns(slot);
  for (;;) {
    const uint32_t seen = env_.link.radio_tx.prepare();
    if (stop.load(std::memory_order_acquire) || first_of_cell(slot) != kNoSlot) return;
    if (!env_.link.radio_tx.wait_until(seen, cutoff)) return;
  }
}

const phy::TxSlot* RadioTx::find(int64_t slot, const std::atomic<bool>& stop) noexcept {
  const SlotPoint wanted = slot_point(slot);
  const int64_t cutoff = cutoff_ns(slot);
  for (;;) {
    const uint32_t seen = env_.link.radio_tx.prepare();
    while (env_.link.tx_slot.try_peek(from_l1_)) {
      const int32_t distance = slot_distance(from_l1_.slot, wanted);
      if (distance > 0) return nullptr;  // L1 left this one out
      if (distance == 0) {
        GSTACK_ASSERT(from_l1_.time == slot_start_sample(slot, env_.timing.slot_samples()));
        GSTACK_ASSERT((from_l1_.tx_active_mask & ~env_.timing.plan(slot).dl_symbols) == 0);
        return &from_l1_;
      }
      // Too late: it was reported when its time came. Nobody has read its samples.
      static_cast<void>(env_.link.tx_slot.try_pop(from_l1_));
    }
    if (env_.stepped || stop.load(std::memory_order_acquire)) return nullptr;
    if (!env_.link.radio_tx.wait_until(seen, cutoff)) return nullptr;
  }
}

int64_t RadioTx::first_of_cell(int64_t now) const noexcept {
  const RadioShared& shared = env_.shared;
  if (env_.stepped) {
    // relaxed: stepped_to was read before.
    return shared.cell_from[static_cast<size_t>(now) % RadioShared::kHistory].load(
        std::memory_order_relaxed);
  }
  return env_.link.running.load(std::memory_order_acquire)
             ? shared.first_target.load(std::memory_order_acquire)
             : kNoSlot;
}

TxChunk RadioTx::make_chunk(int64_t slot, bool has_samples, int64_t cell) const noexcept {
  const SlotPlan& plan = env_.timing.plan(slot);
  TxChunk chunk{.time = slot_start_sample(slot, env_.timing.slot_samples()),
                .samples = zeros_,
                .active = {},
                .n_active = 0,
                .burst_continues = false};
  // A burst that is on air is finished, also when the cell stops in the middle of it: the device
  // would run dry otherwise. After a late slot the radio starts it again, with a lead of its own
  // (platform.md 3.1).
  const uint32_t lead = env_.timing.tx_lead_samples();
  const bool begins = plan.dl_symbols != 0 && slot >= cell && (resumes_ || lead == 0);
  if (plan.burst_end != 0 && (burst_open_ || begins)) {
    if (has_samples) chunk.samples = env_.link.tx_samples(slot);
    chunk.active[chunk.n_active++] = {0, plan.burst_end};
    chunk.burst_continues = plan.burst_continues;
  }
  // Every other burst begins with its lead at the end of the slot before.
  if (!chunk.burst_continues && lead != 0 && slot + 1 >= cell &&
      env_.timing.plan(slot + 1).dl_symbols != 0) {
    const uint32_t end = env_.timing.slot_samples();
    chunk.active[chunk.n_active++] = {end - lead, end};
    chunk.burst_continues = true;
  }
  return chunk;
}

bool RadioTx::send(const TxChunk& chunk, int64_t slot, bool expected,
                   const std::atomic<bool>& stop) noexcept {
  TxStatus status = TxStatus::device_error;
  if (!device_down_) {
    const uint32_t index = slot_index(slot_point(slot));
    const int64_t before = env_.clock.now_ns();
    trace::emit(transmit_event_, trace::Phase::begin, index);
    status = env_.radio.transmit(chunk);
    trace::emit(transmit_event_, trace::Phase::end, index);
    if (!env_.stepped) {
      env_.metrics.radio_tx_us.record(static_cast<uint64_t>((env_.clock.now_ns() - before) / 1000));
    }
  }
  const bool in_burst = burst_open_ || resumes_;
  burst_open_ = status == TxStatus::ok && chunk.burst_continues;
  resumes_ = status == TxStatus::late && chunk.burst_continues && in_burst;
  if (status == TxStatus::ok) return true;
  if (status == TxStatus::stopped) {
    if (stop.load(std::memory_order_acquire)) return false;
    status = TxStatus::device_error;
  }

  if (chunk.n_active != 0) {  // a silent slot loses nothing
    if (status == TxStatus::late) env_.metrics.tx_host_late.add();
    lose_slot(slot);
  }
  if (expected) report_missed(slot);
  if (status != TxStatus::device_error || device_down_) return true;
  device_down_ = true;
  monitor_.fail(RestartCause::device_error);
  return end_reception(slot, stop);
}

// radio-rx learns that the device is gone. In stepped mode it may wait for samples that cannot be
// sent any more, and only Radio::stop() ends that; first it takes everything that was sent, so
// that it always ends at the same sample.
bool RadioTx::end_reception(int64_t slot, const std::atomic<bool>& stop) noexcept {
  if (env_.stepped && !wait_for_step(slot + env_.tick_to_target, stop)) return false;
  env_.shared.tx_failed.store(true, std::memory_order_release);
  if (env_.stepped) env_.shared.stop_radio(env_.radio);
  return true;
}

void RadioTx::apply_events(int64_t now) noexcept {
  RadioShared& shared = env_.shared;
  if (const RestartCause cause = shared.rx_failure.load(std::memory_order_acquire);
      cause != RestartCause::none && now >= shared.rx_failed_from.load(std::memory_order_relaxed)) {
    monitor_.fail(cause);
    device_down_ = true;
  }
  if (!env_.stepped) {
    for (radio::RadioEvent event{}; shared.events.try_pop(event);) apply(event);
    return;
  }
  // The step of this slot came with tick now - tick_to_target. radio-tx was done with the slot
  // before that tick then, and the device knows what became of a slot once the next one is sent. So
  // all events of the slots up to two before the tick are here; of later ones there may be some.
  const int64_t complete = now - env_.tick_to_target - 2;
  while (!events_.full()) {
    radio::RadioEvent event{};
    if (!shared.events.try_pop(event)) break;
    events_.push_back(event);
  }
  for (size_t i = 0; i < events_.size();) {
    if (slot_count_at(events_[i].time, env_.timing.slot_samples()) <= complete) {
      apply(events_[i]);
      events_.erase_unordered(i);
    } else {
      ++i;
    }
  }
}

void RadioTx::apply(const radio::RadioEvent& event) noexcept {
  const int64_t slot = slot_count_at(event.time, env_.timing.slot_samples());
  if (slot < first_) return;  // of the stream before a restart
  if (event.type == RadioEventType::rx_overflow) {
    monitor_.lose_reception(slot);
  } else {
    lose_slot(slot);
  }
}

void RadioTx::lose_slot(int64_t slot) noexcept {
  if (!monitor_.lose_slot(slot)) return;
  env_.metrics.slot_lost_tx.add();
  trace::trigger("slot_lost_tx");
}

void RadioTx::report_missed(int64_t slot) noexcept {
  if (missed_reported_) return;
  missed_reported_ = true;
  phy::PhyIndication indication{};
  indication.type = phy::PhyIndication::Type::Error;
  indication.slot = slot_point(slot);
  indication.error = {.message = phy::MessageId::DlTti,
                      .code = phy::ErrorCode::SlotMissed,
                      .pdu_type = phy::PduType::None,
                      .rnti = 0,
                      .pdu = 0};
  if (!env_.link.ind_tx.try_push(indication)) env_.metrics.ind_tx_dropped.add();
}

void RadioTx::publish(RadioStatus status) noexcept {
  if (status == published_) return;
  published_ = status;
  env_.metrics.radio_state.set(static_cast<double>(status.state));
  env_.shared.status.store(status, std::memory_order_release);
  env_.shared.status_changed.notify();
  if (status.state != RadioState::running) trace::trigger("radio_state");
}

}  // namespace gstack::gnb
