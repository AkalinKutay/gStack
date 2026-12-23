#pragma once

#include <deque>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/types.h"

namespace gstack::core::fakes {

// What the fakes of one test share. A fake keeps its own calls with their arguments, takes errors
// for coming calls and aborts (GSTACK_ASSERT) when the caller breaks a rule of core-network.md 8.2.
class FakeCore final : public EventQueue {
 public:
  void post(std::function<void()> event) override { events_.push_back(std::move(event)); }
  // Runs events in order until none is left, also those posted meanwhile; returns their number.
  size_t run_events();
  // For a notification the test makes itself.
  void run_event(std::function<void()> event) {
    post(std::move(event));
    run_events();
  }
  size_t pending_events() const noexcept { return events_.size(); }

  // For the fakes, at the start of every call.
  void record(std::string_view call) { calls.emplace_back(call); }
  // The same for the eight notifications: aborts if the caller did not post them.
  void record_event(std::string_view call);

  // Around a call from a fake into the module under test: a notification made on that stack did
  // not come from the queue, even if the call itself did.
  class DirectCall {
   public:
    explicit DirectCall(FakeCore& core) : core_(core) { ++core_.direct_calls_; }
    ~DirectCall() { --core_.direct_calls_; }
    DirectCall(const DirectCall&) = delete;
    DirectCall& operator=(const DirectCall&) = delete;

   private:
    FakeCore& core_;
  };

  // "<interface>.<method>" of every call to every fake, in order.
  std::vector<std::string> calls;

 private:
  std::deque<std::function<void()>> events_;
  bool running_ = false;
  int direct_calls_ = 0;
};

// Results of coming calls of one method.
class Faults {
 public:
  // After `skip` calls that work, `count` calls fail with `code`.
  void fail(Errc code, size_t count = 1, size_t skip = 0);
  size_t pending() const noexcept { return plan_.size(); }
  // For the fake, once per call.
  std::optional<Error> next();

 private:
  std::deque<std::optional<Errc>> plan_;
};

}  // namespace gstack::core::fakes
