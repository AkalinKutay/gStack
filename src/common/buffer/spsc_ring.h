#pragma once

#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <type_traits>

#include "common/buffer/detail/sync.h"
#include "common/rt/rt_path.h"
#include "common/types.h"

namespace gstack {
namespace detail {

template <class T, size_t N, class Sync>
class SpscCore {
  static_assert(std::has_single_bit(N));
  static_assert(std::is_trivially_copyable_v<T>);

 public:
  [[nodiscard]] bool try_push(const T& value) noexcept {
    // relaxed: only this thread writes tail_.
    const uint64_t tail = tail_.load(std::memory_order_relaxed);
    if (tail - head_seen_ == N) {
      // acquire: pairs with the release in try_pop; the consumer has finished reading the slot.
      head_seen_ = head_.load(std::memory_order_acquire);
      if (tail - head_seen_ == N) {
        return false;
      }
    }
    slots_[tail & (N - 1)].write(value);
    // release: whoever sees the new index also sees the slot, and everything written before it.
    tail_.store(tail + 1, std::memory_order_release);
    return true;
  }

  [[nodiscard]] size_t free_slots() const noexcept {
    const uint64_t tail = tail_.load(std::memory_order_relaxed);  // relaxed: own index
    if (tail != head_seen_) {
      // acquire: the pushes this result promises skip their own load of head_.
      head_seen_ = head_.load(std::memory_order_acquire);
    }
    return N - (tail - head_seen_);
  }

  [[nodiscard]] bool try_peek(T& value) noexcept {
    const uint64_t head = head_.load(std::memory_order_relaxed);  // relaxed: own index
    if (!is_filled(head)) {
      return false;
    }
    slots_[head & (N - 1)].read(value);
    return true;
  }

  template <bool kWipe>
  [[nodiscard]] bool pop(T& value) noexcept {
    // relaxed: only this thread writes head_.
    const uint64_t head = head_.load(std::memory_order_relaxed);
    if (!is_filled(head)) {
      return false;
    }
    auto& slot = slots_[head & (N - 1)];
    slot.read(value);
    if constexpr (kWipe) {
      slot.wipe();
    }
    // release: the accesses above finish before the producer may overwrite the slot.
    head_.store(head + 1, std::memory_order_release);
    return true;
  }

  [[nodiscard]] bool try_pop(T& value) noexcept { return pop<false>(value); }
  [[nodiscard]] bool try_pop_wiped(T& value) noexcept { return pop<true>(value); }

  [[nodiscard]] size_t size() const noexcept {
    const uint64_t head = head_.load(std::memory_order_relaxed);  // relaxed: own index
    if (tail_seen_ - head != N) {
      // acquire: the pops this result promises skip their own load of tail_.
      tail_seen_ = tail_.load(std::memory_order_acquire);
    }
    return tail_seen_ - head;
  }

 private:
  // Consumer: whether the slot at its own index holds an item.
  [[nodiscard]] bool is_filled(uint64_t head) noexcept {
    if (tail_seen_ == head) {
      // acquire: pairs with the release in try_push; the slot is completely written.
      tail_seen_ = tail_.load(std::memory_order_acquire);
    }
    return tail_seen_ != head;
  }

  // The 64-bit indices never wrap, so their difference tells empty from full without a spare slot.
  // One line per writing thread: each side keeps its copy of the other index next to its own.
  alignas(kCacheLine) typename Sync::template Atomic<uint64_t> tail_{0};
  mutable typename Sync::template Plain<uint64_t> head_seen_{0};
  alignas(kCacheLine) typename Sync::template Atomic<uint64_t> head_{0};
  mutable typename Sync::template Plain<uint64_t> tail_seen_{0};
  alignas(kCacheLine) typename Sync::template Slot<T> slots_[N];
};

}  // namespace detail

// Wait-free queue between one producer and one consumer thread (platform.md 4.2). All N slots are
// usable. A full ring is an error of the design, not a reason to wait.
template <class T, size_t N>
class SpscRing {
 public:
  SpscRing() noexcept = default;
  SpscRing(const SpscRing&) = delete;
  SpscRing& operator=(const SpscRing&) = delete;

  // Producer only.
  [[nodiscard]] GSTACK_RT bool try_push(const T& value) noexcept { return core_.try_push(value); }
  // Producer only: at least this many try_push calls succeed.
  [[nodiscard]] GSTACK_RT size_t free_slots() const noexcept { return core_.free_slots(); }
  // Consumer only: the item that try_pop() takes next. For items that stand for memory beside the
  // ring: the producer may use that again once the item is gone, so it is popped after the last
  // access.
  [[nodiscard]] GSTACK_RT bool try_peek(T& value) noexcept { return core_.try_peek(value); }
  // Consumer only.
  [[nodiscard]] GSTACK_RT bool try_pop(T& value) noexcept { return core_.try_pop(value); }
  // Consumer only. For messages with keys: the slot is zero before the producer gets it back.
  [[nodiscard]] GSTACK_RT bool try_pop_wiped(T& value) noexcept {
    return core_.try_pop_wiped(value);
  }
  // Consumer only: at least this many try_pop calls succeed.
  [[nodiscard]] GSTACK_RT size_t size() const noexcept { return core_.size(); }

 private:
  detail::SpscCore<T, N, detail::StdSync> core_;
};

}  // namespace gstack
