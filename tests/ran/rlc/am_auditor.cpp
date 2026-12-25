#include "tests/ran/rlc/am_auditor.h"

#include <algorithm>
#include <cstdio>
#include <sstream>
#include <string>
#include <utility>

#include "common/rt/guard.h"
#include "common/types.h"

namespace gstack::ran {

AmAuditor::AmAuditor(const RlcConfig& config, uint32_t tx_window, uint32_t max_sdu_bytes,
                     IRlcSink& sink)
    : config_(config),
      modulus_(1U << config.sn_bits),
      tx_window_(tx_window == 0 ? modulus_ / 2 : std::min(tx_window, modulus_ / 2)),
      max_sdu_bytes_(max_sdu_bytes),
      sink_(sink) {}

void AmAuditor::attach(IRlcEntity* entity) {
  entity_ = dynamic_cast<rlc::AmEntity*>(entity);
  require(entity_ != nullptr, "an AM entity");
  compare("attach");
}

void AmAuditor::require(bool holds, const char* what) const {
  if (!holds) {
    std::fprintf(stderr, "AmAuditor, check %llu: %s\n", static_cast<unsigned long long>(checks_),
                 what);
    GSTACK_ASSERT(false && "the entity and TS 38.322 disagree");
  }
}

AmAuditor::Sn AmAuditor::mod(int64_t value) const {
  const int64_t m = modulus_;
  return static_cast<Sn>(((value % m) + m) % m);
}

// Slots without the wrap of SlotPoint.
int64_t AmAuditor::now(SlotPoint slot) {
  if (last_slot_) {
    slot_count_ += slot_distance(slot, *last_slot_);
  }
  last_slot_ = slot;
  return slot_count_;
}

// --- 6.2.2 --------------------------------------------------------------------------------------

namespace {

// Reads bit fields in the order of the figures of 6.2.2.
class Bits {
 public:
  explicit Bits(std::span<const uint8_t> bytes) : bytes_(bytes) {}
  uint32_t take(unsigned n) {
    uint32_t value = 0;
    for (; n > 0; --n, ++at_) {
      if (at_ / 8 >= bytes_.size()) {
        overrun_ = true;
        return 0;
      }
      value = value << 1 | (uint32_t{bytes_[at_ / 8]} >> (7 - at_ % 8) & 1U);
    }
    return value;
  }
  bool overrun() const { return overrun_; }
  size_t bytes_read() const { return at_ / 8; }

 private:
  std::span<const uint8_t> bytes_;
  size_t at_ = 0;
  bool overrun_ = false;
};

}  // namespace

std::optional<AmAuditor::Amd> AmAuditor::parse_amd(std::span<const uint8_t> pdu) const {
  Bits bits(pdu);
  if (bits.take(1) != 1) {
    return std::nullopt;
  }
  Amd amd{};
  amd.p = bits.take(1) == 1;
  amd.si = bits.take(2);
  if (config_.sn_bits == 18) {
    bits.take(2);  // R
  }
  amd.sn = bits.take(config_.sn_bits);
  const bool has_so = amd.si == 0b10 || amd.si == 0b11;
  amd.so = has_so ? bits.take(16) : 0;
  if (bits.overrun() || bits.bytes_read() >= pdu.size() || (has_so && amd.so == 0)) {
    return std::nullopt;
  }
  amd.data = pdu.subspan(bits.bytes_read());
  if (amd.so + amd.data.size() > 65535) {
    return std::nullopt;
  }
  return amd;
}

std::optional<AmAuditor::Status> AmAuditor::parse_status(std::span<const uint8_t> pdu) const {
  Bits bits(pdu);
  if (bits.take(1) != 0 || bits.take(3) != 0) {
    return std::nullopt;
  }
  const bool long_sn = config_.sn_bits == 18;
  Status status;
  status.ack_sn = bits.take(config_.sn_bits);
  bool e1 = bits.take(1) == 1;
  bits.take(long_sn ? 1 : 7);
  while (e1 && !bits.overrun()) {
    StatusSet set{};
    set.nack_sn = bits.take(config_.sn_bits);
    e1 = bits.take(1) == 1;
    const bool e2 = bits.take(1) == 1;
    const bool e3 = bits.take(1) == 1;
    bits.take(long_sn ? 3 : 1);
    if (e2) {
      set.so_start = bits.take(16);
      set.so_end = bits.take(16);
    }
    if (e3) {
      set.range = bits.take(8);
    }
    status.sets.push_back(set);
  }
  if (bits.overrun()) {
    return std::nullopt;
  }
  return status;
}

// --- Transmitting side --------------------------------------------------------------------------

// "excluding transmitted RLC SDUs or RLC SDU segments awaiting acknowledgements". Only the SDU with
// SN = TX_Next can be submitted in part.
bool AmAuditor::transmission_buffer_empty() const {
  return waiting_.empty() && !tx_.contains(tx_next_);
}

bool AmAuditor::retransmission_buffer_empty() const { return n_pending_ == 0; }

void AmAuditor::set_pending(TxSdu& sdu, uint32_t from, uint32_t to, bool pending) {
  for (uint32_t i = from; i < to; ++i) {
    if (sdu.pending[i] != pending) {
      sdu.pending[i] = pending;
      sdu.n_pending += pending ? 1U : ~size_t{0};
      n_pending_ += pending ? 1U : ~size_t{0};
    }
  }
}

bool AmAuditor::no_new_sdu_can_be_transmitted() const {
  return tx_offset(tx_next_) >= tx_window_ && !tx_.contains(tx_next_);
}

std::optional<AmAuditor::Sn> AmAuditor::highest_submitted() const {
  if (tx_.contains(tx_next_)) {
    return tx_next_;
  }
  return tx_next_ == tx_next_ack_ ? std::nullopt : std::optional{mod(int64_t{tx_next_} - 1)};
}

// 5.3.2; bytes [from, to)
void AmAuditor::consider_for_retransmission(Sn sn, uint32_t from, uint32_t to,
                                            std::set<Sn>& incremented) {
  TxSdu& sdu = tx_.at(sn);
  const auto submitted = static_cast<uint32_t>(
      std::find(sdu.submitted.begin(), sdu.submitted.end(), false) - sdu.submitted.begin());
  to = std::min(to, submitted);
  if (from >= to) {
    return;  // the peer misses what has not been sent yet
  }
  const size_t before = sdu.n_pending;
  set_pending(sdu, from, to, true);
  const bool pending_already = sdu.n_pending == before;
  if (!sdu.retx_count) {
    sdu.retx_count = 0;
    incremented.insert(sn);
  } else if (!pending_already && !incremented.contains(sn)) {
    ++*sdu.retx_count;
    incremented.insert(sn);
    max_retx_expected_ = max_retx_expected_ || *sdu.retx_count >= config_.max_retx_threshold;
  }
}

void AmAuditor::check_amd_out(const Amd& pdu, size_t room, int64_t slot) {
  const bool retransmission = !retransmission_buffer_empty();
  const auto len = static_cast<uint32_t>(pdu.data.size());
  if (!retransmission && !tx_.contains(tx_next_)) {
    require(!waiting_.empty(), "a PDU, but no data");
    require(tx_offset(tx_next_) < tx_window_, "5.2.3.1.1: SN outside of the transmitting window");
    tx_[tx_next_] = std::move(waiting_.front());
    waiting_.pop_front();
  }
  require(tx_.contains(pdu.sn), "the SN of a PDU");
  TxSdu& sdu = tx_.at(pdu.sn);
  require(pdu.so + len <= sdu.bytes.size(), "data beyond the SDU");
  require(std::equal(pdu.data.begin(), pdu.data.end(), sdu.bytes.begin() + pdu.so), "content");
  const bool first = pdu.so == 0;
  const bool last = pdu.so + len == sdu.bytes.size();
  require(pdu.si == (first ? (last ? 0b00U : 0b01U) : (last ? 0b10U : 0b11U)), "6.2.3.4: SI");
  // A segment only because more does not fit, and then nothing is left over.
  const size_t header = (config_.sn_bits == 18 ? 3U : 2U) + (first ? 0U : 2U);

  if (retransmission) {
    // 5.2.3.1.1: before new data. The order among them is ours: ascending.
    const auto lowest = std::min_element(tx_.begin(), tx_.end(), [&](const auto& a, const auto& b) {
      const auto key = [&](const auto& entry) {
        return std::pair{entry.second.n_pending == 0, tx_offset(entry.first)};
      };
      return key(a) < key(b);
    });
    require(lowest->first == pdu.sn, "not the lowest SN that is pending for retransmission");
    const auto from = std::find(sdu.pending.begin(), sdu.pending.end(), true);
    require(from - sdu.pending.begin() == static_cast<std::ptrdiff_t>(pdu.so),
            "not the first byte that is pending");
    const auto to = std::find(from, sdu.pending.end(), false);
    require(static_cast<size_t>(to - from) == len ||
                (to - from > static_cast<std::ptrdiff_t>(len) && header + len == room),
            "the length of a retransmission");
    set_pending(sdu, pdu.so, pdu.so + len, false);
    retransmitted_bytes_ += len;
  } else {
    require(pdu.sn == tx_next_, "new data has SN = TX_Next");
    const auto from = std::find(sdu.submitted.begin(), sdu.submitted.end(), false);
    require(from - sdu.submitted.begin() == static_cast<std::ptrdiff_t>(pdu.so), "SO of new data");
    require(last || header + len == room, "the length of a segment");
    std::fill_n(from, len, true);
    if (last) {
      tx_next_ = mod(int64_t{tx_next_} + 1);  // 7.1 b)
    }
  }

  // 5.3.3.2
  bool poll = false;
  if (!retransmission) {
    ++pdu_without_poll_;
    byte_without_poll_ += len;
    poll = (config_.poll_pdu != kInf16 && pdu_without_poll_ >= config_.poll_pdu) ||
           (config_.poll_byte != kInf32 && byte_without_poll_ >= config_.poll_byte);
  }
  poll = poll || (transmission_buffer_empty() && retransmission_buffer_empty()) ||
         no_new_sdu_can_be_transmitted() || poll_after_expiry_;
  require(pdu.p == poll, poll ? "5.3.3.2: the poll is missing" : "5.3.3.2: a poll without reason");
  if (poll) {
    pdu_without_poll_ = byte_without_poll_ = 0;
    poll_after_expiry_ = false;
    poll_sn_ = *highest_submitted();
    t_poll_retransmit_.start(slot, config_.t_poll_retransmit_ms);
  }
}

bool AmAuditor::status_is_valid(const Status& status) const {
  const auto highest = highest_submitted();
  const uint32_t n_submitted = highest ? tx_offset(*highest) + 1 : 0;
  if (tx_offset(status.ack_sn) > n_submitted) {
    return false;  // older than one that came before it, or it acknowledges what was never sent
  }
  // 5.3.4: "in increasing SN order of RLC SDUs and increasing byte segment order"
  const auto position = [&](Sn sn) {
    const auto offset = static_cast<int64_t>(tx_offset(sn));
    return offset < modulus_ / 2 ? offset : offset - modulus_;
  };
  std::optional<std::pair<int64_t, uint32_t>> before;
  for (const StatusSet& set : status.sets) {
    if (set.range == 0U) {
      return false;
    }
    const uint32_t range = set.range.value_or(1);
    const int64_t first = position(set.nack_sn);
    const int64_t last = first + range - 1;
    const std::pair<int64_t, uint32_t> start{first, set.so_start.value_or(0)};
    if (before && start <= *before) {
      return false;
    }
    if (set.so_start) {
      const auto size = [&](int64_t offset) -> uint32_t {
        const Sn sn = mod(tx_next_ack_ + offset);
        return offset >= 0 && tx_.contains(sn) ? static_cast<uint32_t>(tx_.at(sn).bytes.size())
                                               : 65535;
      };
      if (*set.so_start >= size(first) || (*set.so_end != 65535 && *set.so_end >= size(last)) ||
          (range == 1 && *set.so_start > *set.so_end)) {
        return false;
      }
    }
    before = {last, set.so_end.value_or(65535)};
  }
  return true;
}

void AmAuditor::receive_status(const Status& status) {
  if (!status_is_valid(status)) {
    return;
  }
  const std::optional<Sn> highest = highest_submitted();
  if (!highest) {
    return;
  }
  const uint32_t n_submitted = tx_offset(*highest) + 1;
  bool about_poll_sn = tx_offset(poll_sn_) < tx_offset(status.ack_sn);
  std::set<Sn> nacked, incremented;
  for (const StatusSet& set : status.sets) {
    const uint32_t range = set.range.value_or(1);
    for (uint32_t i = 0; i < range; ++i) {
      const Sn sn = mod(int64_t{set.nack_sn} + i);
      about_poll_sn = about_poll_sn || (sn == poll_sn_ && tx_offset(sn) < n_submitted);
      if (tx_offset(sn) >= n_submitted) {
        continue;  // 5.3.2: outside of TX_Next_Ack <= SN <= highest SN submitted
      }
      nacked.insert(sn);
      if (tx_.at(sn).acked) {
        continue;
      }
      const uint32_t from = i == 0 ? set.so_start.value_or(0) : 0;
      const uint32_t so_end = i + 1 == range ? set.so_end.value_or(65535) : 65535;
      consider_for_retransmission(sn, from, so_end == 65535 ? 65535 : so_end + 1, incremented);
    }
  }
  // 6.2.3.10
  for (Sn sn = tx_next_ack_; sn != status.ack_sn; sn = mod(int64_t{sn} + 1)) {
    TxSdu& sdu = tx_.at(sn);
    if (!nacked.contains(sn) && sdu.submitted.back()) {
      sdu.acked = true;
      set_pending(sdu, 0, static_cast<uint32_t>(sdu.bytes.size()), false);
    }
  }
  // 5.3.3.3
  if (about_poll_sn) {
    t_poll_retransmit_.expiry.reset();
  }
  // 5.2.3.1.1
  while (tx_next_ack_ != tx_next_ && tx_.at(tx_next_ack_).acked) {
    delivered_ = tx_.at(tx_next_ack_).pdcp_sn;
    tx_.erase(tx_next_ack_);
    tx_next_ack_ = mod(int64_t{tx_next_ack_} + 1);
  }
}

bool AmAuditor::all_delivered() const noexcept {
  return tx_.empty() && waiting_.empty() && !delivered_;
}

// --- Receiving side -----------------------------------------------------------------------------

bool AmAuditor::is_complete(Sn sn) const {
  const auto it = rx_.find(sn);
  return it != rx_.end() && it->second.complete;
}

// "there is at least one missing byte segment of the RLC SDU associated with SN before the last
// byte of all received segments of this RLC SDU"
bool AmAuditor::missing_before_last_received(Sn sn) const {
  const auto it = rx_.find(sn);
  // The standard only asks about SDUs of which something has come. If nothing is here, make_room()
  // has given it up again.
  return it == rx_.end() || std::find(it->second.received.begin(), it->second.received.end(),
                                      false) != it->second.received.end();
}

// Not in the standard: the entity keeps 64 incomplete SDUs. For one more it gives up the last one
// if that is behind the new one.
bool AmAuditor::make_room(Sn sn) {
  std::optional<Sn> last;
  size_t n = 0;
  for (const auto& [held, sdu] : rx_) {
    if (!sdu.complete) {
      ++n;
      last = !last || rx_offset(held) > rx_offset(*last) ? held : *last;
    }
  }
  if (n < 64) {
    return true;
  }
  if (rx_offset(*last) < rx_offset(sn)) {
    return false;
  }
  rx_.erase(*last);
  return true;
}

// 5.3.4. Of more than 32 the entity forgets the last but one.
void AmAuditor::delay_poll(Sn sn) {
  const auto position = [this](Sn poll) {
    const int64_t offset = rx_offset(poll);
    return offset < am_window_size() ? offset : offset - modulus_;
  };
  if (delayed_polls_.size() == 32 && !delayed_polls_.contains(sn)) {
    const Sn last = *std::max_element(delayed_polls_.begin(), delayed_polls_.end(),
                                      [&](Sn a, Sn b) { return position(a) < position(b); });
    if (position(sn) < position(last)) {
      return;
    }
    delayed_polls_.erase(last);
  }
  delayed_polls_.insert(sn);
}

AmAuditor::Sn AmAuditor::next_not_complete(Sn sn) const {
  while (is_complete(sn)) {
    sn = mod(int64_t{sn} + 1);
  }
  return sn;
}

void AmAuditor::maybe_start_reassembly(Sn first_missing, int64_t slot) {
  const uint32_t ahead = mod(int64_t{rx_next_highest_} - first_missing);
  if (ahead > 1 || (ahead == 1 && missing_before_last_received(first_missing))) {
    t_reassembly_.start(slot, config_.t_reassembly_ms);
    rx_next_status_trigger_ = rx_next_highest_;
  }
}

void AmAuditor::receive_amd(const Amd& pdu, int64_t slot) {
  const Sn x = pdu.sn;
  const auto y = pdu.so;
  const auto z = static_cast<uint32_t>(pdu.so + pdu.data.size());  // one behind the last byte
  const bool last = pdu.si == 0b00 || pdu.si == 0b10;

  // 5.2.3.2.2
  bool discard = rx_offset(x) >= am_window_size() || is_complete(x);
  if (!discard && rx_.contains(x)) {
    const RxSdu& sdu = rx_.at(x);
    if (pdu.si != 0b00) {
      // 5.6.1: no SDU has two lengths
      if ((last && (sdu.received.size() > z || (sdu.size && *sdu.size != z))) ||
          (!last && sdu.size && z >= *sdu.size)) {
        require(!sdu_offered_, "an SDU from a PDU with invalid values");
        return;
      }
      discard = z <= sdu.received.size() &&
                std::all_of(sdu.received.begin() + y, sdu.received.begin() + z,
                            [](bool byte) { return byte; });
    }
  }
  if (discard) {
    require(!sdu_offered_, "a duplicate was delivered");
    status_triggered_ = status_triggered_ || pdu.p;
    return;
  }

  const bool in_part = pdu.si != 0b00;
  if (in_part && ((!rx_.contains(x) && !make_room(x)) || z > max_sdu_bytes_)) {
    require(!sdu_offered_, "an SDU without room");
    status_triggered_ = status_triggered_ || pdu.p;
    return;
  }
  RxSdu sdu = in_part && rx_.contains(x) ? rx_.at(x) : RxSdu{};
  if (sdu.received.size() < z) {
    sdu.received.resize(z, false);
    sdu.bytes.resize(z);
  }
  std::fill(sdu.received.begin() + y, sdu.received.begin() + z, true);
  std::copy(pdu.data.begin(), pdu.data.end(), sdu.bytes.begin() + y);
  if (last) {
    sdu.size = z;
  }
  size_t ranges = 0;
  for (size_t i = 0; i < sdu.received.size(); ++i) {
    ranges += sdu.received[i] && (i == 0 || !sdu.received[i - 1]) ? 1U : 0U;
  }
  if (ranges > 16) {
    require(!sdu_offered_, "an SDU with gaps");
    status_triggered_ = status_triggered_ || pdu.p;
    return;  // not in the standard: the entity has no room for more
  }
  sdu.complete =
      sdu.size && std::find(sdu.received.begin(), sdu.received.end(), false) == sdu.received.end();
  require(sdu.complete == sdu_offered_.has_value(), "5.2.3.2.3: delivery when all bytes are here");
  if (sdu.complete) {
    require(*sdu_offered_ == sdu.bytes, "the content of a delivered SDU");
    if (!sdu_taken_) {
      status_triggered_ = status_triggered_ || pdu.p;
      return;  // interfaces.h: the PDU counts as not received
    }
    sdu.bytes.clear();
  }
  rx_[x] = std::move(sdu);

  // 5.2.3.2.3
  if (rx_offset(x) >= rx_offset(rx_next_highest_)) {
    rx_next_highest_ = mod(int64_t{x} + 1);
  }
  if (is_complete(x)) {
    if (x == rx_highest_status_) {
      rx_highest_status_ = next_not_complete(x);
    }
    if (x == rx_next_) {
      const Sn next = next_not_complete(x);
      for (; rx_next_ != next; rx_next_ = mod(int64_t{rx_next_} + 1)) {
        rx_.erase(rx_next_);
      }
    }
  }
  if (t_reassembly_.running()) {
    const uint32_t trigger = rx_offset(rx_next_status_trigger_);
    if (trigger == 0 || (trigger == 1 && !missing_before_last_received(rx_next_)) ||
        trigger > am_window_size()) {
      t_reassembly_.expiry.reset();
    }
  }
  if (!t_reassembly_.running()) {
    maybe_start_reassembly(rx_next_, slot);
  }
  // 5.3.4
  if (pdu.p) {
    delay_poll(x);
  }
}

// Goes from one SDU that is here to the next: a peer can leave gaps of 131071 SDUs.
std::vector<AmAuditor::Missing> AmAuditor::all_missing() const {
  std::vector<Missing> missing;
  const uint32_t end = rx_offset(rx_highest_status_);
  uint32_t next = 0;  // all before it is done
  const auto visit = [&](Sn sn, const RxSdu& sdu) {
    const uint32_t offset = rx_offset(sn);
    if (offset >= end) {
      return;
    }
    if (offset > next) {
      missing.push_back({.first = next, .n_sdus = offset - next, .bytes = std::nullopt});
    }
    next = offset + 1;
    if (sdu.complete) {
      return;
    }
    const auto size = static_cast<uint32_t>(sdu.received.size());
    for (uint32_t i = 0; i < size; ++i) {
      if (!sdu.received[i]) {
        const uint32_t from = i;
        while (!sdu.received[i]) {  // the last byte is here
          ++i;
        }
        missing.push_back({.first = offset, .n_sdus = 1, .bytes = std::pair{from, i - 1}});
      }
    }
    if (!sdu.size) {
      missing.push_back({.first = offset, .n_sdus = 1, .bytes = std::pair{size, 65535U}});
    }
  };
  const auto lower_edge = rx_.lower_bound(rx_next_);
  std::for_each(lower_edge, rx_.end(),
                [&](const auto& entry) { visit(entry.first, entry.second); });
  std::for_each(rx_.begin(), lower_edge,
                [&](const auto& entry) { visit(entry.first, entry.second); });
  if (next < end) {
    missing.push_back({.first = next, .n_sdus = end - next, .bytes = std::nullopt});
  }
  return missing;
}

uint32_t AmAuditor::full_status_bytes() const {
  const uint32_t nack = config_.sn_bits == 18 ? 3 : 2;
  uint32_t bytes = 3;
  for (const Missing& piece : all_missing()) {
    // 6.2.3.17: 8 bits for the range; a single SDU needs none
    for (uint32_t left = piece.n_sdus; left > 0; left -= std::min(left, 255U)) {
      const uint32_t set = nack + (piece.bytes ? 4U : 0U) + (left > 1 ? 1U : 0U);
      if (bytes + set > kMaxStatusBytes) {
        return bytes;
      }
      bytes += set;
    }
  }
  return bytes;
}

// Not in the standard: the reports of a slot share a budget. The work is counted here as if each
// question made the report anew.
bool AmAuditor::may_put_off_status(SlotPoint slot) const {
  if (budget_slot_ != slot) {
    budget_slot_ = slot;
    status_work_ = 0;
  }
  const bool used_up = status_work_ >= rlc::StatusBudget::kWorkPerSlot;
  status_work_ += full_status_bytes() + rx_offset(rx_highest_status_) / 64 + 2;
  return used_up;
}

void AmAuditor::check_status_out(const Status& status, size_t size, size_t room, int64_t slot) {
  require(status_triggered_, "a STATUS PDU that nothing has triggered");
  require(!t_status_prohibit_.running(), "a STATUS PDU while t-StatusProhibit runs");

  std::vector<Missing> reported;
  for (const StatusSet& set : status.sets) {
    require(!(set.range && set.so_start) && set.range != 0U && set.range != 1U, "form of a NACK");
    const uint32_t first = rx_offset(set.nack_sn);
    const uint32_t n = set.range.value_or(1);
    if (set.so_start) {
      reported.push_back(
          {.first = first, .n_sdus = 1, .bytes = std::pair{*set.so_start, *set.so_end}});
    } else if (!reported.empty() && !reported.back().bytes &&
               reported.back().first + reported.back().n_sdus == first) {
      reported.back().n_sdus += n;  // a gap that one range cannot hold
    } else {
      reported.push_back({.first = first, .n_sdus = n, .bytes = std::nullopt});
    }
  }

  const std::vector<Missing> missing = all_missing();
  if (reported == missing) {
    require(status.ack_sn == rx_highest_status_, "5.3.4: ACK_SN behind all that is missing");
    require(size == full_status_bytes(), "size of the STATUS PDU");
  } else {
    // Cut off by its room: the first pieces, the last one perhaps in part.
    const size_t n = reported.size();
    const uint32_t nack = config_.sn_bits == 18 ? 3 : 2;
    require(n <= missing.size(), "a NACK for something that is not missing");
    size_t next = n;  // the first piece that is not in it
    uint32_t next_sdu = 0, next_n = 0;
    if (n > 0 && reported.back() != missing[n - 1]) {
      const Missing& last = missing[n - 1];
      require(!last.bytes && !reported.back().bytes && last.first == reported.back().first &&
                  reported.back().n_sdus < last.n_sdus,
              "the last NACK");
      next = n - 1;
      next_sdu = last.first + reported.back().n_sdus;
      next_n = last.n_sdus - reported.back().n_sdus;
    } else {
      require(n < missing.size(), "a NACK is wrong");
      next_sdu = missing[n].first;
      next_n = missing[n].n_sdus;
    }
    for (size_t i = 0; i < next; ++i) {
      require(reported[i] == missing[i], "a NACK is wrong, or one is left out");
    }
    const size_t needed = missing[next].bytes ? nack + 4 : nack + (next_n > 1 ? 1U : 0U);
    require(size + needed > room, "the report is not complete");
    // "the SN of the next not received RLC SDU which is not indicated as missing": not that of an
    // SDU of which some of the missing bytes are in the report.
    size_t behind = next;
    while (n > 0 && behind < missing.size() && missing[behind].bytes &&
           missing[behind].first == reported.back().first) {
      ++behind;
    }
    if (behind != next) {
      next_sdu = behind < missing.size() ? missing[behind].first : rx_offset(rx_highest_status_);
    }
    require(rx_offset(status.ack_sn) == next_sdu, "5.3.4: ACK_SN of a report that was cut off");
  }

  status_triggered_ = false;
  if (config_.t_status_prohibit_ms != 0) {
    t_status_prohibit_.start(slot, config_.t_status_prohibit_ms);
  }
}

// --- Calls --------------------------------------------------------------------------------------

void AmAuditor::compare(const char* after) {
  ++checks_;
  // 5.3.4: "delay triggering the STATUS report until x < RX_Highest_Status or
  // x >= RX_Next + AM_Window_Size"
  for (auto it = delayed_polls_.begin(); it != delayed_polls_.end();) {
    if (rx_offset(*it) < rx_offset(rx_highest_status_) || rx_offset(*it) >= am_window_size()) {
      status_triggered_ = true;
      it = delayed_polls_.erase(it);
    } else {
      ++it;
    }
  }

  const rlc::AmTxState tx = entity_->tx_state();
  const rlc::AmRxState rx = entity_->rx_state();
  const auto text = [&] {
    std::ostringstream out;
    out << "after " << after << ", entity / standard: TX_Next_Ack " << tx.tx_next_ack << '/'
        << tx_next_ack_ << " TX_Next " << tx.tx_next << '/' << tx_next_ << " POLL_SN " << tx.poll_sn
        << '/' << poll_sn_ << " PDU_WITHOUT_POLL " << tx.pdu_without_poll << '/'
        << pdu_without_poll_ << " BYTE_WITHOUT_POLL " << tx.byte_without_poll << '/'
        << byte_without_poll_ << " t-PollRetransmit " << tx.poll_retransmit_running << '/'
        << t_poll_retransmit_.running() << " RX_Next " << rx.rx_next << '/' << rx_next_
        << " RX_Highest_Status " << rx.rx_highest_status << '/' << rx_highest_status_
        << " RX_Next_Highest " << rx.rx_next_highest << '/' << rx_next_highest_
        << " RX_Next_Status_Trigger " << rx.rx_next_status_trigger << '/' << rx_next_status_trigger_
        << " t-Reassembly " << rx.reassembly_running << '/' << t_reassembly_.running()
        << " t-StatusProhibit " << rx.status_prohibit_running << '/' << t_status_prohibit_.running()
        << " STATUS triggered " << rx.status_triggered << '/' << status_triggered_;
    return out.str();
  };
  const bool same =
      tx.tx_next_ack == tx_next_ack_ && tx.tx_next == tx_next_ && tx.poll_sn == poll_sn_ &&
      tx.pdu_without_poll == pdu_without_poll_ && tx.byte_without_poll == byte_without_poll_ &&
      tx.poll_retransmit_running == t_poll_retransmit_.running() && rx.rx_next == rx_next_ &&
      rx.rx_highest_status == rx_highest_status_ && rx.rx_next_highest == rx_next_highest_ &&
      (!t_reassembly_.running() || rx.rx_next_status_trigger == rx_next_status_trigger_) &&
      rx.reassembly_running == t_reassembly_.running() &&
      rx.status_prohibit_running == t_status_prohibit_.running() &&
      rx.status_triggered == status_triggered_;
  if (!same) {
    require(false, text().c_str());
  }
  require(max_retx_seen_ == max_retx_expected_, "5.3.2: maxRetxThreshold");
  max_retx_seen_ = max_retx_expected_ = false;
}

uint32_t AmAuditor::pending_bytes(SlotPoint slot) const noexcept {
  const rt::RtExemption exempt;
  const uint32_t bytes = [&] {
    const rt::RtScope scope;
    return entity_->pending_bytes(slot);
  }();
  // 5.5
  const uint32_t header = config_.sn_bits == 18 ? 3 : 2;
  const uint32_t status =
      status_triggered_ && !t_status_prohibit_.running() ? full_status_bytes() : 0;
  const bool may_put_off = status != 0 && may_put_off_status(slot);
  uint32_t expected = status;
  for (const auto& [sn, sdu] : tx_) {
    for (size_t i = 0; i < sdu.pending.size(); ++i) {
      expected += sdu.pending[i] ? 1U : 0U;
      if (sdu.pending[i] && (i == 0 || !sdu.pending[i - 1])) {
        expected += header + (i == 0 ? 0U : 2U);
      }
    }
    if (!sdu.submitted.back()) {
      expected +=
          header + 2 +
          static_cast<uint32_t>(std::count(sdu.submitted.begin(), sdu.submitted.end(), false));
    }
  }
  if (!no_new_sdu_can_be_transmitted()) {
    for (const TxSdu& sdu : waiting_) {
      expected += header + static_cast<uint32_t>(sdu.bytes.size());
    }
  }
  if (bytes != expected && !(may_put_off && bytes == expected - status)) {
    require(false, ("5.5: pending_bytes " + std::to_string(bytes) + ", expected " +
                    std::to_string(expected))
                       .c_str());
  }
  return bytes;
}

std::optional<uint32_t> AmAuditor::head_arrival_us() const noexcept {
  const rt::RtExemption exempt;
  const auto arrival = entity_->head_arrival_us();
  std::optional<uint32_t> expected;
  if (tx_.contains(tx_next_) && !tx_.at(tx_next_).submitted.back()) {
    expected = tx_.at(tx_next_).arrival_us;
  } else if (!waiting_.empty()) {
    expected = waiting_.front().arrival_us;
  }
  require(arrival == expected, "head_arrival_us");
  return arrival;
}

size_t AmAuditor::pull_pdu(std::span<uint8_t> out, SlotPoint slot) noexcept {
  const rt::RtExemption exempt;
  const int64_t time = now(slot);
  const size_t size = [&] {
    const rt::RtScope scope;
    return entity_->pull_pdu(out, slot);
  }();
  require(size <= out.size(), "the PDU is larger than its room");
  const std::span<const uint8_t> pdu = out.first(size);
  bool status_due = status_triggered_ && !t_status_prohibit_.running();
  if (status_due && out.size() >= 3 && may_put_off_status(slot)) {
    status_due = size != 0 && (pdu[0] & 0x80) == 0;
  }
  if (size == 0) {
    const size_t header = config_.sn_bits == 18 ? 3 : 2;
    const bool nothing = !status_due && retransmission_buffer_empty() &&
                         (transmission_buffer_empty() || no_new_sdu_can_be_transmitted());
    // A segment that is not the first one needs an SO.
    require(nothing || out.size() <= header + 2, "a transmission opportunity was not used");
  } else if (status_due) {
    const auto status = parse_status(pdu);
    require(status.has_value(), "5.2.3.1.1: control PDUs come first");
    check_status_out(*status, size, std::min<size_t>(out.size(), kMaxStatusBytes), time);
  } else {
    const auto amd = parse_amd(pdu);
    require(amd.has_value(), "an AMD PDU");
    check_amd_out(*amd, out.size(), time);
  }
  compare("pull_pdu");
  return size;
}

void AmAuditor::on_pdu(const BufferView& pdu, SlotPoint slot) noexcept {
  const rt::RtExemption exempt;
  const int64_t time = now(slot);
  const std::vector<uint8_t> bytes(pdu.bytes().begin(), pdu.bytes().end());
  sdu_offered_.reset();
  if (const auto amd = parse_amd(bytes)) {
    {
      const rt::RtScope scope;
      entity_->on_pdu(pdu, slot);
    }
    receive_amd(*amd, time);
  } else {
    // The model first: the entity reports during the call.
    if (!bytes.empty() && (bytes[0] & 0x80) == 0) {
      if (status_slot_ != time) {
        status_slot_ = time;
        status_pdus_in_slot_ = 0;
      }
      if (++status_pdus_in_slot_ <= rlc::AmEntity::kMaxStatusPdusPerSlot) {
        if (const auto status = parse_status(bytes)) {
          receive_status(*status);
        }
      }
    }
    const rt::RtScope scope;
    entity_->on_pdu(pdu, slot);
  }
  compare("on_pdu");
}

void AmAuditor::push_sdu(const RlcSdu& sdu) noexcept {
  const rt::RtExemption exempt;
  const uint8_t* const data = sdu.sdu.block->data() + sdu.sdu.offset;
  TxSdu entry{.bytes = {data, data + sdu.sdu.len},
              .pdcp_sn = sdu.pdcp_sn,
              .arrival_us = sdu.arrival_us,
              .submitted = std::vector<bool>(sdu.sdu.len, false),
              .pending = std::vector<bool>(sdu.sdu.len, false),
              .n_pending = 0,
              .retx_count = std::nullopt,
              .acked = false};
  waiting_.push_back(std::move(entry));
  {
    const rt::RtScope scope;
    entity_->push_sdu(sdu);
  }
  compare("push_sdu");
}

void AmAuditor::tick(SlotPoint slot) noexcept {
  const rt::RtExemption exempt;
  const int64_t time = now(slot);
  const auto expired = [&](Timer& timer) {
    const bool is = timer.running() && *timer.expiry <= time;
    if (is) {
      timer.expiry.reset();
    }
    return is;
  };
  expired(t_status_prohibit_);
  if (expired(t_reassembly_)) {
    // 5.2.3.2.4
    rx_highest_status_ = next_not_complete(rx_next_status_trigger_);
    maybe_start_reassembly(rx_highest_status_, time);
    status_triggered_ = true;  // 5.3.4
  }
  const auto unacknowledged = [this] {
    return std::any_of(tx_.begin(), tx_.end(),
                       [](const auto& entry) { return !entry.second.acked; });
  };
  const auto nothing_to_transmit = [this] {
    return retransmission_buffer_empty() &&
           (transmission_buffer_empty() || no_new_sdu_can_be_transmitted());
  };
  // The expiry wants "a poll in an AMD PDU". If a STATUS PDU has taken away the last one that could
  // have it, the condition for a retransmission holds now.
  const bool poll_without_pdu = poll_after_expiry_ && nothing_to_transmit() && unacknowledged();
  if (expired(t_poll_retransmit_) || poll_without_pdu) {
    // 5.3.3.4; of the choices there, the unacknowledged SDU with the highest SN
    if ((transmission_buffer_empty() && retransmission_buffer_empty()) ||
        no_new_sdu_can_be_transmitted()) {
      std::optional<Sn> sn;
      for (const auto& [candidate, sdu] : tx_) {
        if (!sdu.acked && (!sn || tx_offset(candidate) > tx_offset(*sn))) {
          sn = candidate;
        }
      }
      if (sn) {
        std::set<Sn> incremented;
        consider_for_retransmission(*sn, 0, 65535, incremented);
      }
    }
    poll_after_expiry_ = true;
  }
  {
    const rt::RtScope scope;
    entity_->tick(slot);
  }
  compare("tick");
  // What 5.3.3 is there for: an SDU that waits for its acknowledgement always has a poll under way.
  require(t_poll_retransmit_.running() || !nothing_to_transmit() || !unacknowledged(),
          "5.3.3: nothing will ever ask for the acknowledgement that is missing");
}

uint32_t AmAuditor::discard_expired(uint32_t now_us) noexcept {
  const uint32_t n = entity_->discard_expired(now_us);
  require(n == 0, "AM has no discard here");
  return n;
}

void AmAuditor::reconfigure(const RlcConfig& config) noexcept {
  config_ = config;
  entity_->reconfigure(config);
  compare("reconfigure");
}

// 5.1.2
void AmAuditor::reestablish(uint16_t epoch) noexcept {
  const rt::RtExemption exempt;
  {
    const rt::RtScope scope;
    entity_->reestablish(epoch);
  }
  tx_next_ack_ = tx_next_ = poll_sn_ = 0;
  pdu_without_poll_ = byte_without_poll_ = 0;
  t_poll_retransmit_.expiry.reset();
  poll_after_expiry_ = false;
  tx_.clear();
  n_pending_ = 0;
  waiting_.clear();
  delivered_.reset();
  rx_next_ = rx_next_status_trigger_ = rx_highest_status_ = rx_next_highest_ = 0;
  t_reassembly_.expiry.reset();
  t_status_prohibit_.expiry.reset();
  rx_.clear();
  delayed_polls_.clear();
  status_triggered_ = false;
  compare("reestablish");
}

// --- What the entity delivers -------------------------------------------------------------------

bool AmAuditor::on_sdu(const RlcRxSdu& sdu) noexcept {
  const rt::RtExemption exempt;
  require(!sdu_offered_, "two SDUs from one PDU");
  const uint8_t* const data = sdu.sdu.block->data() + sdu.sdu.offset;
  sdu_offered_.emplace(data, data + sdu.sdu.len);
  sdu_taken_ = sink_.on_sdu(sdu);
  return sdu_taken_;
}

bool AmAuditor::on_status(const RlcStatus& status) noexcept {
  const rt::RtExemption exempt;
  if (status.type == RlcStatus::Type::TxFill) {
    uint32_t bytes = 0;
    for (const TxSdu& sdu : waiting_) {
      bytes += static_cast<uint32_t>(sdu.bytes.size());
    }
    if (tx_.contains(tx_next_)) {
      const std::vector<bool>& submitted = tx_.at(tx_next_).submitted;
      bytes += static_cast<uint32_t>(std::count(submitted.begin(), submitted.end(), false));
    }
    require(status.value == bytes, "TxFill");
    return sink_.on_status(status);
  }
  require(status.type == RlcStatus::Type::Delivered && delivered_ == status.value,
          "5.2.3.1.1: the SDU that is reported as delivered");
  if (!sink_.on_status(status)) {
    return false;
  }
  delivered_.reset();
  return true;
}

void AmAuditor::on_max_retx(const BearerId& bearer) noexcept {
  const rt::RtExemption exempt;
  require(!max_retx_seen_, "one report of maxRetxThreshold is enough");
  max_retx_seen_ = true;
  sink_.on_max_retx(bearer);
}

}  // namespace gstack::ran
