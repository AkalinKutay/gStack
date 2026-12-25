#include "ran/rlc/um_rx.h"

#include <algorithm>
#include <bit>

namespace gstack::ran::rlc {

using Result = SduAssembly::Result;

// --- Delivered SDUs -----------------------------------------------------------------------------

void DeliveredSdus::remove(uint64_t from, uint64_t to) noexcept {
  while (from < to) {
    const uint64_t n = std::min(64 - from % 64, to - from);
    words_[word(from)] &= ~((~uint64_t{0} >> (64 - n)) << (from % 64));
    from += n;
  }
}

uint64_t DeliveredSdus::first_missing(uint64_t from, uint64_t to) const noexcept {
  while (from < to) {
    const uint64_t missing = ~words_[word(from)] >> (from % 64);
    if (missing != 0) {
      return std::min(from + static_cast<uint64_t>(std::countr_zero(missing)), to);
    }
    from += 64 - from % 64;
  }
  return to;
}

// --- Entity -------------------------------------------------------------------------------------

void UmRx::open(const AssemblyPools& pools, const RlcConfig& config) noexcept {
  reset();
  pools_ = pools;
  config_ = config;
}

void UmRx::reset() noexcept {
  delivered_.remove(rx_next_reassembly_, rx_next_highest_);
  while (!held_.empty()) {
    drop(held_.end() - 1);
  }
  reassembly_.stop();
  rx_next_reassembly_ = rx_next_highest_ = kFirst;
}

UmRxState UmRx::state() const noexcept {
  const auto sn = [this](uint64_t count) { return static_cast<uint32_t>(count) & sn_mask(); };
  return {.rx_next_reassembly = sn(rx_next_reassembly_),
          .rx_next_highest = sn(rx_next_highest_),
          .rx_timer_trigger = sn(rx_timer_trigger_),
          .reassembly_running = reassembly_.running()};
}

// --- SDUs in parts ------------------------------------------------------------------------------

UmRx::Held* UmRx::find_held(uint64_t count) noexcept {
  return std::partition_point(held_.begin(), held_.end(),
                              [=](const Held& held) { return held.count < count; });
}

void UmRx::drop(Held* held) noexcept {
  assemblies_[held->assembly].clear();
  free_assemblies_ |= uint64_t{1} << held->assembly;
  std::copy(held + 1, held_.end(), held);
  held_.pop_back();
}

void UmRx::give_up_before(uint64_t count) noexcept {
  const uint64_t next = delivered_.first_missing(count, rx_next_highest_);
  delivered_.remove(rx_next_reassembly_, std::min(next, rx_next_highest_));
  rx_next_reassembly_ = std::max(count, next);
  Held* const behind = find_held(rx_next_reassembly_);
  for (Held* held = held_.begin(); held != behind; ++held) {
    assemblies_[held->assembly].clear();
    free_assemblies_ |= uint64_t{1} << held->assembly;
  }
  std::copy(behind, held_.end(), held_.begin());
  held_.resize(static_cast<size_t>(held_.end() - behind));
}

bool UmRx::push_out_oldest(uint64_t count, uint32_t bytes) noexcept {
  for (const Held& held : held_) {
    if (held.count >= count) {
      return false;
    }
    if (is_block_for(held.block_bytes, bytes)) {
      give_up_before(held.count + 1);
      return true;
    }
  }
  return false;
}

Result UmRx::store(uint64_t count, std::span<const uint8_t> data,
                   const UmdHeader& header) noexcept {
  const uint32_t needed = header.so + static_cast<uint32_t>(data.size());
  for (;;) {
    Held* held = find_held(count);
    const bool is_new = held == held_.end() || held->count != count;
    if (is_new && held_.full()) {
      if (held_[0].count > count) {
        return Result::NoBlock;
      }
      give_up_before(held_[0].count + 1);
      continue;
    }
    if (is_new) {
      const auto assembly = static_cast<uint32_t>(std::countr_zero(free_assemblies_));
      free_assemblies_ &= free_assemblies_ - 1;
      held_.resize(held_.size() + 1);
      std::copy_backward(held, held_.end() - 1, held_.end());
      *held = {.count = count, .assembly = assembly, .block_bytes = 0};
    }
    SduAssembly& assembly = assemblies_[held->assembly];
    const Result result = assembly.add(pools_, header.so, data, header.last);
    if (result == Result::Taken || result == Result::Complete) {
      assembly.commit();
      held->block_bytes = assembly.capacity();
      return result;
    }
    if (is_new) {
      drop(held);
    }
    if (result != Result::NoBlock || !push_out_oldest(count, needed)) {
      return result;
    }
  }
}

// --- 5.2.2.2 ------------------------------------------------------------------------------------

void UmRx::on_pdu(const BufferView& pdu, const UmdHeader& header, SlotPoint slot,
                  const BearerId& bearer, IRlcSink& sink) noexcept {
  const std::span<const uint8_t> data = pdu.bytes().subspan(header.size_bytes);
  const auto deliver = [&](const BufferRef& sdu) {
    if (!sink.on_sdu({.bearer = bearer, .sdu = sdu, .barrier = false})) {
      BufferPtr::adopt(sdu);
    }
  };
  if (header.first && header.last) {
    deliver(pdu.subview(header.size_bytes, static_cast<uint32_t>(data.size())).share());
    return;
  }

  const uint64_t base = rx_next_highest_ - window();
  const uint64_t count = base + ((header.sn - static_cast<uint32_t>(base)) & sn_mask());
  if (count < rx_next_reassembly_ || (count < rx_next_highest_ && delivered_.contains(count))) {
    return;
  }
  const Result result = store(count, data, header);
  if (result == Result::Complete) {
    Held* const held = find_held(count);
    deliver(assemblies_[held->assembly].sdu());
    drop(held);
    delivered_.add(count);
    if (count == rx_next_reassembly_) {
      give_up_before(count);  // there is nothing before it any more
    }
  } else if (result == Result::Taken && count >= rx_next_highest_) {
    if (const uint64_t lowest = count + 1 - window(); rx_next_reassembly_ < lowest) {
      give_up_before(lowest);
    }
    rx_next_highest_ = count + 1;
  }

  // In counts, a trigger that has left the window is one before RX_Next_Reassembly.
  if (reassembly_.running() &&
      (rx_timer_trigger_ <= rx_next_reassembly_ || !is_something_missing())) {
    reassembly_.stop();
  }
  if (!reassembly_.running()) {
    start_reassembly(slot);
  }
}

void UmRx::tick(SlotPoint slot) noexcept {
  if (reassembly_.expired(slot)) {
    give_up_before(rx_timer_trigger_);
    start_reassembly(slot);
  }
}

// Whether a byte is missing before the last one that has arrived. If the last SDU is the only one
// that is not complete, it is the one in held_.
bool UmRx::is_something_missing() const noexcept {
  const uint64_t ahead = rx_next_highest_ - rx_next_reassembly_;
  return ahead > 1 || (ahead == 1 && assemblies_[held_[0].assembly].has_gap());
}

void UmRx::start_reassembly(SlotPoint slot) noexcept {
  if (is_something_missing()) {
    reassembly_.start(slot, config_.t_reassembly_ms);
    rx_timer_trigger_ = rx_next_highest_;
  }
}

}  // namespace gstack::ran::rlc
