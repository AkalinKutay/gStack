#include "gnb/front_end/radio_rx.h"

#include <algorithm>
#include <limits>
#include <span>

#include "phy/api/messages.h"

namespace gstack::gnb {

using radio::RxResult;
using radio::RxStatus;

RadioRx::RadioRx(const RadioEnvironment& env)
    : env_(env), ul_notifier_(env.l1.ul_notifier()), tick_event_(trace::event("slot_tick")) {}

void RadioRx::start(int64_t slot) noexcept {
  next_sample_ = told_ = env_.timing.rx_start(slot);
  next_tick_ = slot + 1;
  cell_on_ = false;
  silent_ticks_ = 0;
  lost_in_slot_ = 0;
  coasting_ = false;
  coast_delay_ = 0;
  ticks_cell_off_ = 0;
}

int64_t RadioRx::resume_slot() const noexcept {
  return std::max(env_.timing.rx_slot(next_sample_ - 1) + 1, next_tick_ - 1);
}

bool RadioRx::run_once(const std::atomic<bool>& stop) noexcept {
  if (stop.load(std::memory_order_acquire)) return false;
  if (coasting_) return coast(stop);
  if (env_.shared.tx_failed.load(std::memory_order_acquire)) {
    give_up(RestartCause::device_error);
    return true;
  }

  const CellTiming& timing = env_.timing;
  const int64_t slot = timing.rx_slot(next_sample_);
  const auto offset = static_cast<size_t>(next_sample_ - timing.rx_start(slot));
  // The place of a slot was read 20 slots ago; this takes it over from the reader.
  if (offset == 0) static_cast<void>(env_.link.rx_chunk.free_slots());
  const std::span<cs16> packet = env_.link.rx_samples(slot).subspan(offset, env_.packet_samples);
  // The limit follows the next tick, not the next sample: with late data receive() would return at
  // once otherwise, and keep the CPU from radio-tx.
  const RxResult result =
      env_.radio.receive(packet, env_.clock.slot_start_ns(next_tick_) + kTickGraceNs);
  // Now, because observe() takes a stepped clock to the end of the packet.
  const bool late = is_late() && cell_on_;
  if (is_late() && !cell_on_) {
    skip_ticks();
    if (result.status == RxStatus::timeout) return true;  // the next tick is not due yet
  }

  switch (result.status) {
    case RxStatus::ok:
    case RxStatus::gap:
      GSTACK_ASSERT(result.time == next_sample_);
      take_packet(result.lost_samples);
      break;
    case RxStatus::restarted:  // no tick: the first packet of the new stream is there already
      GSTACK_ASSERT(result.time >= next_sample_ &&
                    timing.rx_start(timing.rx_slot(result.time)) == result.time);
      env_.metrics.lost_samples.add(static_cast<uint64_t>(result.time - next_sample_));
      next_sample_ = result.time;
      lose_until(next_sample_);
      lost_in_slot_ = 0;
      silent_ticks_ = 0;
      return true;
    case RxStatus::timeout:
      if (late) break;
      if (!tick(stop)) return false;
      if (++silent_ticks_ == kNoDataTicks) give_up(RestartCause::no_data);
      return true;
    case RxStatus::stopped:
      if (stop.load(std::memory_order_acquire)) return false;
      give_up(env_.shared.tx_failed.load(std::memory_order_acquire) ? RestartCause::device_error
                                                                    : RestartCause::stream_ended);
      return true;
    case RxStatus::device_error:
      give_up(RestartCause::device_error);
      return true;
  }
  if (late) {
    give_up(RestartCause::rx_late);
    return true;
  }
  while (next_sample_ >= timing.rx_start(next_tick_)) {
    if (!tick(stop)) return false;
  }
  return true;
}

void RadioRx::take_packet(uint32_t lost) noexcept {
  const SampleTime begin = next_sample_, end = begin + env_.packet_samples;
  next_sample_ = end;
  silent_ticks_ = 0;
  if (lost != 0) env_.metrics.lost_samples.add(lost);
  if (!env_.stepped) {
    // Not if L1 was told that they are lost.
    if (end > told_) tell_l1(begin, end, lost);
  } else {  // L1::step() takes whole slots only
    const int64_t slot = env_.timing.rx_slot(begin);
    lost_in_slot_ += lost;
    if (end == env_.timing.rx_start(slot + 1)) {
      if (end > told_) tell_l1(env_.timing.rx_start(slot), end, lost_in_slot_);
      lost_in_slot_ = 0;
    }
  }
  env_.clock.observe(end);
}

void RadioRx::tell_l1(SampleTime begin, SampleTime end, uint32_t lost) noexcept {
  bool fits = true;
  while (fits && told_ < begin) {
    const SampleTime next = std::min(begin, env_.timing.rx_start(env_.timing.rx_slot(told_) + 1));
    fits = push_chunk(told_, next, static_cast<uint32_t>(next - told_));
    if (fits) told_ = next;
  }
  if (fits && begin < end) {
    fits = push_chunk(begin, end, lost);
    if (fits) told_ = end;
  }
  // rx_chunk is full. The next call reports what is missing now as lost, so that L1 still hears of
  // every slot; without a cell nobody is interested.
  if (!fits && !env_.link.running.load(std::memory_order_acquire)) told_ = std::max(told_, end);
}

bool RadioRx::push_chunk(SampleTime begin, SampleTime end, uint32_t lost) noexcept {
  const int64_t slot = env_.timing.rx_slot(begin);
  if (env_.timing.plan(slot).ul_symbols == 0) return true;
  if (!env_.link.rx_chunk.try_push(
          {.slot = slot_point(slot),
           .time = begin,
           .first_sample = static_cast<uint32_t>(begin - env_.timing.rx_start(slot)),
           .count = static_cast<uint32_t>(end - begin),
           .lost = lost})) {
    return false;
  }
  if (!env_.stepped) ul_notifier_.notify();
  return true;
}

bool RadioRx::tick(const std::atomic<bool>& stop) noexcept {
  const int64_t slot = next_tick_;
  if (env_.stepped) {
    // Without this a tick from the clock could overtake radio-tx, and which events are there would
    // depend on the speed of the threads.
    if (!wait_until(stop,
                    [&] { return env_.shared.tx_done.load(std::memory_order_acquire) >= slot; })) {
      return false;
    }
    for (radio::RadioEvent event{}; env_.radio.wait_event(event, 0);) forward_event(event, env_);
  }
  ++next_tick_;
  if (const SampleTime limit = env_.timing.rx_start(slot - kMaxPendingSlots); told_ < limit) {
    lose_until(limit);
  }
  indicate(slot);
  if (env_.stepped) step(slot);
  return true;
}

void RadioRx::indicate(int64_t slot) noexcept {
  if (!env_.link.running.load(std::memory_order_acquire)) {
    if (cell_on_) env_.shared.first_target.store(kNoSlot, std::memory_order_release);
    cell_on_ = false;
    return;
  }
  const int64_t target = slot + env_.tick_to_target;
  const int64_t now = env_.clock.now_ns();
  if (!cell_on_) {
    // Overdue ticks are of the time before the cell.
    if (!env_.stepped &&
        slot < slot_count_at(env_.clock.sample_now(), env_.timing.slot_samples())) {
      return;
    }
    cell_on_ = true;
    env_.shared.first_target.store(target, std::memory_order_release);
  }
  phy::PhyIndication indication{};
  indication.type = phy::PhyIndication::Type::Slot;
  indication.slot = slot_point(slot);
  indication.slot_tick = {.target = slot_point(target),
                          .air_start_sample = static_cast<uint64_t>(
                              slot_start_sample(slot, env_.timing.slot_samples())),
                          .mono_ns = static_cast<uint64_t>(now)};
  // Full only if ran-slot stood still: at most 7 ticks come at once (platform.md 2.6).
  GSTACK_ASSERT(env_.link.ind_slot.try_push(indication));
  env_.link.ran_slot.notify();

  const int64_t latency_us = (now - env_.clock.slot_start_ns(slot)) / 1000;
  const auto shown = static_cast<uint32_t>(std::max<int64_t>(latency_us, 0));
  if (!env_.stepped) env_.metrics.tick_latency_us.record(shown);
  trace::emit(tick_event_, trace::Phase::instant, slot_index(indication.slot), shown);
}

void RadioRx::step(int64_t slot) noexcept {
  L1Link& link = env_.link;
  link.step_gate.run_turn();
  const int64_t due = slot + env_.tick_to_target;
  env_.l1.step(slot_point(due));

  RadioShared& shared = env_.shared;
  int64_t from = kNoSlot;
  if (link.running.load(std::memory_order_acquire)) {
    // A cell that this step has started gets its first tick next. radio-tx has to know it now,
    // because the lead of the first burst belongs to this slot.
    from = cell_on_ ? shared.first_target.load(std::memory_order_relaxed) : due + 1;
  }
  shared.cell_from[static_cast<size_t>(due) % RadioShared::kHistory].store(
      from, std::memory_order_relaxed);
  shared.stepped_to.store(due, std::memory_order_release);
  link.radio_tx.notify();
}

bool RadioRx::is_late() const noexcept {
  const int64_t n = env_.timing.slot_samples();
  return !env_.stepped && env_.clock.sample_now() - slot_start_sample(next_tick_ + coast_delay_,
                                                                      env_.timing.slot_samples()) >
                              kMaxTickDelaySlots * n;
}

void RadioRx::skip_ticks() noexcept {
  const int64_t on_air = slot_count_at(env_.clock.sample_now(), env_.timing.slot_samples());
  if (cell_on_) {
    coast_delay_ = on_air + 1 - next_tick_;
  } else {
    next_tick_ = std::max(next_tick_, on_air + 1);
  }
}

void RadioRx::give_up(RestartCause cause) noexcept {
  coasting_ = true;
  if (is_late()) skip_ticks();
  // In stepped mode radio-tx sees it from the next step on.
  env_.shared.rx_failed_from.store(
      env_.stepped ? next_tick_ + env_.tick_to_target : std::numeric_limits<int64_t>::min(),
      std::memory_order_relaxed);
  env_.shared.rx_failure.store(cause, std::memory_order_release);
}

bool RadioRx::coast(const std::atomic<bool>& stop) noexcept {
  if (env_.stepped) {
    if (env_.link.running.load(std::memory_order_acquire)) {
      ticks_cell_off_ = 0;
    } else if (ticks_cell_off_++ == kDrainTicks) {
      env_.shared.rx_drained.store(true, std::memory_order_release);
      env_.shared.status_changed.notify();
      return wait_until(stop, [] { return false; });
    }
  } else {
    if (is_late()) skip_ticks();
    const int64_t due = env_.clock.slot_start_ns(next_tick_ + coast_delay_) + kTickGraceNs;
    for (;;) {
      const uint32_t seen = env_.shared.rx_wake.prepare();
      if (stop.load(std::memory_order_acquire)) return false;
      if (!env_.shared.rx_wake.wait_until(seen, due)) break;
    }
  }
  if (const SampleTime end = env_.timing.rx_start(next_tick_); end > next_sample_) {
    env_.metrics.lost_samples.add(static_cast<uint64_t>(end - next_sample_));
    next_sample_ = end;
    lose_until(end);
    if (env_.stepped) env_.clock.observe(end);
  }
  return tick(stop);
}

template <class Ready>
bool RadioRx::wait_until(const std::atomic<bool>& stop, Ready ready) noexcept {
  for (;;) {
    const uint32_t seen = env_.shared.rx_wake.prepare();
    if (stop.load(std::memory_order_acquire)) return false;
    if (ready()) return true;
    env_.shared.rx_wake.wait(seen);
  }
}

}  // namespace gstack::gnb
