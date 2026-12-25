#include "ran/up/ran_up.h"

#include <sys/epoll.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <string>
#include <system_error>
#include <utility>

namespace gstack::ran {
namespace {

using up::Direction;
using up::Drb;

// Of one kind of work in a turn. A piece of work that has begun is finished: PDCP keeps its calls
// below 0.2 ms on an E core, a batch for N3 takes 0.1 ms. There are seven kinds, so that a turn
// stays below the 2 ms that a message may wait in its ring (ran-protocols.md 11).
constexpr int64_t kShareNs = 100'000;

// The timers of 64 DRBs run once in this time, the other DRBs follow in the next rounds.
constexpr uint64_t kSweepUs = 1000;
constexpr uint64_t kSecondUs = 1'000'000;

// Bytes that a DRB may send before the next one has its turn. Has to be more than one PDU, or a
// large one would never go.
constexpr uint32_t kPumpBytes = 16384;
static_assert(kPumpBytes >= up::kMaxPduBytes);

// PDCP delivers 256 SDUs in one call and leaves the rest to the next ones. A call that delivers
// this many may have left some.
constexpr size_t kLongRun = 64;

Error failure(const char* what, int error) {
  return Error{Errc::io_error,
               std::string("ran-up: ") + what + ": " + std::generic_category().message(error)};
}

}  // namespace

Result<std::unique_ptr<RanUp>> RanUp::create(const UpPorts& ports, const UpLimits& limits) {
  const int epoll = epoll_create1(EPOLL_CLOEXEC);
  if (epoll < 0) {
    return failure("epoll_create1", errno);
  }
  std::unique_ptr<RanUp> ran_up(new RanUp(ports, limits, epoll));  // closes epoll
  for (const int fd : {ports.wake.fd(), ports.n3.fd()}) {
    epoll_event event{};
    event.events = EPOLLIN;
    event.data.fd = fd;
    if (epoll_ctl(epoll, EPOLL_CTL_ADD, fd, &event) != 0) {
      return failure("epoll_ctl", errno);
    }
  }
  return ran_up;
}

RanUp::RanUp(const UpPorts& ports, const UpLimits& limits, int epoll)
    : ports_(ports),
      epoll_(epoll),
      uplink_(ports.n3, limits.uplink),
      held_(limits.held_messages),
      drb_ports_{.pdcp = ports.pdcp,
                 .sdap = ports.sdap,
                 .uplink = uplink_,
                 .events = ports.events,
                 .now_us = now_us_},
      drbs_(std::make_unique<Drb[]>(up::kPlaces)) {
  for (size_t place = 0; place < up::kPlaces; ++place) {
    free_.add(place);
  }
}

RanUp::~RanUp() { ::close(epoll_); }

// --- The loop ------------------------------------------------------------------------------------

void RanUp::run(const std::atomic<bool>& stop) noexcept {
  while (true) {
    // First, so that neither a message nor the end is missed: both come before their notify().
    const uint32_t seen = ports_.wake.prepare();
    if (stop.load(std::memory_order_acquire)) {
      return;
    }
    if (run_once()) {
      continue;
    }
    if (ports_.wake.arm(seen)) {
      // Which of the two descriptors it was does not matter: a turn looks at everything.
      std::array<epoll_event, 2> ready{};
      epoll_wait(epoll_, ready.data(), static_cast<int>(ready.size()), sleep_ms());
    }
    ports_.wake.disarm();
  }
}

int RanUp::sleep_ms() const noexcept {
  uint64_t due_us = open_.empty() ? next_second_us_ : std::min(next_second_us_, next_sweep_us_);
  if (!uplink_.waiting().empty()) {
    due_us = std::min(due_us, uplink_.may_send_at_us());
  }
  const auto now_us = static_cast<uint64_t>(ports_.clock.now_ns()) / 1000;
  // Rounded up: a wake-up before the time would find nothing to do.
  return due_us <= now_us ? 0 : static_cast<int>((due_us - now_us + 999) / 1000);
}

bool RanUp::run_once() noexcept {
  start_share();
  const uint64_t start_us = now_us_;
  apply_commands();
  take_statuses();
  take_uplink();
  take_downlink();
  run_timers();
  pump();
  send_uplink();
  ports_.events.notify();
  counters_.turn_us.record(static_cast<uint64_t>(ports_.clock.now_ns()) / 1000 - start_us);
  return has_work();
}

bool RanUp::has_work() const noexcept {
  return n3_has_more_ || (!uplink_.waiting().empty() && uplink_.may_send()) || !to_tick_.empty() ||
         (!to_pump_.empty() && ports_.dl_sdu.free_slots() != 0) || command_waits_ ||
         status_waits_ || ul_waits_ || ports_.up_cmd.size() != 0 || ports_.ul_sdu.size() != 0 ||
         ports_.rlc_status.size() != 0;
}

void RanUp::start_share() noexcept {
  const int64_t now_ns = ports_.clock.now_ns();
  now_us_ = static_cast<uint64_t>(now_ns) / 1000;
  share_end_ns_ = now_ns + kShareNs;
}

// --- From ran-slot -------------------------------------------------------------------------------

RanUp::Ue* RanUp::find_ue(UeKey key) noexcept {
  const auto index = static_cast<size_t>(key.index);
  return index < kMaxUe && ues_[index].key == key ? &ues_[index] : nullptr;
}

size_t RanUp::find_place(const BearerId& bearer) noexcept {
  const Ue* const ue = find_ue(bearer.ue);
  if (ue == nullptr || bearer.lcid < drb_lcid(1) || bearer.lcid > drb_lcid(kMaxDrbId)) {
    return kNoPlace;
  }
  return ue->places[static_cast<size_t>(bearer.lcid - drb_lcid(0))];
}

bool RanUp::is_gone(UeKey key) const noexcept {
  const auto index = static_cast<size_t>(key.index);
  if (index >= kMaxUe || ues_[index].key == kNoUe) {
    return false;
  }
  // Generations count modulo 2^16.
  const auto later = static_cast<uint16_t>(ues_[index].key.generation - key.generation);
  return static_cast<int16_t>(later) > 0;
}

size_t RanUp::accept(BearerId bearer, Direction direction, bool barrier) noexcept {
  const auto accepts = [&](size_t place) noexcept {
    return place != kNoPlace && drbs_[place].epochs().accepts(direction, barrier, bearer.epoch);
  };
  size_t place = find_place(bearer);
  if (accepts(place)) {
    return place;
  }
  // No command brings a UE back whose index a later one has got.
  if (is_gone(bearer.ue)) {
    return kNoPlace;
  }
  // The command that the message needs is in the ring if it is not old.
  const bool all_read = apply_commands();
  place = find_place(bearer);
  if (accepts(place)) {
    return place;
  }
  if (!all_read) {
    return kNotYet;
  }
  GSTACK_ASSERT((place == kNoPlace || !drbs_[place].epochs().is_ahead(direction, bearer.epoch)) &&
                "ran-slot is in an epoch that ran-cp has not told ran-up first");
  return kNoPlace;
}

void RanUp::take_statuses() noexcept {
  start_share();
  while (share_left() && (status_waits_ || ports_.rlc_status.try_pop(status_))) {
    const size_t place =
        accept(status_.bearer, Direction::Dl, status_.type == RlcStatus::Type::Barrier);
    status_waits_ = place == kNotYet;
    if (status_waits_) {
      return;
    }
    if (place == kNoPlace) {
      counters_.stale_status.add();
      continue;
    }
    drbs_[place].on_status(status_);
    to_pump_.add(place);
  }
}

void RanUp::take_uplink() noexcept {
  start_share();
  while (share_left() && !held_.full()) {
    if (!ul_waits_) {
      RlcRxSdu next{};
      if (!ports_.ul_sdu.try_pop(next)) {
        return;
      }
      ul_message_ = {
          .bearer = next.bearer, .sdu = BufferPtr::adopt(next.sdu), .barrier = next.barrier};
    }
    const size_t place = find_place(ul_message_.bearer);
    if (place != kNoPlace && (bursting_.contains(place) || held_.waiting().contains(place))) {
      // Every call for this DRB would deliver the next part of the run first, and the messages of
      // the others are behind this one.
      counters_.held.add();
      held_.push(place, std::move(ul_message_));
      ul_waits_ = false;
      continue;
    }
    ul_waits_ = !on_uplink(ul_message_);
    if (ul_waits_) {
      return;
    }
  }
}

bool RanUp::on_uplink(UlMessage& message) noexcept {
  const size_t place = accept(message.bearer, Direction::Ul, message.barrier);
  if (place == kNotYet) {
    return false;
  }
  if (place == kNoPlace) {
    message.sdu.reset();
    counters_.stale_ul.add();
    return true;
  }
  if (drbs_[place].on_uplink(
          {.bearer = message.bearer, .sdu = message.sdu.release(), .barrier = message.barrier}) >=
      kLongRun) {
    bursting_.add(place);
    to_tick_.add(place);
  }
  if (message.barrier) {  // the sender may have waited for the receiver (9.5)
    to_pump_.add(place);
  }
  return true;
}

// --- From N3 -------------------------------------------------------------------------------------

void RanUp::take_downlink() noexcept {
  start_share();
  do {
    const size_t count = ports_.n3.receive(received_);
    for (size_t i = 0; i < count; ++i) {
      on_downlink(received_[i]);
    }
    // With fewer, epoll knows whether there is more.
    n3_has_more_ = count == received_.size();
  } while (n3_has_more_ && share_left());
}

void RanUp::on_downlink(GtpRxItem& item) noexcept {
  const Ue* const ue = find_ue(item.ue);
  const DrbId drb =
      ue != nullptr ? ports_.sdap.map_dl(item.ue, item.session, item.qfi, item.sdu) : DrbId{0};
  if (drb == 0) {
    item.sdu.reset();
    counters_.no_drb.add();
    return;
  }
  const size_t place = ue->places[drb];
  GSTACK_ASSERT(place != kNoPlace);
  drbs_[place].on_downlink(std::move(item.sdu));
  to_pump_.add(place);
}

// --- Timers --------------------------------------------------------------------------------------

void RanUp::run_timers() noexcept {
  start_share();
  if (now_us_ >= next_sweep_us_) {
    next_sweep_us_ = now_us_ + kSweepUs;
    if (const size_t parts = open_.parts_in_use(); parts != 0) {
      sweep_part_ = (sweep_part_ + 1) % parts;
      to_tick_.add_part(open_, sweep_part_);
    }
  }
  if (now_us_ >= next_second_us_) {
    next_second_us_ = now_us_ + kSecondUs;
    every_second();
  }
  for (up::DrbSet left = to_tick_; !left.empty() && share_left();) {
    const size_t place = left.next(tick_turn_);
    tick_turn_ = place + 1;
    left.remove(place);
    if (to_tick_.contains(place)) {  // a command may have closed the DRB meanwhile
      tick_drb(place);
    }
  }
}

void RanUp::tick_drb(size_t place) noexcept {
  const size_t delivered = drbs_[place].tick();
  to_pump_.add(place);  // what PDCP has put off goes on without another reason
  if (delivered >= kLongRun) {
    bursting_.add(place);
    return;
  }
  bursting_.remove(place);
  while (held_.waiting().contains(place) && !bursting_.contains(place)) {
    if (!share_left()) {
      return;
    }
    if (!on_uplink(held_.front(place))) {
      return;
    }
    if (held_.waiting().contains(place)) {  // or a command has closed the DRB meanwhile
      held_.pop(place);
    }
  }
  if (!bursting_.contains(place)) {
    to_tick_.remove(place);
  }
}

void RanUp::every_second() noexcept {
  ports_.n3.tick(now_us_);
  for (const Ue& ue : ues_) {
    if (ue.key == kNoUe) {
      continue;
    }
    uint64_t last_data_us = ue.last_data_us;
    uint32_t active_drbs = 0;
    for_each_drb(ue, [&](const Drb& drb) {
      last_data_us = std::max(last_data_us, drb.last_data_us());
      active_drbs |= (drb.last_data_us() >= last_report_us_ ? 1U : 0U) << drb.identity().drb;
    });
    UpEvent event{};
    event.type = UpEvent::Type::Activity;
    event.ue = ue.key;
    event.activity = {.idle_ms = static_cast<uint32_t>((now_us_ - last_data_us) / 1000),
                      .active_drbs = active_drbs};
    ports_.events.offer(event);
    for (const Session& session : ue.sessions) {
      if (session.refused) {
        UpEvent refused{};
        refused.type = UpEvent::Type::GtpErrorIndication;
        refused.ue = ue.key;
        refused.session = session.id;
        ports_.events.offer(refused);
      }
    }
  }
  last_report_us_ = now_us_;
}

// --- To RLC and to N3 ----------------------------------------------------------------------------

void RanUp::pump() noexcept {
  start_share();
  while (!to_pump_.empty() && ports_.dl_sdu.free_slots() != 0 && share_left()) {
    const size_t place = to_pump_.next(pump_turn_);
    pump_turn_ = place + 1;
    Drb& drb = drbs_[place];
    uint32_t budget = kPumpBytes;
    up::RateLimit* limit = nullptr;
    if (drb.protects_integrity()) {
      limit = &ues_[static_cast<size_t>(drb.identity().ue.index)].integrity_dl;
      budget = std::min(budget, limit->available(now_us_));
    }
    const size_t written = drb.pump(budget);
    if (limit != nullptr) {
      limit->take(written);
    }
    if (written == 0 && !drb.work_left()) {
      // RLC has enough, or there is nothing, or it is too much for the limit: the next status, SDU
      // or tick brings the DRB back.
      to_pump_.remove(place);
    }
  }
}

void RanUp::send_uplink() noexcept {
  start_share();
  uplink_.refill(now_us_);
  while (!uplink_.waiting().empty() && uplink_.may_send()) {
    uplink_.send_batch();
    if (!share_left()) {
      break;
    }
  }
  finish_removals();
}

}  // namespace gstack::ran
