#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include "common/buffer/buffer_ptr.h"
#include "common/buffer/pool.h"
#include "common/types.h"

namespace gstack::ran {

// A pool with its memory, for the thread of the test.
class TestPool {
 public:
  TestPool(const char* name, uint32_t block_bytes, uint32_t count)
      : count_(count),
        memory_(BufferPool::required_bytes(block_bytes, count)),
        pool_(std::move(BufferPool::create(name, block_bytes, count, memory_).value())) {
    pool_->bind_owner();
  }
  BufferPool& operator*() { return *pool_; }
  BufferPool* operator->() { return pool_.get(); }
  // Blocks that can be taken now; they go back at once.
  size_t free_blocks() {
    std::vector<BufferPtr> taken;
    for (BufferPtr block = pool_->try_acquire(); block; block = pool_->try_acquire()) {
      taken.push_back(std::move(block));
    }
    return taken.size();
  }
  size_t used_blocks() { return count_ - free_blocks(); }

 private:
  const size_t count_;
  AlignedVector<std::byte> memory_;
  std::unique_ptr<BufferPool> pool_;
};

}  // namespace gstack::ran
