#pragma once

// Primitives below the lock-free cores of buffer/. The cores take them as the template parameter
// `Sync`: tests/common/buffer replaces them with a weak memory model and explores the same source.

#include <string.h>  // explicit_bzero

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <type_traits>

#include "common/types.h"

namespace gstack::detail {

// Element storage of a ring. Zeroed at construction: the first push must not take a page fault.
template <class T>
class RingSlot {
 public:
  // launder(): g++ 13 derives the address from the first member of the ring, an atomic index, and
  // takes the write for one behind that member.
  void write(const T& value) noexcept { std::memcpy(std::launder(bytes_), &value, sizeof(T)); }
  void read(T& value) const noexcept { std::memcpy(&value, bytes_, sizeof(T)); }
  // The compiler may drop a memset() that nobody reads.
  void wipe() noexcept { ::explicit_bzero(bytes_, sizeof(bytes_)); }

 private:
  alignas(T) std::byte bytes_[sizeof(T)]{};
};

struct StdSync {
  template <class T>
  using Atomic = std::atomic<T>;
  // Touched by one thread at a time; the atomics around it order the hand-over.
  template <class T>
  using Plain = T;
  template <class T>
  using Slot = RingSlot<T>;

  static void prefetch_for_write(const void* p) noexcept { __builtin_prefetch(p, 1); }

  // The futex is the upper half of the word.
  static void futex_wake_all(std::atomic<uint64_t>& word) noexcept;
  // Sleeps while the upper half equals `expected`; may return early. false: CLOCK_MONOTONIC reached
  // *deadline_ns.
  static bool futex_wait(std::atomic<uint64_t>& word, uint32_t expected,
                         const int64_t* deadline_ns) noexcept;
};

}  // namespace gstack::detail
