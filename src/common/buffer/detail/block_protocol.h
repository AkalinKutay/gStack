#pragma once

#include <atomic>
#include <cstdint>

#include "common/types.h"

namespace gstack::detail {

// Reference count of a block. Block has the members `refs` (atomic uint32_t) and `next`.

template <class Block>
void add_ref(Block& block) noexcept {
  // relaxed: the caller holds a right, so the block cannot be reused meanwhile, and the new right
  // reaches another thread only through a release/acquire hand-over (a ring).
  block.refs.fetch_add(1, std::memory_order_relaxed);
}

// Returns the count before the drop: 1 means the caller must return the block, 0 is a double drop.
template <class Block>
[[nodiscard]] uint32_t drop_ref(Block& block) noexcept {
  // release: this holder's accesses end before the block is reused.
  // acquire: the last holder sees the end of all others and passes it on with the block.
  return block.refs.fetch_sub(1, std::memory_order_acq_rel);
}

// Free blocks of a pool: a private list of the owner and a stack where other threads return blocks.
// The stack is only ever taken as a whole, so a block that comes back in between (ABA) is harmless.
template <class Block, class Sync>
class FreeBlocks {
 public:
  // Owner only. The block comes with one right.
  [[nodiscard]] Block* take() noexcept {
    if (local_ == nullptr) {
      // relaxed: nullptr only means "empty", nothing is read through it. Spares an exhausted pool
      // the exchange, which would pull the line away from the threads returning blocks.
      if (returned_.load(std::memory_order_relaxed) == nullptr) {
        return nullptr;
      }
      // acquire: pairs with the release in put_returned; `next` and the former holders' accesses of
      // every block in the chain are complete. The pushes form one release sequence.
      local_ = returned_.exchange(nullptr, std::memory_order_acquire);
    }
    Block* const block = local_;
    Block* const next = block->next;
    local_ = next;
    Sync::prefetch_for_write(next);  // the CPU that returned it still owns the header line
    // relaxed: nobody else can reach the block until it is handed over with release.
    block->refs.store(1, std::memory_order_relaxed);
    return block;
  }

  // Owner only.
  void put_local(Block* block) noexcept {
    block->next = local_;
    local_ = block;
  }

  // Any thread.
  void put_returned(Block* block) noexcept {
    // relaxed: the pointer is only stored, never followed, here.
    Block* head = returned_.load(std::memory_order_relaxed);
    do {
      block->next = head;
      // release: `next` and all accesses to the block become visible to the owner's exchange.
      // relaxed on failure: `head` is again only stored.
    } while (!returned_.compare_exchange_weak(head, block, std::memory_order_release,
                                              std::memory_order_relaxed));
  }

 private:
  // The owner's list changes on every take, the stack on every return: separate lines.
  alignas(kCacheLine) typename Sync::template Plain<Block*> local_{nullptr};
  alignas(kCacheLine) typename Sync::template Atomic<Block*> returned_{nullptr};
};

}  // namespace gstack::detail
