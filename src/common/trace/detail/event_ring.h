#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>

#include "common/buffer/detail/sync.h"
#include "common/rt/rt_path.h"
#include "common/types.h"

namespace gstack::trace::detail {

struct Event {
  uint64_t ticks;  // arch::ticks()
  uint32_t slot, arg;
  uint16_t id;
  uint8_t phase;
};

// The last events of one thread. The owner overwrites the oldest one and never waits; one reader at
// a time copies the ring meanwhile and leaves out what was overwritten under its hands.
//
// Sync: common/buffer/detail/sync.h. The tests explore this source under a weak memory model.
template <class Sync>
class EventRing {
 public:
  using Word = typename Sync::template Atomic<uint64_t>;
  static constexpr size_t kWordsPerEvent = 3;

  // The size is a multiple of kWordsPerEvent; the memory belongs to the caller.
  explicit EventRing(std::span<Word> words) noexcept
      : words_(words.data()), size_(words.size()), written_(0) {}

  size_t capacity() const noexcept { return size_ / kWordsPerEvent; }

  // Owner only.
  GSTACK_RT void write(uint64_t ticks, uint64_t header, uint64_t payload) noexcept {
    const size_t at = next_;
    Word* const event = words_ + at;
    // release: whoever sees a word of this event also sees the count of the events before it, and
    // knows from it that the event that was here is gone.
    event[0].store(ticks, std::memory_order_release);
    event[1].store(header, std::memory_order_release);
    event[2].store(payload, std::memory_order_release);
    next_ = at + kWordsPerEvent == size_ ? 0 : at + kWordsPerEvent;
    // relaxed: only this thread writes the count.
    const uint64_t written = written_.load(std::memory_order_relaxed);
    // release: the event is complete.
    written_.store(written + 1, std::memory_order_release);
  }

  // Copies the events since `oldest_ticks`, newest first, and returns their number.
  size_t copy_newest(std::span<Event> out, uint64_t oldest_ticks) const noexcept {
    const uint64_t written = written_.load(std::memory_order_acquire);
    const size_t available = std::min({static_cast<size_t>(written), capacity(), out.size()});
    size_t copied = 0;
    for (; copied < available; ++copied) {
      const size_t at = static_cast<size_t>((written - 1 - copied) % capacity()) * kWordsPerEvent;
      // acquire: see write().
      const uint64_t ticks = words_[at].load(std::memory_order_acquire);
      const uint64_t header = words_[at + 1].load(std::memory_order_acquire);
      const uint64_t payload = words_[at + 2].load(std::memory_order_acquire);
      if (ticks < oldest_ticks) {
        break;
      }
      out[copied] = unpack(ticks, header, payload);
    }
    // relaxed: the loads above already order it. Event i is safe as long as the owner has not
    // begun event i + capacity, which it does when the count has reached i + capacity.
    const uint64_t overwritten = written_.load(std::memory_order_relaxed) - written;
    const uint64_t safe = overwritten < capacity() ? capacity() - overwritten - 1 : 0;
    return std::min(copied, static_cast<size_t>(safe));
  }

  static constexpr uint64_t pack_header(uint16_t id, uint8_t phase, uint32_t slot) noexcept {
    return uint64_t{slot} << 32 | uint64_t{phase} << 16 | id;
  }

 private:
  static constexpr Event unpack(uint64_t ticks, uint64_t header, uint64_t payload) noexcept {
    return {ticks, static_cast<uint32_t>(header >> 32), static_cast<uint32_t>(payload),
            static_cast<uint16_t>(header), static_cast<uint8_t>(header >> 16)};
  }

  // One line for all: the reader comes only for a dump.
  alignas(kCacheLine) Word* words_;
  size_t size_;
  typename Sync::template Plain<size_t> next_{0};  // owner only
  typename Sync::template Atomic<uint64_t> written_;
};

}  // namespace gstack::trace::detail
