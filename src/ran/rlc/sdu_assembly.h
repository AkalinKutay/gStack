#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

#include "common/buffer/buffer_ptr.h"
#include "common/rt/rt_path.h"
#include "common/types.h"
#include "ran/api/types.h"
#include "ran/rlc/block_shares.h"

namespace gstack::ran::rlc {

// Where the SDUs of a bearer are put together (ran-protocols.md 9.1).
struct AssemblyPools {
  BlockShares* small;  // pkt_slot
  BlockShares* large;  // pkt_slot_large: SDUs that do not fit into a block of the other one
  UeIndex ue;
};

inline constexpr uint32_t kSmallBlockBytes = 2304;  // of pkt_slot (ran-protocols.md 9.1)

// Whether an SDU that reaches as far as bytes belongs into a block of block_bytes. An SDU that fits
// into a small block gets no large one, whatever is left of the small ones: complete SDUs are
// outside of the shares, and with a few bytes for each a UE could use up all large blocks.
GSTACK_RT constexpr bool is_block_for(uint32_t block_bytes, uint32_t bytes) noexcept {
  return block_bytes >= bytes && (block_bytes > kSmallBlockBytes) == (bytes > kSmallBlockBytes);
}

// One UL SDU that comes in segments. Every segment is copied at once, so a lost segment does not
// keep the 16 kB blocks of the transport blocks around it.
class SduAssembly {
 public:
  struct Range {  // bytes [start, end)
    uint32_t start, end;
  };

  enum class Result : uint8_t {
    Known,        // all its bytes were here before
    Contradicts,  // another segment, about the length of the SDU
    TooManyGaps,
    TooLong,  // for the largest block
    NoBlock,  // free, or the UE has its share
    Taken,
    Complete  // sdu() may be delivered; the segment counts only after commit()
  };
  // last: the segment has the last byte of the SDU. Nothing has changed until commit() is called,
  // which is possible after Taken and Complete.
  GSTACK_RT Result add(const AssemblyPools& pools, uint32_t start, std::span<const uint8_t> data,
                       bool last) noexcept;
  GSTACK_RT void commit() noexcept;

  // A right for the receiver of the SDU.
  GSTACK_RT BufferRef sdu() const noexcept {
    return BufferView(block_.buffer(), 0, next_total_).share();
  }
  // What is there, in ascending order, with a gap between any two.
  GSTACK_RT std::span<const Range> ranges() const noexcept { return ranges_; }
  // 0: the last segment is missing.
  GSTACK_RT uint32_t total_bytes() const noexcept { return total_; }
  // Whether a byte is missing before the last one that is there.
  GSTACK_RT bool has_gap() const noexcept { return ranges_.size() != 1 || ranges_[0].start != 0; }
  // Bytes that its block holds.
  GSTACK_RT uint32_t capacity() const noexcept {
    return static_cast<uint32_t>(block_.buffer().bytes().size());
  }
  GSTACK_RT void clear() noexcept {
    block_.reset();
    clear_but_block();
  }
  GSTACK_RT void clear_but_block() noexcept {
    ranges_.clear();
    total_ = 0;
  }

 private:
  // Taken: the block holds that many bytes. One that clear_but_block() has left is given back if it
  // is not the right one for the new SDU.
  Result reserve(const AssemblyPools& pools, uint32_t bytes) noexcept;

  BlockShares::Block block_;
  // However many there are, a segment that begins where the first gap does always finds room.
  StaticVector<Range, 16> ranges_;
  uint32_t total_ = 0;

  // For commit(): merged_ takes the place of ranges_[first_touched_, behind_touched_).
  Range merged_{};
  size_t first_touched_ = 0, behind_touched_ = 0;
  uint32_t next_total_ = 0;
};

}  // namespace gstack::ran::rlc
