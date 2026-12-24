#include "ran/mac/ra/ue_links.h"

namespace gstack::ran {

// --- Life ---------------------------------------------------------------------------------------

void UeLinks::set_up(Ue& ue) noexcept {
  ue.state = State::Up;
  ue.first_order.reset();
  ue.last_order.reset();
  ue.silent_until.reset();
}

void UeLinks::add(UeIndex ue) noexcept {
  GSTACK_ASSERT(at(ue).state == State::Absent && "the UE index is in use");
  set_up(at(ue));
}

void UeLinks::await_refresh(UeIndex ue, Rnti rnti) noexcept {
  GSTACK_ASSERT(at(ue).state != State::Absent && rnti != 0);
  at(ue).awaited = rnti;
}

void UeLinks::change_over(UeIndex ue, bool by_refresh) noexcept {
  GSTACK_ASSERT(at(ue).state != State::Absent);
  set_up(at(ue));
  at(ue).awaited = 0;
  at(ue).arriving = by_refresh;
}

// --- Failure ------------------------------------------------------------------------------------

// The first order goes out at once.
void UeLinks::lose(Ue& ue, State state) noexcept {
  set_up(ue);
  ue.state = state;
}

bool UeLinks::fail(UeIndex index, L2Event::RlfCause cause) noexcept {
  Ue& ue = at(index);
  GSTACK_ASSERT(ue.state != State::Absent && cause != L2Event::RlfCause::TimingAlignment);
  if (ue.awaited != 0 || ue.state == State::Broken) {
    return false;
  }
  const bool reported = ue.state == State::Failed;
  if (cause == L2Event::RlfCause::RlcMaxRetx) {
    // Also after Dtx: hearing the UE does not bring back what RLC has given up.
    lose(ue, State::Broken);
  } else if (ue.state == State::TimingLost) {
    ue.state = State::Failed;
  } else if (!reported) {
    lose(ue, State::Failed);
  }
  return !reported;
}

void UeLinks::lose_timing(UeIndex index) noexcept {
  Ue& ue = at(index);
  GSTACK_ASSERT(ue.state != State::Absent);
  ue.arriving = false;  // its resources are gone in any case
  if (ue.state == State::Up) {
    lose(ue, State::TimingLost);
  }
}

void UeLinks::on_cell_stopped() noexcept {
  for (Ue& ue : ues_) {
    if (ue.state != State::Absent) {
      lose(ue, State::Broken);
      ue.arriving = false;
    }
  }
}

uint32_t UeLinks::advance(SlotPoint slot) noexcept {
  uint32_t failed = 0;
  for (size_t i = 0; i < ues_.size(); ++i) {
    Ue& ue = ues_[i];
    if (ue.state == State::TimingLost && ue.awaited == 0 && ue.first_order &&
        slot_distance(slot, *ue.first_order) >= kOrderPeriodSlots) {
      ue.state = State::Failed;
      failed |= uint32_t{1} << i;
    }
    if (ue.silent_until && slot_distance(slot, *ue.silent_until) >= 0) {
      lose(ue, State::Broken);
    }
  }
  return failed;
}

std::optional<UeIndex> UeLinks::next_order(SlotPoint slot, uint32_t listening) const noexcept {
  std::optional<UeIndex> next;
  int32_t longest = kOrderPeriodSlots - 1;
  for (size_t i = 0; i < ues_.size(); ++i) {
    const Ue& ue = ues_[i];
    if (ue.state == State::Absent || ue.state == State::Up || ue.silent_until ||
        (listening >> i & 1U) == 0) {
      continue;
    }
    // One that has had no order yet goes first.
    const int32_t waited = ue.last_order ? slot_distance(slot, *ue.last_order) : INT32_MAX;
    if (waited > longest) {
      longest = waited;
      next = static_cast<UeIndex>(i);
    }
  }
  return next;
}

void UeLinks::on_order(UeIndex index, SlotPoint slot) noexcept {
  Ue& ue = at(index);
  ue.last_order = slot;
  if (!ue.first_order) {
    ue.first_order = slot;
  }
}

// --- Signs of life ------------------------------------------------------------------------------

UeLinks::Answer UeLinks::on_msg3(UeIndex index, SlotPoint slot) noexcept {
  Ue& ue = at(index);
  GSTACK_ASSERT(ue.state != State::Absent);
  if (ue.state == State::Broken) {
    if (!ue.silent_until) {  // its next attempts do not prolong it
      ue.silent_until = slot + kSilenceSlots;
    }
    return {.answered = false, .recovered = false, .resources_lost = false};
  }
  const Answer answer{
      .answered = true, .recovered = ue.state == State::Failed, .resources_lost = !ue.arriving};
  set_up(ue);
  return answer;
}

bool UeLinks::on_pusch(UeIndex index) noexcept {
  Ue& ue = at(index);
  GSTACK_ASSERT(ue.state != State::Absent);
  ue.arriving = false;
  if (ue.state != State::Failed) {
    return false;
  }
  set_up(ue);
  return true;
}

}  // namespace gstack::ran
