#pragma once

#include <cstdint>
#include <optional>

namespace gstack::ran::rrc {

// Runs on the time of Rrc::tick(). It counts from the first tick after start(), so it is never too
// early, whenever between two ticks it was started.
class Timer {
 public:
  void start(uint32_t duration_ms) noexcept {
    duration_us_ = uint64_t{1000} * duration_ms;
    end_us_.reset();
  }
  void stop() noexcept { duration_us_.reset(); }
  bool running() const noexcept { return duration_us_.has_value(); }

  // For every tick; true once, when the time is over.
  bool expired(uint64_t now_us) noexcept {
    if (!duration_us_) return false;
    if (!end_us_) end_us_ = now_us + *duration_us_;
    if (now_us < *end_us_) return false;
    stop();
    return true;
  }

 private:
  std::optional<uint64_t> duration_us_, end_us_;
};

}  // namespace gstack::ran::rrc
