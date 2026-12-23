#include "tests/core/fakes/fake_core.h"

#include <utility>

namespace gstack::core::fakes {

size_t FakeCore::run_events() {
  // Two modules that answer each other for ever must fail the test, not hang it.
  constexpr size_t kLimit = 100'000;
  GSTACK_ASSERT(!running_ && "run_events() was called from an event");
  running_ = true;
  size_t count = 0;
  while (!events_.empty()) {
    GSTACK_ASSERT(count < kLimit && "the events never end");
    const std::function<void()> event = std::move(events_.front());
    events_.pop_front();
    event();
    ++count;
  }
  running_ = false;
  return count;
}

void FakeCore::record_event(std::string_view call) {
  GSTACK_ASSERT(running_ && direct_calls_ == 0 && "the notification was not posted (EventQueue)");
  record(call);
}

void Faults::fail(Errc code, size_t count, size_t skip) {
  plan_.insert(plan_.end(), skip, std::nullopt);
  plan_.insert(plan_.end(), count, code);
}

std::optional<Error> Faults::next() {
  if (plan_.empty()) {
    return std::nullopt;
  }
  const std::optional<Errc> code = plan_.front();
  plan_.pop_front();
  if (!code) {
    return std::nullopt;
  }
  return Error{*code, "injected fault"};
}

}  // namespace gstack::core::fakes
