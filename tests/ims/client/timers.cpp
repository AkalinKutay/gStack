#include "tests/ims/client/timers.h"

namespace gstack::ims_client {

std::optional<TimerQueue::Clock::time_point> TimerQueue::next() const noexcept {
  if (pending_.empty()) return std::nullopt;
  return pending_.begin()->first.first;
}

void TimerQueue::advance_to(Clock::time_point now) {
  while (!pending_.empty() && pending_.begin()->first.first <= now) {
    auto node = pending_.extract(pending_.begin());
    now_ = std::max(now_, node.key().first);
    node.mapped()();
  }
  now_ = std::max(now_, now);
}

void Timer::start(TimerQueue::Clock::duration delay, std::function<void()> callback) {
  stop();
  key_ = {queue_->now_ + delay, ++queue_->started_};
  queue_->pending_.emplace(key_, std::move(callback));
}

void Timer::stop() noexcept {
  queue_->pending_.erase(key_);
  key_ = {};
}

}  // namespace gstack::ims_client
