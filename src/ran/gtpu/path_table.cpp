#include "ran/gtpu/path_table.h"

#include <algorithm>
#include <limits>

#include "common/types.h"

namespace gstack::ran::n3 {

PathTable::PathTable(size_t capacity, uint16_t port, const Timing& timing)
    : port_(port), timing_(timing) {
  paths_.reserve(capacity);
}

PathTable::Path* PathTable::find(const IpAddress& upf) noexcept {
  const auto path = std::find_if(paths_.begin(), paths_.end(),
                                 [&](const Path& p) { return same_address(p.upf, upf); });
  return path != paths_.end() ? &*path : nullptr;
}

uint16_t PathTable::acquire(const IpAddress& upf) noexcept {
  Path* path = find(upf);
  if (path == nullptr) {
    if (paths_.size() < paths_.capacity()) {
      path = &paths_.emplace_back();  // within the reserve
    } else {
      // The one that was asked longest ago; it matters only if it comes back within an interval.
      path = &*std::min_element(paths_.begin(), paths_.end(), [](const Path& a, const Path& b) {
        const auto rank = [](const Path& p) {
          return p.tunnels == 0 ? p.next_request_us : std::numeric_limits<uint64_t>::max();
        };
        return rank(a) < rank(b);
      });
      GSTACK_ASSERT(path->tunnels == 0);
      *path = Path{};
    }
    path->upf = upf;
    path->address = SocketAddress(upf, port_);
  }
  ++path->tunnels;
  return static_cast<uint16_t>(path - paths_.data());
}

void PathTable::release(uint16_t path) noexcept {
  Path& entry = paths_[path];
  GSTACK_ASSERT(entry.tunnels != 0);
  if (--entry.tunnels == 0) {
    entry.attempts = 0;
  }
}

PathTable::Due PathTable::tick(size_t path, uint64_t now_us) noexcept {
  Path& entry = paths_[path];
  if (entry.tunnels == 0) {
    return Due::nothing;
  }
  if (entry.attempts != 0) {
    if (now_us < entry.deadline_us) {
      return Due::nothing;
    }
    if (entry.attempts == timing_.requests) {
      entry.attempts = 0;
      return Due::failure;
    }
  } else {
    if (now_us < entry.next_request_us) {
      return Due::nothing;
    }
    entry.sequence = next_sequence_++;
    entry.next_request_us = now_us + timing_.interval_us;
  }
  ++entry.attempts;
  entry.deadline_us = now_us + timing_.response_us;
  return Due::echo_request;
}

bool PathTable::on_echo_response(const IpAddress& from, uint16_t sequence) noexcept {
  Path* const path = find(from);
  if (path == nullptr || path->attempts == 0 || path->sequence != sequence) {
    return false;
  }
  path->attempts = 0;
  return true;
}

}  // namespace gstack::ran::n3
