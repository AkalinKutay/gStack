#pragma once

#include <algorithm>
#include <cstdint>

#include "common/rt/rt_path.h"

namespace gstack::ran::up {

// The largest PDCP PDU: an SDU of 9000 bytes (TS 38.323 V17.5.0 4.3.1), header and MAC-I.
inline constexpr uint32_t kMaxPduBytes = 9000 + 3 + 4;

// Token bucket for the integrity-protected DL data of a UE (ran-protocols.md 6.7). While it is not
// empty a DRB may send a PDU of any size and leave a debt. If it had to wait until there is enough
// for its large PDU, a DRB with small ones would take every byte before that.
class RateLimit {
 public:
  // 0: no limit. The first limit starts with a full bucket; a change of the rate adds nothing.
  GSTACK_RT void set_rate(uint32_t kbps, uint64_t now_us) noexcept {
    refill(now_us);
    const bool first = kbps_ == 0;
    kbps_ = kbps;
    tokens_ = first ? depth() : std::min(tokens_, depth());
  }

  // Bytes that may go now
  GSTACK_RT uint32_t available(uint64_t now_us) noexcept {
    if (kbps_ == 0) {
      return UINT32_MAX;
    }
    refill(now_us);
    return tokens_ > 0 ? std::max(static_cast<uint32_t>(tokens_ / kPerByte), kMaxPduBytes) : 0;
  }
  GSTACK_RT void take(uint64_t bytes) noexcept {
    if (kbps_ != 0) {
      tokens_ -= static_cast<int64_t>(bytes) * kPerByte;
    }
  }

 private:
  // Of 1/1000 bit, which is what 1 kb/s gives in 1 us
  static constexpr int64_t kPerByte = 8000;
  static constexpr int64_t kWindowUs = 20'000;

  int64_t depth() const noexcept {
    return std::max(kMaxPduBytes * kPerByte, int64_t{kbps_} * kWindowUs);
  }
  void refill(uint64_t now_us) noexcept {
    // The bucket is full after less than 10^8 us at 1 kb/s.
    const auto passed_us =
        static_cast<int64_t>(std::min<uint64_t>(now_us - refilled_us_, 100'000'000));
    tokens_ = std::min(tokens_ + passed_us * kbps_, depth());
    refilled_us_ = now_us;
  }

  uint32_t kbps_ = 0;
  int64_t tokens_ = 0;
  uint64_t refilled_us_ = 0;
};

}  // namespace gstack::ran::up
