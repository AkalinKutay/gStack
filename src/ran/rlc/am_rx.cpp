#include "ran/rlc/am_rx.h"

#include <algorithm>
#include <bit>
#include <optional>

namespace gstack::ran::rlc {

void AmRx::open(const AssemblyPools& pools, StatusBudget& budget,
                const RlcConfig& config) noexcept {
  reset();
  pools_ = pools;
  budget_ = &budget;
  last_turn_ = 0;
  config_ = config;
}

void AmRx::reset() noexcept {
  clear_complete(rx_next_, rx_next_highest_);
  rx_next_ = rx_highest_status_ = rx_next_highest_ = rx_next_status_trigger_ = 0;
  reassembly_.stop();
  status_prohibit_.stop();
  status_triggered_ = false;
  report_bytes_ = 0;
  polls_.clear();
  while (!held_.empty()) {
    drop_held(held_.end() - 1);
  }
}

AmRxState AmRx::state() const noexcept {
  const auto sn = [this](uint64_t count) { return static_cast<uint32_t>(count) & sn_mask(); };
  return {.rx_next = sn(rx_next_),
          .rx_highest_status = sn(rx_highest_status_),
          .rx_next_highest = sn(rx_next_highest_),
          .rx_next_status_trigger = sn(rx_next_status_trigger_),
          .reassembly_running = reassembly_.running(),
          .status_triggered = status_triggered_,
          .status_prohibit_running = status_prohibit_.running()};
}

// --- Window -------------------------------------------------------------------------------------

bool AmRx::is_complete(uint64_t count) const noexcept {
  const uint64_t bit = count & (window() - 1);
  return (complete_[bit / 64] >> (bit % 64) & 1U) != 0;
}

template <bool kComplete>
uint64_t AmRx::find(uint64_t from, uint64_t to) const noexcept {
  const uint64_t begin = from;
  uint64_t found = to;
  while (from < to) {
    const uint64_t bit = from & (window() - 1);
    const uint64_t word = kComplete ? complete_[bit / 64] : ~complete_[bit / 64];
    const uint64_t ahead = word >> (bit % 64);
    if (ahead != 0) {
      found = std::min(from + static_cast<uint64_t>(std::countr_zero(ahead)), to);
      break;
    }
    from += 64 - bit % 64;
  }
  words_searched_ += static_cast<uint32_t>((from - begin) / 64 + 1);
  return found;
}

void AmRx::clear_complete(uint64_t from, uint64_t to) noexcept {
  while (from < to) {
    const uint64_t bit = from & (window() - 1);
    const uint64_t n = std::min(64 - bit % 64, to - from);
    const uint64_t bits = n == 64 ? ~uint64_t{0} : ((uint64_t{1} << n) - 1) << (bit % 64);
    complete_[bit / 64] &= ~bits;
    from += n;
  }
}

// --- SDUs in parts ------------------------------------------------------------------------------

AmRx::Held* AmRx::find_held(uint64_t count) noexcept {
  return std::partition_point(held_.begin(), held_.end(),
                              [=](const Held& held) { return held.count < count; });
}

void AmRx::drop_held(Held* held) noexcept {
  report_bytes_ = 0;
  assemblies_[held->assembly].clear();
  free_assemblies_ |= uint64_t{1} << held->assembly;
  std::copy(held + 1, held_.end(), held);
  held_.pop_back();
}

// Gives up the last SDU behind count with a block that is right for so many bytes. The SDUs before
// it must get on, or the window never moves; and the peer still has it, for no STATUS PDU has
// acknowledged it.
bool AmRx::give_up_last(uint64_t count, uint32_t bytes) noexcept {
  for (Held* held = held_.end(); held != held_.begin() && held[-1].count > count; --held) {
    if (is_block_for(held[-1].block_bytes, bytes)) {
      drop_held(held - 1);
      return true;
    }
  }
  return false;
}

bool AmRx::has_gap(uint64_t count) const noexcept {
  for (const Held& held : held_) {
    if (held.count >= count) {
      // Without a part, take_segment() has given it up for an SDU before it.
      return held.count != count || assemblies_[held.assembly].has_gap();
    }
  }
  return true;
}

AmRx::Outcome AmRx::take(uint64_t count, const BufferView& pdu, const AmdHeader& header,
                         const BearerId& bearer, IRlcSink& sink) noexcept {
  if (is_complete(count)) {
    return Outcome::Discarded;
  }
  const std::span<const uint8_t> data = pdu.bytes().subspan(header.size_bytes);
  if (!header.first || !header.last) {
    return take_segment(count, data, header, bearer, sink);
  }
  const BufferRef sdu = pdu.subview(header.size_bytes, static_cast<uint32_t>(data.size())).share();
  if (!sink.on_sdu({.bearer = bearer, .sdu = sdu, .barrier = false})) {
    BufferPtr::adopt(sdu);
    return Outcome::Discarded;
  }
  if (Held* const held = find_held(count); held != held_.end() && held->count == count) {
    drop_held(held);
  }
  return Outcome::Completed;
}

AmRx::Outcome AmRx::take_segment(uint64_t count, std::span<const uint8_t> data,
                                 const AmdHeader& header, const BearerId& bearer,
                                 IRlcSink& sink) noexcept {
  using Result = SduAssembly::Result;
  Held* held = find_held(count);
  const bool is_new = held == held_.end() || held->count != count;
  if (is_new) {
    if (held_.full()) {
      const Held& last = held_.end()[-1];
      if (last.count < count) {
        return Outcome::Discarded;
      }
      // As in give_up_last(), but the new SDU takes over the block.
      report_bytes_ = 0;
      assemblies_[last.assembly].clear_but_block();
      free_assemblies_ |= uint64_t{1} << last.assembly;
      held_.pop_back();
    }
    const auto assembly = static_cast<uint32_t>(std::countr_zero(free_assemblies_));
    free_assemblies_ &= free_assemblies_ - 1;
    held_.resize(held_.size() + 1);
    std::copy_backward(held, held_.end() - 1, held_.end());
    *held = {.count = count, .assembly = assembly, .block_bytes = 0};
  }

  SduAssembly& assembly = assemblies_[held->assembly];
  Result result = assembly.add(pools_, header.so, data, header.last);
  if (result == Result::NoBlock &&
      give_up_last(count, header.so + static_cast<uint32_t>(data.size()))) {
    result = assembly.add(pools_, header.so, data, header.last);
  }
  if (result == Result::Taken || result == Result::Complete) {
    held->block_bytes = assembly.capacity();
  }
  switch (result) {
    case Result::Known:
      return Outcome::Discarded;
    case Result::Contradicts:
    case Result::TooManyGaps:
    case Result::TooLong:
    case Result::NoBlock:
      if (is_new) {
        drop_held(held);
      }
      return result == Result::Contradicts ? Outcome::Invalid : Outcome::Discarded;
    case Result::Taken:
      assembly.commit();
      return Outcome::Stored;
    case Result::Complete:
      break;
  }
  const BufferRef sdu = assembly.sdu();
  if (!sink.on_sdu({.bearer = bearer, .sdu = sdu, .barrier = false})) {
    BufferPtr::adopt(sdu);
    return Outcome::Discarded;
  }
  drop_held(held);
  return Outcome::Completed;
}

// --- 5.2.3.2 ------------------------------------------------------------------------------------

void AmRx::on_data_pdu(const BufferView& pdu, const AmdHeader& header, SlotPoint slot,
                       const BearerId& bearer, IRlcSink& sink) noexcept {
  const uint64_t distance = (header.sn - static_cast<uint32_t>(rx_next_)) & sn_mask();
  const uint64_t count = rx_next_ + distance;
  const Outcome outcome =
      distance >= window() ? Outcome::Discarded : take(count, pdu, header, bearer, sink);
  if (outcome == Outcome::Invalid) {
    return;
  }
  if (outcome == Outcome::Discarded) {
    if (header.poll) {
      trigger_status();
    }
    return;
  }

  report_bytes_ = 0;
  rx_next_highest_ = std::max(rx_next_highest_, count + 1);
  if (outcome == Outcome::Completed) {
    const uint64_t bit = count & (window() - 1);
    complete_[bit / 64] |= uint64_t{1} << (bit % 64);
    if (count == rx_highest_status_) {
      rx_highest_status_ = find<false>(count + 1, rx_next_highest_);
    }
    if (count == rx_next_) {
      rx_next_ = find<false>(count + 1, rx_next_highest_);
      clear_complete(count, rx_next_);
    }
  }

  // In counts, a trigger that has left the window is one before RX_Next.
  if (reassembly_.running() && (rx_next_status_trigger_ <= rx_next_ ||
                                (rx_next_status_trigger_ == rx_next_ + 1 && !has_gap(rx_next_)))) {
    reassembly_.stop();
  }
  if (!reassembly_.running()) {
    start_reassembly(rx_next_, slot);
  }

  if (header.poll) {
    // Kept in order; almost always it is the last one.
    uint64_t* const place = std::partition_point(polls_.begin(), polls_.end(),
                                                 [=](uint64_t poll) { return poll < count; });
    if (place == polls_.end() || *place != count) {
      if (polls_.full()) {
        polls_[polls_.size() - 1] = std::max(polls_[polls_.size() - 1], count);
      } else {
        polls_.resize(polls_.size() + 1);
        std::copy_backward(place, polls_.end() - 1, polls_.end());
        *place = count;
      }
    }
  }
  trigger_waiting_polls();
}

// Starts t-Reassembly if something is missing from first_missing on, the first SDU that is not
// complete.
void AmRx::start_reassembly(uint64_t first_missing, SlotPoint slot) noexcept {
  if (rx_next_highest_ > first_missing + 1 ||
      (rx_next_highest_ == first_missing + 1 && has_gap(first_missing))) {
    reassembly_.start(slot, config_.t_reassembly_ms);
    rx_next_status_trigger_ = rx_next_highest_;
  }
}

void AmRx::trigger_waiting_polls() noexcept {
  uint64_t* const behind = std::partition_point(
      polls_.begin(), polls_.end(), [this](uint64_t poll) { return poll < rx_highest_status_; });
  if (behind != polls_.begin()) {
    trigger_status();
    std::copy(behind, polls_.end(), polls_.begin());
    polls_.resize(static_cast<size_t>(polls_.end() - behind));
  }
}

void AmRx::tick(SlotPoint slot) noexcept {
  status_prohibit_.expired(slot);
  if (!reassembly_.expired(slot)) {
    return;
  }
  report_bytes_ = 0;
  rx_highest_status_ = find<false>(rx_next_status_trigger_, rx_next_highest_);
  start_reassembly(rx_highest_status_, slot);
  trigger_status();
  trigger_waiting_polls();
}

// --- STATUS PDU ---------------------------------------------------------------------------------

namespace {

// The first part of a STATUS PDU, as much as fits. ACK_SN becomes the next SN in it that is left
// out: not that of an SDU of which some of the gaps are in the first part (5.3.4).
size_t cut_status_pdu(std::span<const uint8_t> pdu, uint8_t sn_bits,
                      std::span<uint8_t> out) noexcept {
  StatusReader reader(pdu, sn_bits);
  StatusWriter writer(out, sn_bits);
  uint32_t ack_sn = reader.ack_sn();
  std::optional<uint32_t> last_sn;
  Nack nack{};
  for (bool fits = true; reader.next(nack);) {
    fits = fits && writer.add(nack);
    if (fits) {
      last_sn = nack.sn;
    } else if (nack.sn != last_sn) {
      ack_sn = nack.sn;
      break;
    }
  }
  return writer.finish(ack_sn);
}

}  // namespace

// Writes what is missing in [RX_Next, RX_Highest_Status), in the order of 5.3.4, until nothing more
// fits. Returns the first SDU that is not complete and not in the PDU.
uint64_t AmRx::write_missing(StatusWriter& out) const noexcept {
  const Held* held = held_.begin();
  uint64_t count = rx_next_;
  while (count < rx_highest_status_) {
    if (held != held_.end() && held->count == count) {
      const SduAssembly& assembly = assemblies_[held->assembly];
      const uint64_t next = find<false>(count + 1, rx_highest_status_);
      uint32_t start = 0;
      bool written = false;
      const auto write_gap = [&](uint32_t last_byte) {
        const bool fits = out.add({.sn = static_cast<uint32_t>(count) & sn_mask(),
                                   .range = 1,
                                   .partial = true,
                                   .so_start = static_cast<uint16_t>(start),
                                   .so_end = static_cast<uint16_t>(last_byte)});
        written = written || fits;
        return fits;
      };
      for (const SduAssembly::Range& range : assembly.ranges()) {
        if (range.start > start && !write_gap(range.start - 1)) {
          return written ? next : count;
        }
        start = range.end;
      }
      if (assembly.total_bytes() == 0 && !write_gap(kSoToEnd)) {
        return written ? next : count;
      }
      ++held;
      count = next;
      continue;
    }
    uint64_t behind = find<true>(count, rx_highest_status_);
    if (held != held_.end()) {
      behind = std::min(behind, held->count);
    }
    // One NACK does not hold a long gap; to look for its end again each time would take a
    // millisecond.
    while (count < behind) {
      const auto range = static_cast<uint16_t>(std::min<uint64_t>(behind - count, kMaxNackRange));
      if (!out.add({.sn = static_cast<uint32_t>(count) & sn_mask(),
                    .range = range,
                    .partial = false,
                    .so_start = 0,
                    .so_end = 0})) {
        return count;
      }
      count += range;
    }
    count = find<false>(behind, rx_highest_status_);
  }
  return rx_highest_status_;
}

void AmRx::make_report() const noexcept {
  words_searched_ = 0;
  StatusWriter writer(report_, config_.sn_bits);
  const uint64_t ack = write_missing(writer);
  report_bytes_ = static_cast<uint32_t>(writer.finish(static_cast<uint32_t>(ack) & sn_mask()));
  budget_->spend(report_bytes_ + words_searched_);
}

uint32_t AmRx::status_bytes(SlotPoint slot) const noexcept {
  if (!status_triggered_ || status_prohibit_.running(slot)) {
    return 0;
  }
  if (report_bytes_ == 0 && budget_->admit(last_turn_, slot)) {
    make_report();
  }
  return report_bytes_;
}

size_t AmRx::pull_status(std::span<uint8_t> out, SlotPoint slot) noexcept {
  if (out.size() < StatusWriter::kHeaderBytes) {
    return 0;
  }
  size_t bytes = status_bytes(slot);
  if (bytes == 0) {
    return 0;
  }
  if (const auto report = std::span<const uint8_t>(report_).first(bytes); bytes <= out.size()) {
    std::copy(report.begin(), report.end(), out.begin());
  } else {
    bytes = cut_status_pdu(report, config_.sn_bits, out);
  }
  status_triggered_ = false;
  if (config_.t_status_prohibit_ms != 0) {
    status_prohibit_.start(slot, config_.t_status_prohibit_ms);
  }
  return bytes;
}

}  // namespace gstack::ran::rlc
