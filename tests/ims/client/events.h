#pragma once

#include <cstdint>
#include <functional>
#include <initializer_list>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "tests/ims/client/timers.h"

namespace gstack::ims_client {

struct Field {
  std::string_view key;
  std::variant<int64_t, double, bool, std::string, std::vector<std::string>> value;
};

// What a scenario sees of the client: one JSON object per line,
//   {"t":12.345,"event":"registered","expires":3240,...}
// with t in seconds since the start.
class EventLog {
 public:
  using Sink = std::function<void(std::string_view name, const std::string& line)>;

  EventLog(const TimerQueue& timers, Sink sink)
      : timers_(timers), start_(timers.now()), sink_(std::move(sink)) {}

  void emit(std::string_view name, std::initializer_list<Field> fields = {}) const;

 private:
  const TimerQueue& timers_;
  TimerQueue::Clock::time_point start_;
  Sink sink_;
};

}  // namespace gstack::ims_client
