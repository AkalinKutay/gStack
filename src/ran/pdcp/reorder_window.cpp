#include "ran/pdcp/reorder_window.h"

#include <algorithm>
#include <bit>
#include <utility>

namespace gstack::ran::pdcp {
namespace {

constexpr uint32_t kSlots = ReorderPages::kSlots;

}  // namespace

ReorderPages::ReorderPages(size_t receivers, size_t shared_pages)
    : pages_(receivers * kOwnPages + shared_pages),
      free_(pages_.size()),
      n_free_(pages_.size()),
      reserved_(receivers * kOwnPages) {
  GSTACK_ASSERT(pages_.size() < kNone);
  for (size_t i = 0; i < free_.size(); ++i) {
    free_[i] = static_cast<uint16_t>(free_.size() - 1 - i);
  }
}

uint16_t ReorderPages::take(uint32_t held) noexcept {
  if (held < kOwnPages) {
    --reserved_;
  } else if (n_free_ <= reserved_) {
    return kNone;
  }
  return free_[--n_free_];
}

void ReorderPages::give(uint16_t page, uint32_t held) noexcept {
  if (held <= kOwnPages) {
    ++reserved_;
  }
  free_[n_free_++] = page;
}

void ReorderWindow::open(uint32_t range) noexcept {
  GSTACK_ASSERT(empty() && std::has_single_bit(range) && range >= kSlots &&
                range <= kMaxPages * kSlots);
  mask_ = range - 1;
}

bool ReorderWindow::insert(uint32_t count, BufferPtr& sdu) noexcept {
  uint16_t& page = page_of(count);
  if (page == kNoPage) {
    page = pages_.take(held_);
    if (page == kNoPage) {
      return false;
    }
    ++held_;
  }
  ReorderPages::Page& slots = pages_[page];
  const uint32_t slot = count % kSlots;
  slots.used[slot / 64] |= uint64_t{1} << (slot % 64);
  slots.sdus[slot] = std::move(sdu);
  return true;
}

uint64_t ReorderWindow::word_of(uint32_t count) const noexcept {
  const uint16_t page = page_of(count);
  return page != kNoPage ? pages_[page].used[count % kSlots / 64] : 0;
}

bool ReorderWindow::contains(uint32_t count) const noexcept {
  return (word_of(count) >> (count % 64) & 1) != 0;
}

BufferPtr ReorderWindow::take(uint32_t count) noexcept {
  if (!contains(count)) {
    return {};
  }
  uint16_t& page = page_of(count);
  ReorderPages::Page& slots = pages_[page];
  const uint32_t slot = count % kSlots;
  BufferPtr sdu = std::move(slots.sdus[slot]);
  slots.used[slot / 64] &= ~(uint64_t{1} << (slot % 64));
  if (std::all_of(slots.used.begin(), slots.used.end(), [](uint64_t word) { return word == 0; })) {
    pages_.give(page, held_);
    --held_;
    page = kNoPage;
  }
  return sdu;
}

uint32_t ReorderWindow::find(uint32_t from, uint32_t end) const noexcept {
  uint64_t at = from;  // a step beyond the last COUNT must not wrap
  while (at < end) {
    const auto count = static_cast<uint32_t>(at);
    if (page_of(count) == kNoPage) {
      at += kSlots - count % kSlots;
      continue;
    }
    const uint64_t word = word_of(count) >> (count % 64);
    if (word != 0) {
      at += static_cast<uint32_t>(std::countr_zero(word));
      break;
    }
    at += 64 - count % 64;
  }
  return static_cast<uint32_t>(std::min(at, uint64_t{end}));
}

uint32_t ReorderWindow::find_gap(uint32_t from, uint32_t end) const noexcept {
  uint64_t at = from;
  while (at < end) {
    const auto count = static_cast<uint32_t>(at);
    const uint64_t missing = ~word_of(count) >> (count % 64);
    if (missing != 0) {
      at += static_cast<uint32_t>(std::countr_zero(missing));
      break;
    }
    at += 64 - count % 64;
  }
  return static_cast<uint32_t>(std::min(at, uint64_t{end}));
}

uint64_t ReorderWindow::presence(uint32_t from) const noexcept {
  const uint32_t shift = from % 64;
  const uint64_t low = word_of(from) >> shift;
  return shift == 0 ? low : low | word_of(from + 64 - shift) << (64 - shift);
}

bool HeldBlocks::hold(const BufferBlock* block, bool urgent) noexcept {
  // The newest entry first: the SDUs of a transport block come one after the other.
  for (size_t i = entries_.size(); i-- > 0;) {
    if (entries_[i].block == block) {
      ++entries_[i].sdus;
      return true;
    }
  }
  if (entries_.size() >= (urgent ? kUrgentMax : kMax)) {
    return false;
  }
  entries_.push_back({.block = block, .sdus = 1});
  return true;
}

void HeldBlocks::drop(const BufferBlock* block) noexcept {
  for (size_t i = 0; i < entries_.size(); ++i) {
    if (entries_[i].block == block) {
      if (--entries_[i].sdus == 0) {
        entries_.erase_unordered(i);
      }
      return;
    }
  }
  fatal(__FILE__, __LINE__, "the block is not held");
}

}  // namespace gstack::ran::pdcp
