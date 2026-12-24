#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "tests/ims/client/events.h"

namespace gstack::ims_client {

// Where a network may leave the standard although registration and calls could still work. Kamailio
// does all of these (ims.md 6.4). Without the scenario's permission the client behaves like a phone
// that knows only the standard.
enum class Deviation : uint8_t {
  traffic_on_new_sa,   // new SAs carry more than the REGISTER before its 200 (TS 33.203, 7.4.1a)
  failure_on_new_sa,   // so does the refusal of a protected renewal (7.4.1a: the old SAs)
  server_port_change,  // a renewal changes port_ps (7.4.0)
  via_port,            // the Via of a request does not name port_ps (TS 24.229, 5.2.6.4.3)
  route,  // the first hop of our request does not name port_ps (TS 24.229, 5.2.6.3.4, 5.2.6.4.3)
};

// The names in the configuration and in the events.
std::span<const std::pair<std::string_view, Deviation>> deviation_names() noexcept;

class Deviations {
 public:
  Deviations(std::vector<Deviation> tolerated, const EventLog& events)
      : tolerated_(std::move(tolerated)), events_(events) {}

  // Reports the deviation; true if the client goes on as if nothing were wrong.
  bool tolerates(Deviation deviation, const std::string& detail) const;

 private:
  std::vector<Deviation> tolerated_;
  const EventLog& events_;
};

}  // namespace gstack::ims_client
