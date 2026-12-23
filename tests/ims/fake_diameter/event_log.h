#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

#include "tests/ims/fake_diameter/codec.h"

namespace gstack::fake_diameter {

class JsonObject {
 public:
  JsonObject& add(std::string_view key, std::string_view text);
  JsonObject& add(std::string_view key, uint64_t number);
  // json is a complete JSON value.
  JsonObject& add_json(std::string_view key, std::string_view json);
  std::string text() const { return "{" + members_ + "}"; }

 private:
  std::string members_;
};

// [{"name":"Session-Id","flags":"M","value":"..."},...]. Octets are written in hex, and so are
// broken groups and those below kMaxGroupDepth; other groups are arrays. An AVP outside the
// dictionary has "code" and "vendor" instead of "name".
std::string to_json(const AvpList& avps);

// What the test scripts read: one JSON object per line, first "time" (s since the start) and
// "event".
class EventLog {
 public:
  using Sink = std::function<void(std::string_view line)>;

  explicit EventLog(Sink sink) : sink_(std::move(sink)) {}

  void write(std::string_view event, const JsonObject& fields) const;
  void message(std::string_view event, std::string_view peer, const Message& message) const;

 private:
  Sink sink_;
  std::chrono::steady_clock::time_point start_ = std::chrono::steady_clock::now();
};

}  // namespace gstack::fake_diameter
