#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

#include "common/result.h"

namespace gstack {

enum class PageSize : uint8_t { k4K, k2M };  // page_size in configs/host/<machine>.yaml

// Anonymous memory that is mapped, touched and locked before the real-time threads start
// (platform.md 4.1). Aligned to the page size; the size is rounded up to a multiple of it.
// Without free 2 MB pages it falls back to 4 KB pages, and without the right to lock it stays
// unlocked; both print a warning.
class MappedRegion {
 public:
  static Result<MappedRegion> create(size_t bytes, PageSize page_size);

  MappedRegion(MappedRegion&& other) noexcept;
  MappedRegion& operator=(MappedRegion&& other) noexcept;
  ~MappedRegion();

  std::span<std::byte> bytes() noexcept { return bytes_; }

 private:
  explicit MappedRegion(std::span<std::byte> bytes) noexcept : bytes_(bytes) {}

  std::span<std::byte> bytes_;
};

}  // namespace gstack
