#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "common/rt/rt_path.h"
#include "ran/api/types.h"
#include "ran/gtpu/socket_address.h"

namespace gstack::ran::n3 {

// Supervision of the paths to the UPFs (TS 29.281 V17.5.0 7.2.1, 11, 12; ran-protocols.md 7.3).
// Nothing is allocated after the constructor.
class PathTable {
 public:
  struct Timing {
    uint64_t interval_us;  // between two Echo Requests with different sequence numbers
    uint64_t response_us;  // T3-RESPONSE
    uint32_t requests;     // N3-REQUESTS
  };
  enum class Due : uint8_t { nothing, echo_request, failure };

  // capacity: paths with a tunnel at the same time. port: of the UPFs.
  PathTable(size_t capacity, uint16_t port, const Timing& timing);

  // For a new tunnel, and when it goes.
  GSTACK_RT uint16_t acquire(const IpAddress& upf) noexcept;
  GSTACK_RT void release(uint16_t path) noexcept;

  // Paths are 0 to size() - 1; those without a tunnel are never due.
  size_t size() const noexcept { return paths_.size(); }
  // echo_request: the caller sends one with sequence(). failure: no answer to any of them; the
  // supervision goes on with the next interval, for the tunnels that were added meanwhile.
  GSTACK_RT Due tick(size_t path, uint64_t now_us) noexcept;
  GSTACK_RT uint16_t sequence(size_t path) const noexcept { return paths_[path].sequence; }
  GSTACK_RT SocketAddress& address(size_t path) noexcept { return paths_[path].address; }
  // false: nobody waits for it.
  GSTACK_RT bool on_echo_response(const IpAddress& from, uint16_t sequence) noexcept;

 private:
  struct Path {
    IpAddress upf{};
    SocketAddress address;
    uint32_t tunnels = 0;
    uint32_t attempts = 0;         // 0: no request is outstanding
    uint64_t next_request_us = 0;  // outlives the tunnels: the interval counts for the path
    uint64_t deadline_us = 0;
    uint16_t sequence = 0;
  };

  Path* find(const IpAddress& upf) noexcept;

  uint16_t port_;
  Timing timing_;
  std::vector<Path> paths_;  // grows up to its capacity
  uint16_t next_sequence_ = 0;
};

}  // namespace gstack::ran::n3
