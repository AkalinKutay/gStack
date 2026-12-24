#include "tests/ims/client/event_loop.h"

#include <sys/epoll.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <ctime>
#include <system_error>
#include <utility>

namespace gstack::ims_client {
namespace {

Error last_error(const char* what) {
  return Error{Errc::io_error, std::string(what) + ": " + std::generic_category().message(errno)};
}

}  // namespace

EventLoop::EventLoop() : timers_(TimerQueue::Clock::now()) {}

EventLoop::~EventLoop() {
  if (epoll_ >= 0) close(epoll_);
}

Result<void> EventLoop::open() {
  epoll_ = epoll_create1(EPOLL_CLOEXEC);
  if (epoll_ < 0) return last_error("epoll_create1");
  return {};
}

Result<void> EventLoop::add(int fd, uint32_t events, Callback callback) {
  epoll_event event{};
  event.events = events;
  event.data.fd = fd;
  if (epoll_ctl(epoll_, EPOLL_CTL_ADD, fd, &event) != 0) return last_error("epoll_ctl");
  callbacks_.insert_or_assign(fd, std::make_shared<Callback>(std::move(callback)));
  return {};
}

void EventLoop::change(int fd, uint32_t events) {
  epoll_event event{};
  event.events = events;
  event.data.fd = fd;
  epoll_ctl(epoll_, EPOLL_CTL_MOD, fd, &event);
}

void EventLoop::remove(int fd) {
  if (callbacks_.erase(fd) != 0) epoll_ctl(epoll_, EPOLL_CTL_DEL, fd, nullptr);
}

void EventLoop::run_once(TimerQueue::Clock::duration limit) {
  using std::chrono::nanoseconds;
  const auto now = TimerQueue::Clock::now();
  if (const auto next = timers_.next()) limit = std::min(limit, *next - now);
  const int64_t wait_ns =
      std::max<int64_t>(0, std::chrono::duration_cast<nanoseconds>(limit).count());
  const timespec timeout{.tv_sec = wait_ns / 1'000'000'000, .tv_nsec = wait_ns % 1'000'000'000};
  std::array<epoll_event, 16> ready{};
  const int count =
      epoll_pwait2(epoll_, ready.data(), static_cast<int>(ready.size()), &timeout, nullptr);
  timers_.advance_to(TimerQueue::Clock::now());
  for (int i = 0; i < count; ++i) {
    const epoll_event& event = ready.at(static_cast<size_t>(i));
    // An earlier callback of this round may have removed it.
    const auto it = callbacks_.find(event.data.fd);
    if (it == callbacks_.end()) continue;
    const std::shared_ptr<Callback> callback = it->second;
    (*callback)(event.events);
  }
}

}  // namespace gstack::ims_client
