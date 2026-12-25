#include "ran/mac/sched/link/timing_advance.h"

#include <algorithm>
#include <cmath>

namespace gstack::ran {
namespace {

constexpr float kFilterSlots = 200;  // 100 ms
constexpr uint32_t kSlotsPerMs = 2;
// 16 * 64 / 2^mu * T_c with T_c = 1 / (480 kHz * 4096), TS 38.213 V17.14.0 4.2 and TS 38.211
// V17.11.0 4.1
constexpr float kStepNs = 1e9F * 16 * 64 / 2 / (480e3F * 4096);
constexpr int32_t kNoChange = 31;

}  // namespace

void TimingAdvance::start(SlotPoint now, uint16_t time_alignment_ms) noexcept {
  set_timer(time_alignment_ms);
  started_ = measured_ = now;
  offset_ns_ = 0;
  is_owed_ = on_the_way_ = false;
}

void TimingAdvance::on_random_access(SlotPoint now) noexcept {
  started_ = expired(now) ? now : started_;
  measured_ = now;
  offset_ns_ = 0;
  on_the_way_ = false;
  is_owed_ = true;
}

void TimingAdvance::set_timer(uint16_t time_alignment_ms) noexcept {
  timer_slots_ = time_alignment_ms == kInf16 ? 0 : kSlotsPerMs * time_alignment_ms;
}

void TimingAdvance::on_offset(SlotPoint slot, int32_t offset_ns) noexcept {
  const int32_t elapsed = slot_distance(slot, measured_);
  if (elapsed <= 0) {
    return;
  }
  // The filter starts from 0, where the last command has put the UE, so a single measurement never
  // makes a command.
  const auto slots = static_cast<float>(elapsed);
  offset_ns_ += (static_cast<float>(offset_ns) - offset_ns_) * slots / (slots + kFilterSlots);
  measured_ = slot;
}

std::optional<uint8_t> TimingAdvance::due(SlotPoint now) const noexcept {
  const bool is_late =
      timer_slots_ != 0 && slot_distance(now, started_) >= static_cast<int32_t>(timer_slots_ / 2);
  if (on_the_way_ || (std::abs(offset_ns_) < kStepNs && !is_late && !is_owed_)) {
    return std::nullopt;
  }
  const auto steps = static_cast<int32_t>(std::lround(offset_ns_ / kStepNs));
  return static_cast<uint8_t>(std::clamp(kNoChange + steps, 0, 63));
}

void TimingAdvance::on_sent(SlotPoint now, uint8_t harq_id) noexcept {
  on_the_way_ = true;
  harq_id_ = harq_id;
  sent_ = now;
}

void TimingAdvance::on_result(uint8_t harq_id, bool ok, bool given_up,
                              SlotPoint ack_slot) noexcept {
  if (!on_the_way_ || harq_id != harq_id_ || (!ok && !given_up)) {
    return;
  }
  on_the_way_ = false;
  if (ok) {
    is_owed_ = false;
    started_ = sent_;
    offset_ns_ = 0;
    // The UE moves 6 slots after the PDSCH: k + 1 with k = 5 of TS 38.213 V17.14.0 4.2, from
    // N_T,1 = 0.464 ms, N_T,2 = 0.428 ms, N_TA,max = 1.002 ms and 0.5 ms. The HARQ-ACK comes at
    // least 2 slots after the PDSCH, so what follows it by 4 slots shows the new timing.
    measured_ = ack_slot + 3;
  }
}

bool TimingAdvance::expired(SlotPoint now) const noexcept {
  return timer_slots_ != 0 && slot_distance(now, started_) >= static_cast<int32_t>(timer_slots_);
}

}  // namespace gstack::ran
