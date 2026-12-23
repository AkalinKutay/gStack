#pragma once

// rt_guard (tests/common/rt_guard) aborts the process when a thread inside an RtScope touches the
// heap or makes a pthread call that can block (platform.md 8.2). All unit tests are linked with it
// except in sanitizer and cross builds; other programs get it with LD_PRELOAD. Without it the
// classes below do nothing. A test whose result is to prove that nothing was violated says so with
// GSTACK_REQUIRE_RT_GUARD() (tests/common/rt_guard/require.h).

// Switches the check for the calling thread and returns the previous state.
extern "C" [[gnu::weak]] bool gstack_rt_guard_check(bool on) noexcept;

namespace gstack::rt {
namespace detail {

class GuardSwitch {
 public:
  explicit GuardSwitch(bool on) noexcept
      : before_(gstack_rt_guard_check != nullptr && gstack_rt_guard_check(on)) {}
  GuardSwitch(const GuardSwitch&) = delete;
  GuardSwitch& operator=(const GuardSwitch&) = delete;
  ~GuardSwitch() {
    if (gstack_rt_guard_check != nullptr) {
      gstack_rt_guard_check(before_);
    }
  }

 private:
  bool before_;
};

}  // namespace detail

// The code until the end of the block counts as real-time path. rt::Thread opens one around the
// entry of every SCHED_FIFO thread; unit tests open it around the calls they check. With
// realtime: off no thread is SCHED_FIFO, so such a run proves nothing about these rules.
class [[nodiscard]] RtScope {
 public:
  RtScope() noexcept : switch_(true) {}

 private:
  detail::GuardSwitch switch_;
};

// Suspends the check around a call that platform.md 8.2 exempts, such as UHD.
class [[nodiscard]] RtExemption {
 public:
  RtExemption() noexcept : switch_(false) {}

 private:
  detail::GuardSwitch switch_;
};

}  // namespace gstack::rt
