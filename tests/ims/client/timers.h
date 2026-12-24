#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <utility>

namespace gstack::ims_client {

// One-shot timers in one thread. Time comes from the caller: the event loop passes the clock, tests
// pass whatever moment they want to reach.
class TimerQueue {
 public:
  using Clock = std::chrono::steady_clock;

  explicit TimerQueue(Clock::time_point now) noexcept : now_(now) {}
  TimerQueue(const TimerQueue&) = delete;
  TimerQueue& operator=(const TimerQueue&) = delete;

  Clock::time_point now() const noexcept { return now_; }
  std::optional<Clock::time_point> next() const noexcept;
  // Runs every timer that is due by then, in order, also those that the callbacks start.
  void advance_to(Clock::time_point now);

 private:
  friend class Timer;
  using Key = std::pair<Clock::time_point, uint64_t>;  // the number keeps equal times in order

  Clock::time_point now_;
  uint64_t started_ = 0;
  std::map<Key, std::function<void()>> pending_;
};

// Stops with its owner, so a callback never outlives what it refers to.
class Timer {
 public:
  explicit Timer(TimerQueue& queue) noexcept : queue_(&queue) {}
  ~Timer() { stop(); }
  Timer(const Timer&) = delete;
  Timer& operator=(const Timer&) = delete;

  void start(TimerQueue::Clock::duration delay, std::function<void()> callback);  // restarts
  void stop() noexcept;
  bool running() const noexcept { return queue_->pending_.contains(key_); }
  TimerQueue& queue() const noexcept { return *queue_; }

 private:
  TimerQueue* queue_;
  TimerQueue::Key key_;
};

}  // namespace gstack::ims_client
