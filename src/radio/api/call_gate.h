#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

#include "common/buffer/notifier.h"
#include "radio/api/air_time.h"

namespace gstack::radio {

// Lets stop() end the calls of other threads and wait until they are over. A waiting call checks
// is_open() after prepare() of the Notifier it waits for; whoever closes the gate notifies that
// one.
class CallGate {
 public:
  enum Side : size_t { kReceive, kSend, kSides };  // one thread each

  // Marks a call. Both sides write their own flag before they read the other one: seq_cst.
  class Call {
   public:
    Call(CallGate& gate, Side side) noexcept : gate_(&gate), side_(side) {
      gate.inside_[side].store(true, std::memory_order_seq_cst);
    }
    Call(const Call&) = delete;
    Call& operator=(const Call&) = delete;
    ~Call() {
      if (gate_ != nullptr) gate_->leave(side_);
    }
    void keep() noexcept { gate_ = nullptr; }  // the call goes on until somebody calls leave()

   private:
    CallGate* gate_;
    Side side_;
  };

  void open() noexcept { open_.store(true, std::memory_order_seq_cst); }
  bool is_open() const noexcept { return open_.load(std::memory_order_seq_cst); }

  void close() noexcept {
    open_.store(false, std::memory_order_seq_cst);
    changed_.notify();
  }

  void leave(Side side) noexcept {
    inside_[side].store(false, std::memory_order_seq_cst);
    if (!is_open()) changed_.notify();
  }

  // After close() and the notifications: returns once no call is left.
  void wait_idle() noexcept {
    for (;;) {
      const auto seen = changed_.prepare();
      bool idle = true;
      for (const auto& inside : inside_) idle = idle && !inside.load(std::memory_order_seq_cst);
      if (idle) return;
      changed_.wait(seen);
    }
  }

  // Pauses the caller until a CLOCK_MONOTONIC time; false: the gate was closed.
  bool sleep_until(int64_t mono_ns) noexcept {
    for (;;) {
      const auto seen = changed_.prepare();
      if (!is_open()) return false;
      if (monotonic_ns() >= mono_ns) return true;
      changed_.wait_until(seen, mono_ns);
    }
  }

 private:
  std::atomic<bool> open_{false};
  std::array<std::atomic<bool>, kSides> inside_{};
  Notifier changed_;
};

}  // namespace gstack::radio
