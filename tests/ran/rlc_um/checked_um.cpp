#include "tests/ran/rlc_um/checked_um.h"

#include <cstdio>
#include <utility>

#include "common/rt/guard.h"
#include "common/time/slot_point.h"
#include "common/types.h"

namespace gstack::ran {

CheckedUm::CheckedUm(const RlcConfig& config, IRlcSink& sink)
    : config_(config), sink_(sink), model_(std::in_place, config.sn_bits, config.t_reassembly_ms) {}

void CheckedUm::attach(IRlcEntity* entity) {
  entity_ = dynamic_cast<rlc::UmEntity*>(entity);
  GSTACK_ASSERT(entity_ != nullptr && "not a UM entity");
}

void CheckedUm::require(bool holds, const char* what) const {
  if (!holds) {
    std::fprintf(stderr, "CheckedUm, check %llu: %s\n", static_cast<unsigned long long>(checks_),
                 what);
    GSTACK_ASSERT(false && "the entity and TS 38.322 disagree");
  }
}

int64_t CheckedUm::now(SlotPoint slot) {
  slot_count_ += last_slot_ ? slot_distance(slot, *last_slot_) : 0;
  last_slot_ = slot;
  return slot_count_;
}

uint32_t CheckedUm::fill() const {
  uint32_t bytes = 0;
  for (const TxSdu& sdu : waiting_) {
    bytes += sdu.bytes_left;
  }
  return bytes;
}

void CheckedUm::compare(const char* after) {
  ++checks_;
  const UmAuditor::State expected = model_->state();
  const rlc::UmRxState rx = entity_->rx_state();
  const bool same = entity_->tx_next() == expected.tx_next &&
                    rx.rx_next_reassembly == expected.rx_next_reassembly &&
                    rx.rx_next_highest == expected.rx_next_highest &&
                    rx.reassembly_running == expected.reassembly_running &&
                    (!rx.reassembly_running || rx.rx_timer_trigger == expected.rx_timer_trigger);
  if (!same) {
    std::fprintf(stderr,
                 "after %s, entity | standard: TX_Next %u | %u, RX_Next_Reassembly %u | %u, "
                 "RX_Next_Highest %u | %u, RX_Timer_Trigger %u | %u, t-Reassembly %d | %d\n",
                 after, entity_->tx_next(), expected.tx_next, rx.rx_next_reassembly,
                 expected.rx_next_reassembly, rx.rx_next_highest, expected.rx_next_highest,
                 rx.rx_timer_trigger, expected.rx_timer_trigger, rx.reassembly_running ? 1 : 0,
                 expected.reassembly_running ? 1 : 0);
  }
  require(same, "the state variables of 7.1");
}

// --- DL -----------------------------------------------------------------------------------------

uint32_t CheckedUm::pending_bytes(SlotPoint slot) const noexcept {
  const rt::RtExemption exempt;
  const uint32_t bytes = [&] {
    const rt::RtScope scope;
    return entity_->pending_bytes(slot);
  }();
  // Every SDU in one more PDU; only behind a segment there is an SN and an SO.
  uint32_t expected = 0;
  for (const TxSdu& sdu : waiting_) {
    expected += sdu.bytes_left + (!sdu.begun ? 1U : config_.sn_bits == 6 ? 3U : 4U);
  }
  require(bytes == expected, "pending_bytes");
  return bytes;
}

std::optional<uint32_t> CheckedUm::head_arrival_us() const noexcept {
  const auto arrival = entity_->head_arrival_us();
  require(waiting_.empty() ? !arrival : arrival == waiting_.front().arrival_us, "head_arrival_us");
  return arrival;
}

void CheckedUm::push_sdu(const RlcSdu& sdu) noexcept {
  const rt::RtExemption exempt;
  const uint8_t* const data = sdu.sdu.block->data() + sdu.sdu.offset;
  model_->push({data, data + sdu.sdu.len});
  waiting_.push_back({.pdcp_sn = sdu.pdcp_sn,
                      .arrival_us = sdu.arrival_us,
                      .bytes_left = sdu.sdu.len,
                      .begun = false});
  pushed_since_report_ = true;
  {
    const rt::RtScope scope;
    entity_->push_sdu(sdu);
  }
  compare("push_sdu");
}

size_t CheckedUm::pull_pdu(std::span<uint8_t> out, SlotPoint slot) noexcept {
  const rt::RtExemption exempt;
  const size_t size = [&] {
    const rt::RtScope scope;
    return entity_->pull_pdu(out, slot);
  }();
  require(size <= out.size(), "the PDU is larger than its room");
  if (size == 0) {
    // A header and one byte; the shortest SDU goes with a header of one.
    const uint32_t least = waiting_.empty()                   ? 0
                           : waiting_.front().begun           ? (config_.sn_bits == 6 ? 4 : 5)
                           : config_.sn_bits == 6             ? 2
                           : waiting_.front().bytes_left == 1 ? 2
                                                              : 3;
    require(waiting_.empty() || out.size() < least, "a transmission opportunity was not used");
  } else {
    TxSdu& sdu = waiting_.front();
    const size_t left_before = sdu.bytes_left;
    const bool last = model_->check_sent(out.first(size), out.size());
    // check_sent() has seen that the header fits the kind of segment.
    const size_t header =
        last && !sdu.begun ? 1 : (config_.sn_bits == 6 ? 1U : 2U) + (sdu.begun ? 2U : 0U);
    require(size > header && size - header <= left_before, "bytes of the SDU");
    sdu.bytes_left -= static_cast<uint32_t>(size - header);
    sdu.begun = true;
    require(last == (sdu.bytes_left == 0), "the last byte");
    if (last) {
      last_done_ = std::exchange(discarded_, std::nullopt).value_or(sdu.pdcp_sn);
      done_unreported_ = true;
      waiting_.pop_front();
    }
  }
  compare("pull_pdu");
  return size;
}

uint32_t CheckedUm::discard_expired(uint32_t now_us) noexcept {
  const rt::RtExemption exempt;
  // ran-protocols.md 3.4: older than the discardTimer, and nothing of it was sent
  const auto first = waiting_.begin() + (!waiting_.empty() && waiting_.front().begun ? 1 : 0);
  auto behind = first;
  while (config_.discard_ms != kInf16 && behind != waiting_.end() &&
         int64_t{static_cast<int32_t>(now_us - behind->arrival_us)} >
             int64_t{config_.discard_ms} * 1000) {
    ++behind;
  }
  const auto expected = static_cast<uint32_t>(behind - first);
  if (expected != 0) {
    const uint32_t sn = (behind - 1)->pdcp_sn;
    if (first == waiting_.begin()) {
      last_done_ = sn;
      done_unreported_ = true;
    } else {
      discarded_ = sn;
    }
    model_->discard(expected);
    waiting_.erase(first, behind);
  }
  refused_ = false;
  const uint32_t n = [&] {
    const rt::RtScope scope;
    return entity_->discard_expired(now_us);
  }();
  require(n == expected, "the number of SDUs that are too old");
  require(n == 0 || refused_ || !done_unreported_, "discarded SDUs are reported as delivered");
  compare("discard_expired");
  return n;
}

bool CheckedUm::on_status(const RlcStatus& status) noexcept {
  const rt::RtExemption exempt;
  if (status.type == RlcStatus::Type::TxFill) {
    require(status.value == fill(), "TxFill");
  } else {
    require(
        status.type == RlcStatus::Type::Delivered && done_unreported_ && last_done_ == status.value,
        "the end of the unbroken run of SDUs that were sent or discarded");
  }
  if (!sink_.on_status(status)) {
    refused_ = true;
    return false;
  }
  if (status.type == RlcStatus::Type::TxFill) {
    reported_fill_ = status.value;
    pushed_since_report_ = false;
  } else {
    done_unreported_ = false;
  }
  return true;
}

// --- UL -----------------------------------------------------------------------------------------

void CheckedUm::on_pdu(const BufferView& pdu, SlotPoint slot) noexcept {
  const rt::RtExemption exempt;
  const std::vector<uint8_t> bytes(pdu.bytes().begin(), pdu.bytes().end());
  sdu_.reset();
  {
    const rt::RtScope scope;
    entity_->on_pdu(pdu, slot);
  }
  require(sdu_ == model_->receive(bytes, now(slot)), "5.2.2.2: the SDU that is delivered now");
  compare("on_pdu");
}

bool CheckedUm::on_sdu(const RlcRxSdu& sdu) noexcept {
  const rt::RtExemption exempt;
  require(!sdu_, "two SDUs from one PDU");
  const uint8_t* const data = sdu.sdu.block->data() + sdu.sdu.offset;
  sdu_.emplace(data, data + sdu.sdu.len);
  return sink_.on_sdu(sdu);
}

// --- Both ---------------------------------------------------------------------------------------

void CheckedUm::tick(SlotPoint slot) noexcept {
  const rt::RtExemption exempt;
  model_->tick(now(slot));
  refused_ = false;
  {
    const rt::RtScope scope;
    entity_->tick(slot);
  }
  require(refused_ || !done_unreported_, "Delivered is reported in the next tick");
  require(refused_ || (!pushed_since_report_ && reported_fill_ == fill()),
          "TxFill is reported in the next tick");
  compare("tick");
}

void CheckedUm::reconfigure(const RlcConfig& config) noexcept {
  config_ = config;
  model_->set_t_reassembly(config.t_reassembly_ms);
  {
    const rt::RtScope scope;
    entity_->reconfigure(config);
  }
  compare("reconfigure");
}

// 5.1.2
void CheckedUm::reestablish(uint16_t epoch) noexcept {
  const rt::RtExemption exempt;
  refused_ = false;
  {
    const rt::RtScope scope;
    entity_->reestablish(epoch);
  }
  require(refused_ || !done_unreported_, "Delivered is reported before the end of the epoch");
  model_.emplace(config_.sn_bits, config_.t_reassembly_ms);
  waiting_.clear();
  last_done_.reset();
  discarded_.reset();
  done_unreported_ = pushed_since_report_ = false;
  reported_fill_ = 0;
  compare("reestablish");
}

void CheckedUm::on_max_retx(const BearerId&) noexcept {
  require(false, "UM has no retransmission");
}

}  // namespace gstack::ran
