#include "ran/rlc/sdu_assembly.h"

#include <algorithm>
#include <cstring>
#include <utility>

namespace gstack::ran::rlc {

SduAssembly::Result SduAssembly::add(const AssemblyPools& pools, uint32_t start,
                                     std::span<const uint8_t> data, bool last) noexcept {
  const uint32_t end = start + static_cast<uint32_t>(data.size());
  const uint32_t known_end = ranges_.empty() ? 0 : ranges_[ranges_.size() - 1].end;
  if (last ? (total_ != 0 && total_ != end) || known_end > end : total_ != 0 && end >= total_) {
    return Result::Contradicts;
  }

  // The ranges that overlap the segment or touch it
  size_t first = 0;
  while (first < ranges_.size() && ranges_[first].end < start) {
    ++first;
  }
  size_t behind = first;
  while (behind < ranges_.size() && ranges_[behind].start <= end) {
    ++behind;
  }
  Range merged{.start = start, .end = end};
  if (first != behind) {
    merged = {.start = std::min(start, ranges_[first].start),
              .end = std::max(end, ranges_[behind - 1].end)};
    if (behind == first + 1 && merged.start == ranges_[first].start &&
        merged.end == ranges_[first].end) {
      return Result::Known;
    }
  } else if (ranges_.full()) {
    return Result::TooManyGaps;
  }

  if (const Result reserved = reserve(pools, end); reserved != Result::Taken) {
    return reserved;
  }
  std::memcpy(block_.buffer().bytes().data() + start, data.data(), data.size());
  merged_ = merged;
  first_touched_ = first;
  behind_touched_ = behind;
  next_total_ = last ? end : total_;
  return merged.start == 0 && merged.end == next_total_ ? Result::Complete : Result::Taken;
}

void SduAssembly::commit() noexcept {
  const size_t n = ranges_.size();
  if (first_touched_ == behind_touched_) {
    ranges_.resize(n + 1);
    std::copy_backward(ranges_.begin() + first_touched_, ranges_.begin() + n, ranges_.end());
  } else {
    std::copy(ranges_.begin() + behind_touched_, ranges_.end(),
              ranges_.begin() + first_touched_ + 1);
    ranges_.resize(n - (behind_touched_ - first_touched_ - 1));
  }
  ranges_[first_touched_] = merged_;
  total_ = next_total_;
}

SduAssembly::Result SduAssembly::reserve(const AssemblyPools& pools, uint32_t bytes) noexcept {
  if (block_ && capacity() >= bytes) {
    if (!ranges_.empty() || is_block_for(capacity(), bytes)) {
      return Result::Taken;
    }
    block_.reset();
  }
  BlockShares& blocks = bytes > kSmallBlockBytes ? *pools.large : *pools.small;
  BlockShares::Block block = blocks.try_acquire(pools.ue);
  if (!block) {
    return Result::NoBlock;
  }
  if (block.buffer().bytes().size() < bytes) {
    return Result::TooLong;
  }
  for (const Range& range : ranges_) {
    std::memcpy(block.buffer().bytes().data() + range.start,
                block_.buffer().bytes().data() + range.start, range.end - range.start);
  }
  block_ = std::move(block);
  return Result::Taken;
}

}  // namespace gstack::ran::rlc
