#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "common/buffer/buffer_ptr.h"
#include "common/buffer/pool.h"
#include "common/rt/rt_path.h"

namespace gstack::ran::pdcp {

// The two packet pools of a thread (ran-protocols.md 9.1). The window of a buffer has the size
// asked for.
class PacketPools {
 public:
  PacketPools(BufferPool& small, BufferPool& large) noexcept : pools_{&small, &large} {}

  // An empty pointer if there is no block.
  GSTACK_RT BufferPtr acquire(size_t size) noexcept;
  GSTACK_RT BufferPtr copy(std::span<const uint8_t> bytes) noexcept;
  bool owns(const BufferBlock* block) const noexcept {
    return block->pool == pools_[0] || block->pool == pools_[1];
  }
  bool is_large(const BufferBlock* block) const noexcept { return block->pool == pools_[1]; }

 private:
  std::array<BufferPool*, 2> pools_;
};

}  // namespace gstack::ran::pdcp
