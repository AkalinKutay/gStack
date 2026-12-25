#pragma once

#include <algorithm>
#include <cstdint>

#include "common/rt/rt_path.h"

namespace gstack::ran {

// Fills a token bucket of UeSchedState or LcSchedState, which holds bytes, by one slot after the
// other (ran-protocols.md 2.4.1). What a rate gives in a slot is no whole number of bytes, so the
// rest is kept here.
class TokenFiller {
 public:
  // depth_ms: averaging window. The bucket starts full.
  GSTACK_RT void set_rate(uint64_t bits_per_s, uint32_t depth_ms, int64_t& tokens) noexcept {
    // Beyond the peak rate of any carrier; keeps the products in range.
    constexpr uint64_t kMostBps = 100'000'000'000;
    const bool is_new = depth_bytes_ == 0;
    bits_per_s_ = std::min(bits_per_s, kMostBps);
    depth_bytes_ = static_cast<int64_t>(bits_per_s_ * depth_ms / 8000);
    tokens = is_new ? depth_bytes_ : std::min(tokens, depth_bytes_);
  }
  GSTACK_RT void add_slots(uint32_t slots, int64_t& tokens) noexcept {
    constexpr uint64_t kPerByte = 16'000;  // bit/s that make a byte per slot of 0.5 ms
    const uint64_t scaled = rest_ + bits_per_s_ * slots;
    rest_ = scaled % kPerByte;
    tokens = std::min(tokens + static_cast<int64_t>(scaled / kPerByte), depth_bytes_);
  }

 private:
  uint64_t bits_per_s_ = 0, rest_ = 0;
  int64_t depth_bytes_ = 0;
};

}  // namespace gstack::ran
