#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>

#include "common/result.h"
#include "tests/ims/client/timers.h"

namespace gstack::ims_client {

// Waits for file descriptors and timers in one thread.
class EventLoop {
 public:
  using Callback = std::function<void(uint32_t events)>;  // EPOLL* flags

  EventLoop();
  ~EventLoop();
  EventLoop(const EventLoop&) = delete;
  EventLoop& operator=(const EventLoop&) = delete;

  Result<void> open();
  TimerQueue& timers() noexcept { return timers_; }

  // The descriptor stays with the caller, who removes it before closing it.
  Result<void> add(int fd, uint32_t events, Callback callback);
  void change(int fd, uint32_t events);
  void remove(int fd);

  // Handles what is ready; waits up to the limit, or until the next timer.
  void run_once(TimerQueue::Clock::duration limit);

 private:
  TimerQueue timers_;
  int epoll_ = -1;
  // Shared: a callback may remove its own descriptor.
  std::map<int, std::shared_ptr<Callback>> callbacks_;
};

}  // namespace gstack::ims_client
