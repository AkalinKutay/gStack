#include "tests/ran/rlc/um_auditor.h"

#include <algorithm>
#include <utility>

#include "common/types.h"

namespace gstack::ran {

UmAuditor::UmAuditor(uint8_t sn_bits, uint16_t t_reassembly_ms)
    : sn_bits_(sn_bits), modulus_(1U << sn_bits), t_reassembly_ms_(t_reassembly_ms) {
  GSTACK_ASSERT(sn_bits == 6 || sn_bits == 12);
}

UmAuditor::State UmAuditor::state() const {
  return {.tx_next = tx_next_,
          .rx_next_reassembly = rx_next_reassembly_,
          .rx_timer_trigger = rx_timer_trigger_,
          .rx_next_highest = rx_next_highest_,
          .reassembly_running = t_reassembly_.has_value()};
}

UmAuditor::Sn UmAuditor::mod(int64_t value) const {
  const int64_t m = modulus_;
  return static_cast<Sn>(((value % m) + m) % m);
}

// 6.2.2.3
std::optional<UmAuditor::Umd> UmAuditor::parse(std::span<const uint8_t> pdu) const {
  if (pdu.empty()) {
    return std::nullopt;
  }
  Umd umd{.si = uint32_t{pdu[0]} >> 6, .sn = std::nullopt, .so = 0, .data = {}};
  size_t header = 1;
  if (umd.si != 0b00) {
    if (sn_bits_ == 6) {
      umd.sn = pdu[0] & 0x3FU;
    } else {
      if (pdu.size() < 2) {
        return std::nullopt;
      }
      umd.sn = (pdu[0] & 0x0FU) << 8 | pdu[1];
      header = 2;
    }
  }
  if (umd.si == 0b10 || umd.si == 0b11) {
    if (pdu.size() < header + 2) {
      return std::nullopt;
    }
    umd.so = static_cast<uint32_t>(pdu[header] << 8 | pdu[header + 1]);
    header += 2;
    if (umd.so == 0) {
      return std::nullopt;
    }
  }
  if (pdu.size() <= header || umd.so + (pdu.size() - header) > 65535) {
    return std::nullopt;
  }
  umd.data = pdu.subspan(header);
  return umd;
}

// 5.2.2.1.1
bool UmAuditor::check_sent(std::span<const uint8_t> pdu, size_t room) {
  const std::optional<Umd> umd = parse(pdu);
  GSTACK_ASSERT(umd && !waiting_.empty() && pdu.size() <= room);
  const Bytes& sdu = waiting_.front();
  const bool first = sent_ == 0;
  const bool last = sent_ + umd->data.size() == sdu.size();
  GSTACK_ASSERT(sent_ + umd->data.size() <= sdu.size());
  GSTACK_ASSERT(std::equal(umd->data.begin(), umd->data.end(),
                           sdu.begin() + static_cast<std::ptrdiff_t>(sent_)));
  GSTACK_ASSERT(umd->si == (first ? (last ? 0b00U : 0b01U) : (last ? 0b10U : 0b11U)));
  GSTACK_ASSERT(umd->so == sent_ && "SO");
  GSTACK_ASSERT((umd->si == 0b00 || umd->sn == tx_next_) && "TX_Next");
  const size_t header_of_rest = first ? 1U : (sn_bits_ == 6 ? 3U : 4U);
  GSTACK_ASSERT((last || room < header_of_rest + sdu.size() - sent_) && "a segment without need");
  GSTACK_ASSERT((last || pdu.size() == room) && "room is left behind a segment");
  sent_ += umd->data.size();
  if (last) {
    if (umd->si != 0b00) {
      tx_next_ = mod(int64_t{tx_next_} + 1);
    }
    waiting_.pop_front();
    sent_ = 0;
  }
  return last;
}

void UmAuditor::discard(size_t n) {
  const auto first = waiting_.begin() + (sent_ != 0 ? 1 : 0);
  GSTACK_ASSERT(n <= static_cast<size_t>(waiting_.end() - first));
  waiting_.erase(first, first + static_cast<std::ptrdiff_t>(n));
}

UmAuditor::Sn UmAuditor::first_not_delivered(Sn sn) const {
  while (delivered_.contains(sn)) {
    sn = mod(int64_t{sn} + 1);
  }
  return sn;
}

bool UmAuditor::missing_before_last_received(Sn sn) const {
  const auto it = buffer_.find(sn);
  return it != buffer_.end() && std::find(it->second.received.begin(), it->second.received.end(),
                                          false) != it->second.received.end();
}

// "RX_Next_Highest > RX_Next_Reassembly + 1; or RX_Next_Highest = RX_Next_Reassembly + 1 and there
// is at least one missing byte segment ..."
bool UmAuditor::something_is_missing() const {
  const uint32_t ahead = mod(int64_t{rx_next_highest_} - rx_next_reassembly_);
  return ahead > 1 || (ahead == 1 && missing_before_last_received(rx_next_reassembly_));
}

void UmAuditor::give_up_before(Sn sn) {
  rx_next_reassembly_ = first_not_delivered(sn);
  std::erase_if(buffer_, [this](const auto& entry) {
    return position(entry.first) < position(rx_next_reassembly_);
  });
}

// false: the buffer is as before. The limits are not in the standard: such a segment counts as
// lost.
bool UmAuditor::place(Sn x, const Umd& umd) {
  const size_t end = umd.so + umd.data.size();
  const bool last = umd.si == 0b10;
  if (!buffer_.contains(x) && buffer_.size() == kMaxSdusInParts) {
    // The oldest SDU makes room for one behind it.
    const Sn oldest =
        std::min_element(buffer_.begin(), buffer_.end(), [&](const auto& a, const auto& b) {
          return position(a.first) < position(b.first);
        })->first;
    if (position(x) < position(oldest)) {
      return false;
    }
    give_up_before(mod(int64_t{oldest} + 1));
  }
  if (end > kMaxSduBytes) {
    return false;
  }
  Segments sdu = buffer_.contains(x) ? buffer_[x] : Segments{};
  if ((last && (sdu.received.size() > end || (sdu.size && *sdu.size != end))) ||
      (!last && sdu.size && end >= *sdu.size)) {
    return false;  // 5.6.1: no SDU has two lengths
  }
  if (end <= sdu.received.size() &&
      std::all_of(sdu.received.begin() + umd.so,
                  sdu.received.begin() + static_cast<std::ptrdiff_t>(end),
                  [](bool byte) { return byte; })) {
    return false;  // nothing new
  }
  if (sdu.received.size() < end) {
    sdu.received.resize(end, false);
    sdu.bytes.resize(end);
  }
  std::fill_n(sdu.received.begin() + umd.so, umd.data.size(), true);
  std::copy(umd.data.begin(), umd.data.end(), sdu.bytes.begin() + umd.so);
  size_t ranges = 0;
  for (size_t i = 0; i < sdu.received.size(); ++i) {
    ranges += sdu.received[i] && (i == 0 || !sdu.received[i - 1]) ? 1U : 0U;
  }
  if (ranges > kMaxRanges) {
    return false;
  }
  if (last) {
    sdu.size = end;
  }
  buffer_[x] = std::move(sdu);
  return true;
}

std::optional<UmAuditor::Bytes> UmAuditor::receive(std::span<const uint8_t> pdu, int64_t slot) {
  const std::optional<Umd> umd = parse(pdu);
  if (!umd) {
    return std::nullopt;
  }
  // 5.2.2.2.2
  if (!umd->sn) {
    return Bytes(umd->data.begin(), umd->data.end());
  }
  const Sn x = *umd->sn;
  if (in_window(x) && position(x) < position(rx_next_reassembly_)) {
    return std::nullopt;
  }
  if (in_window(x) && delivered_.contains(x)) {
    return std::nullopt;  // the standard does not say so, but nobody wants the SDU again
  }

  // 5.2.2.2.3
  std::optional<Bytes> complete;
  if (place(x, *umd)) {
    const Segments& sdu = buffer_.at(x);
    if (sdu.size &&
        std::find(sdu.received.begin(), sdu.received.end(), false) == sdu.received.end()) {
      complete = sdu.bytes;
      buffer_.erase(x);
      delivered_.insert(x);
      if (x == rx_next_reassembly_) {
        rx_next_reassembly_ = first_not_delivered(x);
      }
    } else if (!in_window(x)) {
      rx_next_highest_ = mod(int64_t{x} + 1);
      std::erase_if(buffer_, [this](const auto& entry) { return !in_window(entry.first); });
      std::erase_if(delivered_, [this](Sn sn) { return !in_window(sn); });
      if (!in_window(rx_next_reassembly_)) {
        rx_next_reassembly_ = first_not_delivered(mod(int64_t{rx_next_highest_} - modulus_ / 2));
      }
    }
  }
  if (t_reassembly_ && (position(rx_timer_trigger_) <= position(rx_next_reassembly_) ||
                        (!in_window(rx_timer_trigger_) && rx_timer_trigger_ != rx_next_highest_) ||
                        (rx_next_highest_ == mod(int64_t{rx_next_reassembly_} + 1) &&
                         !missing_before_last_received(rx_next_reassembly_)))) {
    t_reassembly_.reset();
  }
  if (!t_reassembly_ && something_is_missing()) {
    t_reassembly_ = slot + int64_t{t_reassembly_ms_} * 2;
    rx_timer_trigger_ = rx_next_highest_;
  }
  return complete;
}

// 5.2.2.2.4
void UmAuditor::tick(int64_t slot) {
  if (!t_reassembly_ || *t_reassembly_ > slot) {
    return;
  }
  t_reassembly_.reset();
  give_up_before(rx_timer_trigger_);
  if (something_is_missing()) {
    t_reassembly_ = slot + int64_t{t_reassembly_ms_} * 2;
    rx_timer_trigger_ = rx_next_highest_;
  }
}

}  // namespace gstack::ran
