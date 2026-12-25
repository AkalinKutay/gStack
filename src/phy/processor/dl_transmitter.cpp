#include "phy/processor/dl_transmitter.h"

#include <limits>

namespace gstack::phy {
namespace {

bool is_slot_point(SlotPoint slot) noexcept {
  return slot.hsfn < kHyperFrames && slot.sfn < kFrames && slot.slot < kSlotsPerFrame;
}

}  // namespace

DlTransmitter::DlTransmitter(const L1Options& options, const L1Ports& ports,
                             DlIndications& indications)
    : realtime_(options.realtime),
      ports_(ports),
      indications_(indications),
      encoder_(options, indications),
      late_messages_(metrics::counter("sched_late")),
      late_starts_(metrics::counter("dl_start_late")),
      dropped_(metrics::counter("tx_slot_dropped")),
      duration_us_(metrics::histogram("stage_us", "l1_dl")),
      event_(trace::event("l1_dl")) {}

void DlTransmitter::configure(const CellContext& cell) noexcept {
  GSTACK_ASSERT(!is_on_);
  cell_ = &cell;
  encoder_.configure(cell);
}

void DlTransmitter::start() noexcept {
  GSTACK_ASSERT(cell_ != nullptr && !is_on_);
  is_on_ = true;
  without_message_ = 0;
  if (!realtime_) {
    next_ = next_dl(slot_count_near(due_, slot_on_air()) + 1);
    return;
  }
  // The first tick is that of the slot on air, if radio-rx is still to make it, or of the next one.
  // If neither brings a message, the cell begins without.
  awaits_first_ = true;
  earliest_ = slot_on_air() + cell_->config.dl_lead_slots + 1;
  next_ = next_dl(earliest_ + 1);
}

void DlTransmitter::stop() noexcept {
  is_on_ = false;
  while (message_.take(ports_.phy_dl)) {
  }
}

bool DlTransmitter::serve() noexcept {
  bool has_worked = false;
  for (;;) {
    if (message_.take(ports_.phy_dl)) {
      handle(message_);
      message_.release();
    } else if (is_on_ && is_overdue()) {
      send_without_message();
    } else {
      return has_worked;
    }
    has_worked = true;
  }
}

int64_t DlTransmitter::wake_ns() const noexcept {
  if (!is_on_) {
    return std::numeric_limits<int64_t>::max();
  }
  return ports_.clock.slot_start_ns(next_) - kCutoffNs - int64_t{1'000} * cell_->dl_budget_us;
}

void DlTransmitter::send_until(SlotPoint due) noexcept {
  due_ = due;
  static_cast<void>(serve());
}

int64_t DlTransmitter::slot_on_air() const noexcept {
  return slot_count_at(ports_.clock.sample_now(), cell_->slot_samples);
}

bool DlTransmitter::has_dl(int64_t slot) const noexcept {
  return cell_->symbols.dl[slot_point(slot).slot] != 0;
}

int64_t DlTransmitter::next_dl(int64_t slot) const noexcept {
  while (!has_dl(slot)) {
    ++slot;
  }
  return slot;
}

bool DlTransmitter::is_overdue() const noexcept {
  return realtime_ ? ports_.clock.now_ns() >= wake_ns() : next_ <= slot_count_near(due_, next_);
}

int64_t DlTransmitter::newest() const noexcept {
  // Tick k is for slot k + dl_lead_slots + 1. It may come up to N_TA,offset before slot k begins.
  return realtime_ ? slot_on_air() + 1 + cell_->config.dl_lead_slots + 1
                   : slot_count_near(due_, next_);
}

void DlTransmitter::handle(DlMessage& message) noexcept {
  const SlotPoint slot = message.request().dl_tti.slot;
  if (!is_on_) {
    indications_.error(slot, MessageId::DlTti, ErrorCode::InvalidState);
    return;
  }
  const int64_t count = is_slot_point(slot) ? slot_count_near(slot, next_) : next_;
  if (!is_slot_point(slot) || !has_dl(count) || count > newest()) {
    indications_.error(slot, MessageId::DlTti, ErrorCode::SfnOutOfSync);
    return;
  }
  if (awaits_first_ && count >= earliest_) {
    next_ = count;
  }
  if (count < next_) {
    // LateRequest has told already that the message was missing.
    if (!was_without_message(count)) {
      indications_.error(slot, MessageId::DlTti, ErrorCode::SfnOutOfSync);
    }
    return;
  }
  // The ring keeps the order: for the slots in between, no message will come any more.
  while (next_ < count) {
    send_without_message();
  }
  send(message);
}

bool DlTransmitter::was_without_message(int64_t slot) const noexcept {
  const int64_t age = next_ - 1 - slot;
  return age < 64 && (without_message_ >> age & 1) != 0;
}

void DlTransmitter::send(DlMessage& message) noexcept {
  transmit(&message);
  advance(true);
}

void DlTransmitter::send_without_message() noexcept {
  late_messages_.add();
  indications_.error(slot_point(next_), MessageId::DlTti, ErrorCode::LateRequest);
  transmit(nullptr);
  advance(false);
}

void DlTransmitter::advance(bool had_message) noexcept {
  awaits_first_ = false;
  const int64_t sent = next_;
  next_ = next_dl(next_ + 1);
  // A period has at most 20 slots. Those without DL symbols count as if they had a message.
  without_message_ = (without_message_ << 1 | (had_message ? 0U : 1U)) << (next_ - sent - 1);
}

void DlTransmitter::transmit(DlMessage* message) noexcept {
  const SlotPoint slot = slot_point(next_);
  const int64_t begin_ns = realtime_ ? ports_.clock.now_ns() : 0;
  if (realtime_ && begin_ns > ports_.clock.slot_start_ns(next_) - kLastStartNs) {
    late_starts_.add();  // radio-tx reports the slot; the next one must not suffer as well
    return;
  }
  const size_t length = cell_->slot_samples;
  const size_t places = ports_.tx_samples.size() / length;
  if (!has_room(static_cast<int64_t>(places))) {
    dropped_.add();
    return;
  }
  const trace::Scope scope(event_, slot_index(slot));
  const size_t place = slot_index(slot) % places;
  const uint16_t active =
      encoder_.encode(slot, message, ports_.tx_samples.subspan(place * length, length));
  GSTACK_ASSERT(ports_.tx_slot.try_push({.slot = slot,
                                         .time = slot_start_sample(next_, cell_->slot_samples),
                                         .tx_active_mask = active}));
  written_[n_written_++ % kTxSlots] = next_;
  ports_.radio_tx.notify();
  if (realtime_) {
    duration_us_.record(static_cast<uint64_t>(ports_.clock.now_ns() - begin_ns) / 1'000);
  }
}

// radio-tx keeps a slot in the ring until its samples are sent. So the acquire in free_slots()
// orders the new samples behind its last look at those of all slots that have left the ring. One
// with the same place may still be there if radio-tx stands still and L1 has left out most of the
// slots since: the ring is not full then.
bool DlTransmitter::has_room(int64_t places) const noexcept {
  const size_t waiting = kTxSlots - ports_.tx_slot.free_slots();
  if (waiting == kTxSlots || waiting > n_written_) {  // or some are of an L1 before this one
    return false;
  }
  for (size_t i = 1; i <= waiting; ++i) {
    if ((next_ - written_[(n_written_ - i) % kTxSlots]) % places == 0) {
      return false;
    }
  }
  return true;
}

}  // namespace gstack::phy
