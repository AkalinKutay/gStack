#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "common/buffer/buffer_ptr.h"
#include "common/rt/rt_path.h"
#include "common/types.h"

namespace gstack::ran::pdcp {

// The slots of all reordering windows of one thread, 256 a page. An array for the 2^17 COUNTs of an
// 18-bit window would take gigabytes for all DRBs; what waits at a time is a few pages.
//
// Every receiver can always have kOwnPages, so a UE that leaves gaps on purpose cannot take the
// reordering away from the others.
class ReorderPages {
 public:
  static constexpr uint32_t kSlots = 256;
  static constexpr uint32_t kOwnPages = 2;  // the slots around RX_DELIV lie in up to two pages
  static constexpr uint16_t kNone = UINT16_MAX;

  struct Page {
    std::array<uint64_t, kSlots / 64> used{};
    std::array<BufferPtr, kSlots> sdus;
  };

  ReorderPages(size_t receivers, size_t shared_pages);

  // held: pages the window has already. kNone: there is none for it.
  GSTACK_RT uint16_t take(uint32_t held) noexcept;
  GSTACK_RT void give(uint16_t page, uint32_t held) noexcept;  // held: with this one
  GSTACK_RT Page& operator[](uint16_t page) noexcept { return pages_[page]; }

 private:
  std::vector<Page> pages_;
  std::vector<uint16_t> free_;
  size_t n_free_;
  size_t reserved_;  // free pages that are promised to receivers with less than kOwnPages
};

// The SDUs that wait for a missing one, or for their turn. Their COUNTs differ by less than the
// range of an SN: Window_Size before RX_DELIV and Window_Size after it.
class ReorderWindow {
 public:
  explicit ReorderWindow(ReorderPages& pages) noexcept : pages_(pages) { map_.fill(kNoPage); }

  // The window is empty. range: 2^12 or 2^18
  GSTACK_RT void open(uint32_t range) noexcept;

  // false: no page is free, and sdu is as it was.
  GSTACK_RT bool insert(uint32_t count, BufferPtr& sdu) noexcept;
  GSTACK_RT bool contains(uint32_t count) const noexcept;
  // An empty pointer if the SDU is not there.
  GSTACK_RT BufferPtr take(uint32_t count) noexcept;
  // The first COUNT from `from` on that is there, or that is not there; `end` if there is none
  // before it. end - from <= range
  GSTACK_RT uint32_t find(uint32_t from, uint32_t end) const noexcept;
  GSTACK_RT uint32_t find_gap(uint32_t from, uint32_t end) const noexcept;
  // Bit i: whether from + i is there. Only for COUNTs less than a range after the first SDU.
  GSTACK_RT uint64_t presence(uint32_t from) const noexcept;
  bool empty() const noexcept { return held_ == 0; }

 private:
  static constexpr uint16_t kNoPage = ReorderPages::kNone;
  static constexpr uint32_t kMaxPages = (1U << 18) / ReorderPages::kSlots;

  uint16_t& page_of(uint32_t count) noexcept {
    return map_[(count & mask_) / ReorderPages::kSlots];
  }
  uint16_t page_of(uint32_t count) const noexcept {
    return map_[(count & mask_) / ReorderPages::kSlots];
  }
  // The 64 slots around the COUNT
  uint64_t word_of(uint32_t count) const noexcept;

  ReorderPages& pages_;
  uint32_t mask_ = 0;  // range - 1
  uint32_t held_ = 0;  // pages
  std::array<uint16_t, kMaxPages> map_{};
};

// The blocks of other threads' pools that waiting SDUs keep from their owner. L1 needs its blocks
// back, so there is a limit for all DRBs together (ran-protocols.md 9.3).
class HeldBlocks {
 public:
  static constexpr size_t kMax = 128;
  // For SDUs that have to stay although there is no buffer to copy them. They wait for their turn
  // only, not for the UE.
  static constexpr size_t kUrgentMax = 192;

  // For one SDU in the block. false: too many others are held already.
  GSTACK_RT bool hold(const BufferBlock* block, bool urgent) noexcept;
  GSTACK_RT void drop(const BufferBlock* block) noexcept;
  size_t size() const noexcept { return entries_.size(); }

 private:
  struct Entry {
    const BufferBlock* block;
    uint32_t sdus;
  };
  StaticVector<Entry, kUrgentMax> entries_;
};

}  // namespace gstack::ran::pdcp
