#include "ran/rlc/am_tx.h"

#include <algorithm>
#include <bit>
#include <cstring>

namespace gstack::ran::rlc {
namespace {

constexpr uint64_t kNone = ~uint64_t{0};

// The SDUs [from, to) of one group; there is one at least.
constexpr uint64_t bits_of(uint64_t from, uint64_t to) noexcept {
  return (~uint64_t{0} >> (64 - (to - from))) << (from % 64);
}

// Calls visit(group_count, bits) for the SDUs [from, to), group by group. group_count: the first
// count of the group, bits: those of its SDUs that are meant.
template <class Visit>
void for_each_group(uint64_t from, uint64_t to, Visit visit) noexcept {
  while (from < to) {
    const uint64_t behind = std::min(from - from % 64 + 64, to);
    visit(from - from % 64, bits_of(from, behind));
    from = behind;
  }
}

constexpr uint8_t one_more(uint8_t n) noexcept {
  return static_cast<uint8_t>(n + (n < 0xFF ? 1 : 0));
}

uint32_t sum(const std::array<uint16_t, 64>& bytes, uint64_t bits) noexcept {
  uint32_t total = 0;
  if (bits == ~uint64_t{0}) {
    for (const uint16_t n : bytes) {
      total += n;
    }
    return total;
  }
  for (; bits != 0; bits &= bits - 1) {
    total += bytes[static_cast<size_t>(std::countr_zero(bits))];
  }
  return total;
}

}  // namespace

void AmTx::open(TxSduPool& pool, std::span<TxGroup> groups, uint32_t window,
                const RlcConfig& config) noexcept {
  GSTACK_ASSERT(std::has_single_bit(groups.size()) && groups.size() * 64 >= window);
  pool_ = &pool;
  groups_ = groups;
  config_ = config;
  // AM_Window_Size is half the SN space (7.2).
  window_ = std::min<uint64_t>(window, uint64_t{1} << (config.sn_bits - 1));
  reset();
}

void AmTx::reset() noexcept {
  if (first_ != kNoSdu) {
    pool_->put(first_, last_);
  }
  tx_next_ack_ = tx_next_ = poll_count_ = 0;
  pdu_without_poll_ = byte_without_poll_ = 0;
  poll_retransmit_.stop();
  poll_due_ = false;
  first_ = last_ = next_new_ = kNoSdu;
  sent_ = new_bytes_ = n_new_ = 0;
  parts_.clear();
  retx_from_ = 0;
  n_whole_ = retx_bytes_ = 0;
  delivered_.reset();
}

AmTxState AmTx::state() const noexcept {
  return {.tx_next_ack = static_cast<uint32_t>(tx_next_ack_) & sn_mask(),
          .tx_next = static_cast<uint32_t>(tx_next_) & sn_mask(),
          .poll_sn = static_cast<uint32_t>(poll_count_) & sn_mask(),
          .pdu_without_poll = pdu_without_poll_,
          .byte_without_poll = byte_without_poll_,
          .poll_retransmit_running = poll_retransmit_.running()};
}

// --- New data -----------------------------------------------------------------------------------

void AmTx::push(const RlcSdu& sdu) noexcept {
  GSTACK_ASSERT(sdu.sdu.block != nullptr && sdu.sdu.len > 0 && sdu.sdu.len <= 0xFFFF);
  const TxSduIndex index = pool_->take(sdu);
  if (first_ == kNoSdu) {
    first_ = index;
  } else {
    (*pool_)[last_].next = index;
  }
  last_ = index;
  if (next_new_ == kNoSdu) {
    next_new_ = index;
  }
  new_bytes_ += sdu.sdu.len;
  ++n_new_;
}

uint32_t AmTx::pending_bytes() const noexcept {
  const uint32_t header = amd_header_bytes(config_.sn_bits, true);
  uint32_t bytes = retx_bytes_ + n_whole_ * header;
  for (const Part& part : parts_) {
    bytes += amd_header_bytes(config_.sn_bits, part.start == 0);
  }
  if (!stalled()) {
    bytes += new_bytes_ + n_new_ * header;
    bytes += sent_ != 0 ? amd_header_bytes(config_.sn_bits, false) - header : 0;
  }
  return bytes;
}

std::optional<uint32_t> AmTx::head_arrival_us() const noexcept {
  return next_new_ == kNoSdu ? std::nullopt : std::optional{(*pool_)[next_new_].arrival_us};
}

size_t AmTx::pull(std::span<uint8_t> out, SlotPoint slot) noexcept {
  return retx_pending() ? pull_retx(out, slot) : pull_new(out, slot);
}

size_t AmTx::pull_new(std::span<uint8_t> out, SlotPoint slot) noexcept {
  const uint32_t header = amd_header_bytes(config_.sn_bits, sent_ == 0);
  if (next_new_ == kNoSdu || stalled() || out.size() <= header) {
    return 0;
  }
  const TxSdu& sdu = (*pool_)[next_new_];
  const auto size = static_cast<uint32_t>(sdu.sdu.bytes().size());
  if (sent_ == 0) {
    TxGroup& tx = group(tx_next_);
    const uint64_t others = ~bit(tx_next_);
    tx.acked &= others;
    tx.whole &= others;
    tx.in_parts &= others;
    tx.considered[tx_next_ % 64] = 0;
    tx.sdu[tx_next_ % 64] = next_new_;
    tx.bytes[tx_next_ % 64] = static_cast<uint16_t>(size);
  }
  const auto len = static_cast<uint32_t>(std::min<size_t>(size - sent_, out.size() - header));
  const Part part{.count = tx_next_, .start = sent_, .end = sent_ + len};
  sent_ += len;
  new_bytes_ -= len;
  if (sent_ == size) {
    ++tx_next_;
    sent_ = 0;
    next_new_ = sdu.next;
    --n_new_;
  }

  ++pdu_without_poll_;
  byte_without_poll_ += len;
  const bool poll = (config_.poll_pdu != kInf16 && pdu_without_poll_ >= config_.poll_pdu) ||
                    (config_.poll_byte != kInf32 && byte_without_poll_ >= config_.poll_byte);
  return write_pdu(part, poll, out, slot);
}

// The buffers are already as they are after the transmission of the PDU (5.3.3.2).
size_t AmTx::write_pdu(const Part& part, bool poll, std::span<uint8_t> out,
                       SlotPoint slot) noexcept {
  poll = poll || poll_due_ || nothing_to_send() || stalled();
  if (poll) {
    pdu_without_poll_ = byte_without_poll_ = 0;
    poll_due_ = false;
    poll_count_ = submitted_end() - 1;
    poll_retransmit_.start(slot, config_.t_poll_retransmit_ms);
  }
  const AmdHeader header{.sn = static_cast<uint32_t>(part.count) & sn_mask(),
                         .poll = poll,
                         .first = part.start == 0,
                         .last = part.end == sdu_bytes(part.count),
                         .so = static_cast<uint16_t>(part.start),
                         .size_bytes = 0};
  write_amd_header(out, config_.sn_bits, header);
  const uint32_t header_bytes = amd_header_bytes(config_.sn_bits, header.first);
  const uint32_t len = part.end - part.start;
  const TxSduIndex sdu = group(part.count).sdu[part.count % 64];
  std::memcpy(out.data() + header_bytes, &(*pool_)[sdu].sdu.bytes()[part.start], len);
  return header_bytes + len;
}

// --- Retransmission -----------------------------------------------------------------------------

size_t AmTx::pull_retx(std::span<uint8_t> out, SlotPoint slot) noexcept {
  for (;;) {
    const TxGroup& next = group(retx_from_);
    if (const uint64_t pending = (next.whole | next.in_parts) >> (retx_from_ % 64); pending != 0) {
      retx_from_ += static_cast<uint64_t>(std::countr_zero(pending));
      break;
    }
    retx_from_ += 64 - retx_from_ % 64;
  }
  TxGroup& tx = group(retx_from_);
  const uint64_t sdu_bit = bit(retx_from_);
  const bool whole = (tx.whole & sdu_bit) != 0;
  Part part =
      whole ? Part{.count = retx_from_, .start = 0, .end = submitted_bytes(retx_from_)} : parts_[0];
  const uint32_t header = amd_header_bytes(config_.sn_bits, part.start == 0);
  if (out.size() <= header) {
    return 0;
  }
  const Part rest{.count = part.count,
                  .start = part.start + static_cast<uint32_t>(std::min<size_t>(
                                            part.end - part.start, out.size() - header)),
                  .end = part.end};
  part.end = rest.start;
  retx_bytes_ -= part.end - part.start;
  if (whole) {
    tx.whole &= ~sdu_bit;
    --n_whole_;
    if (rest.start != rest.end) {
      retx_bytes_ -= rest.end - rest.start;  // add_part() counts them again
      add_part(rest.count, rest.start, rest.end);
    }
  } else if (rest.start != rest.end) {
    parts_[0] = rest;
  } else {
    erase_parts(parts_.begin(), parts_.begin() + 1);
    if (parts_.empty() || parts_[0].count != part.count) {
      tx.in_parts &= ~sdu_bit;
    }
  }
  return write_pdu(part, false, out, slot);
}

void AmTx::retransmit(uint64_t count, uint32_t start, uint32_t end) noexcept {
  TxGroup& tx = group(count);
  if ((tx.whole & bit(count)) != 0) {
    return;  // pending already
  }
  if ((tx.in_parts & bit(count)) != 0) {
    const Part* const part = first_part(count, end);
    if (part != parts_.end() && part->count == count && part->start <= start) {
      return;
    }
  }
  if (counted_ != count) {
    counted_ = count;
    uint8_t& considered = tx.considered[count % 64];
    considered = one_more(considered);
    check_retx_count(considered);
  }
  retx_from_ = std::min(retx_from_, count);
  if (start == 0 && end == submitted_bytes(count)) {
    make_whole(count);
  } else {
    add_part(count, start, end);
  }
}

// The same for SDUs of a group of which everything was sent.
void AmTx::retransmit_group(uint64_t group_count, uint64_t bits) noexcept {
  TxGroup& tx = group(group_count);
  bits &= ~(tx.acked | tx.whole);
  for (uint64_t left = bits & tx.in_parts; left != 0; left &= left - 1) {
    const uint64_t count = group_count + static_cast<uint64_t>(std::countr_zero(left));
    retransmit(count, 0, sdu_bytes(count));
  }
  bits &= ~(tx.whole | tx.in_parts);
  if (bits == 0) {
    return;
  }
  retx_from_ = std::min(retx_from_, group_count + static_cast<uint64_t>(std::countr_zero(bits)));
  tx.whole |= bits;
  n_whole_ += static_cast<uint32_t>(std::popcount(bits));
  retx_bytes_ += sum(tx.bytes, bits);
  uint8_t most = 0;
  if (bits == ~uint64_t{0}) {
    for (uint8_t& considered : tx.considered) {
      considered = one_more(considered);
      most = std::max(most, considered);
    }
  } else {
    for (; bits != 0; bits &= bits - 1) {
      uint8_t& considered = tx.considered[static_cast<size_t>(std::countr_zero(bits))];
      considered = one_more(considered);
      most = std::max(most, considered);
    }
  }
  check_retx_count(most);
}

// Not only when they are equal: reconfigure() can lower the threshold.
void AmTx::check_retx_count(uint8_t considered) noexcept {
  max_retx_ = max_retx_ || considered > config_.max_retx_threshold;
}

// The first part of the SDU that ends at end or behind it, or whatever follows.
AmTx::Part* AmTx::first_part(uint64_t count, uint32_t end) noexcept {
  return std::partition_point(parts_.begin(), parts_.end(), [=](const Part& part) {
    return part.count < count || (part.count == count && part.end < end);
  });
}

void AmTx::erase_parts(Part* first, const Part* last) noexcept {
  std::copy(last, static_cast<const Part*>(parts_.end()), first);
  parts_.resize(parts_.size() - static_cast<size_t>(last - first));
}

void AmTx::add_part(uint64_t count, uint32_t start, uint32_t end) noexcept {
  if (parts_.full()) {
    const uint64_t last = std::max(parts_[parts_.size() - 1].count, count);
    make_whole(last);
    if (last == count) {
      return;
    }
  }
  group(count).in_parts |= bit(count);
  Part* const first = first_part(count, start);
  const Part* behind = first;
  for (; behind != parts_.end() && behind->count == count && behind->start <= end; ++behind) {
    start = std::min(start, behind->start);
    end = std::max(end, behind->end);
    retx_bytes_ -= behind->end - behind->start;
  }
  retx_bytes_ += end - start;
  const Part merged{.count = count, .start = start, .end = end};
  if (behind != first) {
    *first = merged;
    erase_parts(first + 1, behind);
    return;
  }
  parts_.resize(parts_.size() + 1);
  std::copy_backward(first, parts_.end() - 1, parts_.end());
  *first = merged;
}

void AmTx::make_whole(uint64_t count) noexcept {
  TxGroup& tx = group(count);
  if ((tx.in_parts & bit(count)) != 0) {
    drop_parts(count);
  }
  tx.whole |= bit(count);
  ++n_whole_;
  retx_bytes_ += submitted_bytes(count);
}

void AmTx::drop_parts(uint64_t count) noexcept {
  group(count).in_parts &= ~bit(count);
  Part* const first = first_part(count, 0);
  const Part* behind = first;
  for (; behind != parts_.end() && behind->count == count; ++behind) {
    retx_bytes_ -= behind->end - behind->start;
  }
  erase_parts(first, behind);
}

// --- STATUS PDU ---------------------------------------------------------------------------------

// Everything is checked before anything changes. The ascending order (5.3.4) also bounds the work:
// no SDU is looked at twice, whatever the PDU holds.
bool AmTx::is_valid(StatusReader reader) const noexcept {
  const auto base = static_cast<uint32_t>(tx_next_ack_) & sn_mask();
  const auto n_submitted = static_cast<int64_t>(submitted_end() - tx_next_ack_);
  const int64_t half = int64_t{sn_mask()} / 2 + 1;
  int64_t before = -half - 1;  // last SDU of the NACK before, as distance to TX_Next_Ack
  uint32_t before_end = 0;     // and the last byte in it
  Nack nack{};
  while (reader.next(nack)) {
    int64_t first = (nack.sn - base) & sn_mask();
    if (first >= half) {
      first -= 2 * half;  // an old STATUS PDU
    }
    const int64_t last = first + nack.range - 1;
    if (first < before || (first == before && (!nack.partial || nack.so_start <= before_end))) {
      return false;
    }
    if (nack.partial) {
      const auto bytes = [&](int64_t distance) -> uint32_t {
        const bool known = distance >= 0 && distance < n_submitted;
        return known ? sdu_bytes(tx_next_ack_ + static_cast<uint64_t>(distance)) : kSoToEnd;
      };
      if ((nack.range == 1 && nack.so_start > nack.so_end) || nack.so_start >= bytes(first) ||
          (nack.so_end != kSoToEnd && nack.so_end >= bytes(last))) {
        return false;
      }
    }
    before = last;
    before_end = nack.so_end;
  }
  return reader.ok();
}

bool AmTx::on_status_pdu(std::span<const uint8_t> pdu) noexcept {
  StatusReader reader(pdu, config_.sn_bits);
  const uint64_t end = submitted_end();
  const uint32_t base = static_cast<uint32_t>(tx_next_ack_) & sn_mask();
  const uint64_t ack = tx_next_ack_ + ((reader.ack_sn() - base) & sn_mask());
  // Beyond the end: an old STATUS PDU that another one has overtaken, or nonsense.
  if (!reader.ok() || ack > end || !is_valid(reader)) {
    return false;
  }

  max_retx_ = false;
  counted_ = kNone;
  bool poll_answered = poll_count_ < ack;
  uint64_t done = tx_next_ack_;  // all SDUs before it have been looked at
  // A peer can miss every other SDU, thousands of them. Such NACKs are collected, and what they say
  // about the SDUs [from, done) of a group is carried out in one step.
  struct {
    uint64_t group_count, from, lost;
  } nacks{.group_count = kNone, .from = 0, .lost = 0};
  const auto carry_out = [&] {
    if (nacks.group_count != kNone) {
      acknowledge_group(nacks.group_count, bits_of(nacks.from, done) & ~nacks.lost);
      retransmit_group(nacks.group_count, nacks.lost);
      nacks.group_count = kNone;
    }
  };
  Nack nack{};
  while (reader.next(nack)) {
    // An old STATUS PDU may begin before TX_Next_Ack.
    const uint32_t distance = (nack.sn - base) & sn_mask();
    const bool old = distance > sn_mask() / 2;
    const uint32_t skipped = old ? sn_mask() + 1 - distance : 0;
    if (skipped >= nack.range) {
      continue;
    }
    const uint64_t first = old ? tx_next_ack_ : tx_next_ack_ + distance;
    const uint64_t behind = std::min(first + nack.range - skipped, end);
    const uint64_t its_group = first - first % 64;
    if (!nack.partial && first < behind && behind <= std::min(its_group + 64, tx_next_) &&
        first <= ack) {
      if (nacks.group_count != its_group) {
        carry_out();
        acknowledge(done, first);
        nacks = {.group_count = its_group, .from = first, .lost = 0};
      }
      nacks.lost |= bits_of(first, behind);
    } else {
      carry_out();
      acknowledge(done, std::min(first, ack));
      if (!nack.partial) {
        for_each_group(
            first, std::min(behind, tx_next_),
            [this](uint64_t group_count, uint64_t bits) { retransmit_group(group_count, bits); });
      }
      const uint64_t last = first + nack.range - skipped - 1;
      for (uint64_t count = nack.partial ? first : std::max(first, tx_next_); count < behind;
           ++count) {
        if (is_acked(count)) {
          continue;
        }
        const uint32_t start = nack.partial && !old && count == first ? nack.so_start : 0;
        uint32_t stop = submitted_bytes(count);  // the peer also misses what was not sent yet
        if (nack.partial && count == last) {
          stop = std::min(stop, nack.so_end + 1U);
        }
        if (start < stop) {
          retransmit(count, start, stop);
        }
      }
    }
    poll_answered = poll_answered || (first <= poll_count_ && poll_count_ < behind);
    done = std::max(done, behind);
  }
  carry_out();
  acknowledge(done, ack);
  if (poll_answered) {
    poll_retransmit_.stop();
  }
  advance();
  return max_retx_;
}

void AmTx::acknowledge(uint64_t from, uint64_t to) noexcept {
  // Of the SDU behind it not all was sent; a peer that acknowledges it is wrong.
  to = std::min(to, tx_next_);
  for_each_group(from, to, [this](uint64_t group_count, uint64_t bits) {
    acknowledge_group(group_count, bits);
  });
}

void AmTx::acknowledge_group(uint64_t group_count, uint64_t bits) noexcept {
  TxGroup& tx = group(group_count);
  tx.acked |= bits;
  if (const uint64_t whole = tx.whole & bits; whole != 0) {
    tx.whole &= ~whole;
    n_whole_ -= static_cast<uint32_t>(std::popcount(whole));
    retx_bytes_ -= sum(tx.bytes, whole);
  }
  for (uint64_t left = tx.in_parts & bits; left != 0; left &= left - 1) {
    drop_parts(group_count + static_cast<uint64_t>(std::countr_zero(left)));
  }
}

void AmTx::advance() noexcept {
  const uint64_t before = tx_next_ack_;
  while (tx_next_ack_ < tx_next_ && is_acked(tx_next_ack_)) {
    const uint64_t waiting = ~group(tx_next_ack_).acked >> (tx_next_ack_ % 64);
    const auto n = static_cast<uint64_t>(std::countr_zero(waiting));
    tx_next_ack_ = std::min(tx_next_ack_ + std::min(n, 64 - tx_next_ack_ % 64), tx_next_);
  }
  if (tx_next_ack_ == before) {
    return;
  }
  retx_from_ = std::max(retx_from_, tx_next_ack_);
  // RLC does not need the SDUs behind a gap any more either, but PDCP keeps its own right to them
  // until they are part of the unbroken run, so an earlier drop would free nothing.
  const TxSduIndex last = group(tx_next_ack_ - 1).sdu[(tx_next_ack_ - 1) % 64];
  delivered_ = (*pool_)[last].pdcp_sn;
  const TxSduIndex next = (*pool_)[last].next;
  pool_->put(first_, last);
  first_ = next;
  if (first_ == kNoSdu) {
    last_ = kNoSdu;
  }
}

// --- Time ---------------------------------------------------------------------------------------

bool AmTx::tick(SlotPoint slot) noexcept {
  if (!poll_retransmit_.expired(slot) && !poll_has_no_pdu()) {
    return false;
  }
  // 5.3.3.4. The timer runs only while an SDU waits for its acknowledgement, but the one with the
  // highest SN may have got it.
  max_retx_ = false;
  if (nothing_to_send() || stalled()) {
    uint64_t behind = tx_next_;
    while (behind > tx_next_ack_ && is_acked(behind - 1)) {
      --behind;
    }
    if (behind > tx_next_ack_) {
      counted_ = kNone;
      retransmit(behind - 1, 0, sdu_bytes(behind - 1));
    }
  }
  poll_due_ = true;
  return max_retx_;
}

}  // namespace gstack::ran::rlc
