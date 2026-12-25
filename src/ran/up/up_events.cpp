#include "ran/up/up_events.h"

#include <utility>

#include "common/types.h"

namespace gstack::ran {

UpEvents::UpEvents(UpEventRing& ring, FdNotifier& ran_cp)
    : ring_(ring),
      ran_cp_(ran_cp),
      left_out_(metrics::counter("up_events_left_out")),
      capacity_(ring.free_slots()) {}

void UpEvents::write(UpEvent event) noexcept {
  event.seq = next_seq_++;
  GSTACK_ASSERT(ring_.try_push(event) && "up_evt is full");
  news_ = true;
}

void UpEvents::offer(const UpEvent& event) noexcept {
  if (ring_.free_slots() < capacity_ / 2) {
    left_out_.add();
    return;
  }
  write(event);
}

void UpEvents::notify() noexcept {
  if (std::exchange(news_, false)) {
    ran_cp_.notify();
  }
}

void UpEvents::on_error_indication(UeKey ue, PduSessionId session) noexcept {
  UpEvent event{};
  event.type = UpEvent::Type::GtpErrorIndication;
  event.ue = ue;
  event.session = session;
  write(event);
}

void UpEvents::on_path_failure(const IpAddress& peer) noexcept {
  UpEvent event{};
  event.type = UpEvent::Type::N3PathFailure;
  event.ue = kNoUe;
  event.peer = peer;
  write(event);
}

}  // namespace gstack::ran
