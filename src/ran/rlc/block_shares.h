#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>

#include "common/buffer/buffer_ptr.h"
#include "common/buffer/pool.h"
#include "common/rt/rt_path.h"
#include "ran/api/types.h"

namespace gstack::ran::rlc {

// Blocks for the UL SDUs that come in parts, shared out among the UEs (ran-protocols.md 3.5). AM
// has no discard on the receiving side (TS 38.322 V17.4.0 5.2.3.2, 5.4), so a UE that never sends
// the rest keeps its blocks. Half of them is therefore set aside, the same part for every UE; the
// other half is for whoever comes first, and nobody has more than half of all.
//
// An SDU that is complete leaves the share, but its block comes back only when PDCP is done with
// it. The pool has more blocks for that.
class BlockShares {
 public:
  // A block and the place it takes in the share of its UE. Rights that others have to the buffer do
  // not count.
  class Block {
   public:
    Block() noexcept = default;
    GSTACK_RT Block(Block&&) noexcept = default;
    GSTACK_RT Block& operator=(Block&& other) noexcept {
      reset();
      buffer_ = std::move(other.buffer_);
      shares_ = other.shares_;
      ue_ = other.ue_;
      return *this;
    }
    GSTACK_RT ~Block() { reset(); }

    GSTACK_RT void reset() noexcept {
      if (buffer_) {
        buffer_.reset();
        shares_->put_back(ue_);
      }
    }
    explicit operator bool() const noexcept { return static_cast<bool>(buffer_); }
    GSTACK_RT const BufferPtr& buffer() const noexcept { return buffer_; }

   private:
    friend class BlockShares;
    Block(BufferPtr buffer, BlockShares& shares, UeIndex ue) noexcept
        : buffer_(std::move(buffer)), shares_(&shares), ue_(ue) {}

    BufferPtr buffer_;
    BlockShares* shares_ = nullptr;
    UeIndex ue_{};
  };

  // blocks: how many of the pool are shared out.
  BlockShares(BufferPool& pool, uint32_t blocks) noexcept
      : pool_(pool),
        max_held_((blocks + 1) / 2),
        set_aside_(blocks / 2 / kUes),
        n_common_(blocks - set_aside_ * kUes) {}
  BlockShares(const BlockShares&) = delete;
  BlockShares& operator=(const BlockShares&) = delete;

  // Empty if the UE has its share or no block is free.
  GSTACK_RT Block try_acquire(UeIndex ue) noexcept {
    uint32_t& held = held_[static_cast<size_t>(ue)];
    const bool common = held >= set_aside_;
    if (held >= max_held_ || (common && n_common_ == 0)) {
      return {};
    }
    BufferPtr buffer = pool_.try_acquire();
    if (!buffer) {
      return {};
    }
    ++held;
    n_common_ -= common ? 1U : 0U;
    return {std::move(buffer), *this, ue};
  }

 private:
  static constexpr uint32_t kUes = kMaxUe;

  GSTACK_RT void put_back(UeIndex ue) noexcept {
    const uint32_t held = --held_[static_cast<size_t>(ue)];
    n_common_ += held >= set_aside_ ? 1U : 0U;
  }

  BufferPool& pool_;
  const uint32_t max_held_, set_aside_;  // by a UE, for each UE
  uint32_t n_common_;                    // not taken of the common half
  std::array<uint32_t, kMaxUe> held_{};
};

}  // namespace gstack::ran::rlc
