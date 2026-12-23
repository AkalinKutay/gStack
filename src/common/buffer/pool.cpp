#include "common/buffer/pool.h"

#include <cstdio>
#include <limits>
#include <new>

namespace gstack {
namespace {

constexpr size_t block_stride(uint32_t block_bytes) noexcept {
  return sizeof(BufferBlock) + (size_t{block_bytes} + kCacheLine - 1) / kCacheLine * kCacheLine;
}

// Never reused, unlike pthread_t: a new thread cannot pass for an owner that has ended.
uint32_t this_thread_token() noexcept {
  static constinit std::atomic<uint32_t> last{0};
  static constinit thread_local uint32_t token = 0;
  if (token == 0) [[unlikely]] {
    token = last.fetch_add(1, std::memory_order_relaxed) + 1;  // relaxed: only uniqueness counts
  }
  return token;
}

}  // namespace

void detail::give_back(BufferBlock* block) noexcept { block->pool->give_back(block); }

size_t BufferPool::required_bytes(uint32_t block_bytes, uint32_t count) noexcept {
  size_t bytes = 0;
  if (__builtin_mul_overflow(block_stride(block_bytes), size_t{count}, &bytes)) {
    return std::numeric_limits<size_t>::max();
  }
  return bytes;
}

Result<std::unique_ptr<BufferPool>> BufferPool::create(std::string_view name, uint32_t block_bytes,
                                                       uint32_t count,
                                                       std::span<std::byte> memory) {
  const auto invalid = [name](const char* reason) {
    return Error{Errc::invalid_argument, "buffer pool " + std::string(name) + ": " + reason};
  };
  if (block_bytes == 0 || count == 0) {
    return invalid("block size and count must not be 0");
  }
  if (reinterpret_cast<uintptr_t>(memory.data()) % kCacheLine != 0) {
    return invalid("memory is not aligned to a cache line");
  }
  if (memory.size() < required_bytes(block_bytes, count)) {
    return invalid("memory is too small");
  }
  return std::unique_ptr<BufferPool>(new BufferPool(name, block_bytes, count, memory));
}

BufferPool::BufferPool(std::string_view name, uint32_t block_bytes, uint32_t count,
                       std::span<std::byte> memory)
    : count_(count), memory_(memory), name_(name) {
  const size_t stride = block_stride(block_bytes);
  for (size_t i = count; i-- > 0;) {  // backwards, so that the first block is taken first
    free_.put_local(new (memory.data() + i * stride) BufferBlock{0, block_bytes, this, nullptr, 0});
  }
}

BufferPool::~BufferPool() {
  uint32_t found = 0;
  while (found <= count_ && free_.take() != nullptr) {  // bounded: a double return makes a cycle
    ++found;
  }
  if (found != count_) {
    char text[160];
    std::snprintf(text, sizeof(text), "buffer pool %.64s destroyed with %u of %u blocks",
                  name_.c_str(), found, count_);
    fatal(__FILE__, __LINE__, text);
  }
}

void BufferPool::bind_owner() noexcept {
  // relaxed, here and below: a thread only asks whether the value is its own token, and that value
  // it wrote itself. Any other value, however old, means "not the owner".
  GSTACK_ASSERT(owner_.load(std::memory_order_relaxed) == 0 && "bind_owner() called twice");
  owner_.store(this_thread_token(), std::memory_order_relaxed);
}

BufferPtr BufferPool::try_acquire() noexcept {
  GSTACK_ASSERT(owner_.load(std::memory_order_relaxed) == this_thread_token());
  BufferBlock* const block = free_.take();
  if (block == nullptr) {
    return {};
  }
  // relaxed: the owner is the only writer; readers get the block by a release/acquire hand-over.
  const uint32_t generation = block->generation.load(std::memory_order_relaxed) + 1;
  block->generation.store(generation, std::memory_order_relaxed);
#if GSTACK_BUFFER_CHECK
  return BufferPtr::adopt({block, 0, block->capacity, generation});
#else
  return BufferPtr::adopt({block, 0, block->capacity});
#endif
}

void BufferPool::give_back(BufferBlock* block) noexcept {
  GSTACK_ASSERT(block->pool == this);
  if (owner_.load(std::memory_order_relaxed) == this_thread_token()) {
    free_.put_local(block);  // no atomic operation, and the block is reused while it is cached
  } else {
    free_.put_returned(block);
  }
}

}  // namespace gstack
