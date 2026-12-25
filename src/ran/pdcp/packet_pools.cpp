#include "ran/pdcp/packet_pools.h"

#include <algorithm>

namespace gstack::ran::pdcp {

BufferPtr PacketPools::acquire(size_t size) noexcept {
  for (BufferPool* pool : pools_) {
    BufferPtr buffer = pool->try_acquire();
    if (buffer && buffer.bytes().size() >= size) {
      buffer.set_window(0, static_cast<uint32_t>(size));
      return buffer;
    }
  }
  return {};
}

BufferPtr PacketPools::copy(std::span<const uint8_t> bytes) noexcept {
  BufferPtr buffer = acquire(bytes.size());
  if (buffer) {
    std::copy(bytes.begin(), bytes.end(), buffer.bytes().begin());
  }
  return buffer;
}

}  // namespace gstack::ran::pdcp
