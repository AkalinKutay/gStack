#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>

#include "common/buffer/buffer_ptr.h"
#include "common/buffer/detail/block_protocol.h"
#include "common/buffer/detail/sync.h"
#include "common/result.h"
#include "common/rt/rt_path.h"
#include "common/types.h"

namespace gstack {

// Fixed number of equal blocks in memory supplied by the caller (platform.md 4.1). One thread, the
// owner, takes blocks; any thread returns them. Nothing is allocated after create().
class BufferPool {
 public:
  // Bytes create() needs; the maximum of size_t if they cannot be represented.
  static size_t required_bytes(uint32_t block_bytes, uint32_t count) noexcept;

  // memory: aligned to kCacheLine; belongs to the caller and outlives the pool.
  static Result<std::unique_ptr<BufferPool>> create(std::string_view name, uint32_t block_bytes,
                                                    uint32_t count, std::span<std::byte> memory);

  BufferPool(const BufferPool&) = delete;
  BufferPool& operator=(const BufferPool&) = delete;
  // Every right must have been dropped; a missing block is fatal.
  ~BufferPool();

  // The whole region given to create(), for registration with a device.
  std::span<std::byte> memory() const noexcept { return memory_; }

  // Called once by the thread that will take blocks, before its first try_acquire().
  GSTACK_RT void bind_owner() noexcept;

  // Owner only. The window is the whole payload. Empty if no block is free.
  [[nodiscard]] GSTACK_RT BufferPtr try_acquire() noexcept;

  // Any thread; called by whoever dropped the last right.
  GSTACK_RT void give_back(BufferBlock* block) noexcept;

 private:
  BufferPool(std::string_view name, uint32_t block_bytes, uint32_t count,
             std::span<std::byte> memory);

  // Read by every thread that returns a block, written only during setup.
  std::atomic<uint32_t> owner_{0};  // token of the owner thread, 0: none yet
  uint32_t count_;
  std::span<std::byte> memory_;
  std::string name_;

  detail::FreeBlocks<BufferBlock, detail::StdSync> free_;  // on cache lines of its own
};

}  // namespace gstack
