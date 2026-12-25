#pragma once

#include <atomic>
#include <cstdint>
#include <span>
#include <type_traits>
#include <utility>

#include "common/buffer/detail/block_protocol.h"
#include "common/rt/rt_path.h"
#include "common/types.h"

namespace gstack {

class BufferPool;

// Header of a block; the payload follows. It fills one cache line, so a counter written by a CPU
// never shares a line with payload written by the GPU (orin-nx.md 4.2).
struct alignas(kCacheLine) BufferBlock {
  std::atomic<uint32_t> refs;
  uint32_t capacity;  // payload bytes
  BufferPool* pool;
  BufferBlock* next;                 // free list and return stack
  std::atomic<uint32_t> generation;  // + 1 in every try_acquire; only the pool's owner writes it

  uint8_t* data() noexcept { return reinterpret_cast<uint8_t*>(this + 1); }
};
static_assert(sizeof(BufferBlock) == kCacheLine);

// One right to a block, as rings carry it (phy.md 6.1). Comes from share() or release() and goes to
// BufferPtr::adopt() exactly once.
struct BufferRef {
  BufferBlock* block;
  uint32_t offset, len;
#if GSTACK_BUFFER_CHECK
  uint32_t generation;  // of the block when the right was created
#endif
};
static_assert(std::is_trivially_copyable_v<BufferRef>);
static_assert(sizeof(BufferRef) == (GSTACK_BUFFER_CHECK ? 24 : 16));

namespace detail {

void give_back(BufferBlock* block) noexcept;

// Catches the use of a right that was dropped before. The counter alone cannot: once the block has
// a new holder, a stale right looks valid.
inline void check_right([[maybe_unused]] const BufferRef& ref) noexcept {
#if GSTACK_BUFFER_CHECK
  // relaxed: a valid right was handed over with release/acquire, so its holder sees the values of
  // the acquisition it belongs to. For a stale right any newer value is a hit.
  GSTACK_ASSERT(ref.block->refs.load(std::memory_order_relaxed) != 0 && "right was dropped");
  GSTACK_ASSERT(ref.block->generation.load(std::memory_order_relaxed) == ref.generation &&
                "right was dropped");
#endif
}

inline void add_right(const BufferRef& ref) noexcept {
  check_right(ref);
  add_ref(*ref.block);
}

inline void drop_right(const BufferRef& ref) noexcept {
  check_right(ref);
  const uint32_t before = drop_ref(*ref.block);
  GSTACK_ASSERT(before != 0 && "right dropped twice");
  if (before == 1) {
    give_back(ref.block);
  }
}

// Narrows ref to a part of its window.
inline BufferRef part_of(BufferRef ref, uint32_t offset, uint32_t len) noexcept {
  GSTACK_ASSERT(offset <= ref.len && len <= ref.len - offset);
  ref.offset += offset;
  ref.len = len;
  return ref;
}

}  // namespace detail

// Owner of one right. The window is the valid range inside the block's payload.
class BufferPtr {
 public:
  BufferPtr() noexcept = default;
  GSTACK_RT BufferPtr(BufferPtr&& other) noexcept : ref_(other.release()) {}
  GSTACK_RT BufferPtr& operator=(BufferPtr&& other) noexcept {
    BufferPtr old(std::move(*this));
    ref_ = other.release();
    return *this;
  }
  GSTACK_RT ~BufferPtr() { reset(); }

  // Takes over a right; a ref without block gives an empty pointer.
  GSTACK_RT static BufferPtr adopt(BufferRef ref) noexcept {
    if (ref.block != nullptr) {
      detail::check_right(ref);
    }
    BufferPtr ptr;
    ptr.ref_ = ref;
    return ptr;
  }

  // One more right for somebody else.
  [[nodiscard]] GSTACK_RT BufferRef share() const noexcept {
    GSTACK_ASSERT(ref_.block != nullptr);
    detail::add_right(ref_);
    return ref_;
  }
  // Gives this pointer's right away and leaves it empty.
  [[nodiscard]] GSTACK_RT BufferRef release() noexcept { return std::exchange(ref_, BufferRef{}); }

  GSTACK_RT void reset() noexcept {
    if (ref_.block != nullptr) {
      detail::drop_right(release());
    }
  }

  // offset counts from the start of the payload, not from the current window.
  GSTACK_RT void set_window(uint32_t offset, uint32_t len) noexcept {
    GSTACK_ASSERT(ref_.block != nullptr);
    GSTACK_ASSERT(offset <= ref_.block->capacity && len <= ref_.block->capacity - offset);
    ref_.offset = offset;
    ref_.len = len;
  }

  GSTACK_RT std::span<uint8_t> bytes() const noexcept {
    GSTACK_ASSERT(ref_.block != nullptr);
    detail::check_right(ref_);
    return {ref_.block->data() + ref_.offset, ref_.len};
  }

  explicit operator bool() const noexcept { return ref_.block != nullptr; }

  // Where the window lies, to look at only: the right stays here. offset() counts as in
  // set_window(); block() is a null pointer if this is empty.
  GSTACK_RT const BufferBlock* block() const noexcept { return ref_.block; }
  GSTACK_RT uint32_t offset() const noexcept { return ref_.offset; }

 private:
  BufferRef ref_{};
};

// Part of a block, e.g. one SDU of a transport block. Every copy holds a right of its own.
class BufferView {
 public:
  // offset counts from the start of base's window.
  GSTACK_RT BufferView(const BufferPtr& base, uint32_t offset, uint32_t len) noexcept
      : ref_(detail::part_of(base.share(), offset, len)) {}
  GSTACK_RT BufferView(const BufferView& other) noexcept : ref_(other.ref_) {
    detail::add_right(ref_);
  }
  GSTACK_RT BufferView& operator=(const BufferView& other) noexcept {
    detail::add_right(other.ref_);  // first, so that self-assignment does not free the block
    detail::drop_right(std::exchange(ref_, other.ref_));
    return *this;
  }
  GSTACK_RT ~BufferView() { detail::drop_right(ref_); }

  GSTACK_RT BufferView subview(uint32_t offset, uint32_t len) const noexcept {
    BufferView part(*this);
    part.ref_ = detail::part_of(part.ref_, offset, len);
    return part;
  }

  // One more right for somebody else, with the window of this view.
  [[nodiscard]] GSTACK_RT BufferRef share() const noexcept {
    detail::add_right(ref_);
    return ref_;
  }

  GSTACK_RT std::span<uint8_t> bytes() const noexcept {
    detail::check_right(ref_);
    return {ref_.block->data() + ref_.offset, ref_.len};
  }

 private:
  BufferRef ref_;
};

}  // namespace gstack
