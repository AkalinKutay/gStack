#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "common/rt/rt_path.h"
#include "ran/api/types.h"

namespace gstack::ran::n3 {

// A TEID of the gNB: the upper 12 bits count the generations of the lower 20, the index of a PDU
// session (ran-protocols.md 7.3). How ran-cp makes the index does not matter here.
inline constexpr uint32_t kTeidIndexMask = 0xFFFFF;

struct Tunnel {
  UeKey ue;
  PduSessionId session;
  bool error_reported;  // the UPF does not know this tunnel
  uint16_t path;        // in PathTable
  uint32_t dl_teid;
  GtpTunnel ul;
};

// The tunnels of all PDU sessions. Nothing is allocated after the constructor.
class TunnelTable {
 public:
  explicit TunnelTable(size_t capacity);

  bool full() const noexcept { return free_ == kNone; }
  // Not full; neither the session nor the DL TEID has a tunnel yet.
  GSTACK_RT void add(const Tunnel& tunnel) noexcept;
  GSTACK_RT void remove(const Tunnel& tunnel) noexcept;  // one of this table

  GSTACK_RT Tunnel* find(UeKey ue, PduSessionId session) noexcept;

  struct DlMatch {
    const Tunnel* tunnel;  // nullptr: the TEID is not in use
    bool old_generation;   // but another generation of its index is
  };
  GSTACK_RT DlMatch find_dl(uint32_t teid) const noexcept;

  // The tunnel that a UPF means in an Error Indication (TS 29.281 V17.5.0 7.3.1). Slow.
  GSTACK_RT Tunnel* find_ul(const IpAddress& upf, uint32_t teid) noexcept;

 private:
  static constexpr uint16_t kNone = 0xFFFF;
  static constexpr int kBucketBits = 10;

  struct Entry {
    Tunnel tunnel;
    uint16_t next;  // in the bucket or in the free list
    bool used;
  };

  static size_t bucket_of(uint32_t teid) noexcept {
    // Fibonacci hashing: indices of neighbouring sessions get distant buckets.
    return (teid & kTeidIndexMask) * 0x9E3779B1U >> (32 - kBucketBits);
  }
  static size_t session_slot(UeKey ue, PduSessionId session) noexcept {
    return static_cast<size_t>(ue.index) * 256 + session;
  }

  std::vector<Entry> entries_;
  uint16_t free_ = kNone;
  std::array<uint16_t, size_t{1} << kBucketBits> buckets_{};  // by the index in the DL TEID
  std::array<uint16_t, kMaxUe * 256> by_session_{};
};

}  // namespace gstack::ran::n3
