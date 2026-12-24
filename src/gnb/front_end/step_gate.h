#pragma once

#include <atomic>
#include <cstdint>

#include "common/buffer/notifier.h"

namespace gstack::gnb {

// Stepped mode (platform.md 3.3): ran-slot runs only when the driver, the thread radio-rx, gives it
// a turn. Its commands may arrive at any time, but it must not touch the rings while L1::step()
// runs. The turn ends when ran-slot waits again, so the driver knows that the tick is done.
//
// IPhyPort::wait() of ran-slot takes from its rings as long as it finds a reason to return and
// calls wait_turn() instead of sleeping in L1Link::ran_slot. ran-slot has to run until
// FrontEnd::stop() returned; close() ends it.
class StepGate {
 public:
  // Driver: returns when ran-slot has used its turn.
  void run_turn() noexcept {
    turn_.store(true, std::memory_order_release);
    given_.notify();
    wait_for(returned_, [this] { return !turn_.load(std::memory_order_acquire); });
  }

  // ran-slot: ends the turn it has, if any, and waits for the next one. false: closed.
  bool wait_turn() noexcept {
    if (in_turn_) {
      in_turn_ = false;
      turn_.store(false, std::memory_order_release);
      returned_.notify();
    }
    wait_for(given_, [this] { return turn_.load(std::memory_order_acquire); });
    in_turn_ = !closed_.load(std::memory_order_acquire);
    return in_turn_;
  }

  // No turns any more: nobody waits here from now on.
  void close() noexcept {
    closed_.store(true, std::memory_order_release);
    given_.notify();
    returned_.notify();
  }

 private:
  template <class Ready>
  void wait_for(Notifier& notifier, Ready ready) noexcept {
    for (;;) {
      const uint32_t seen = notifier.prepare();
      if (ready() || closed_.load(std::memory_order_acquire)) return;
      notifier.wait(seen);
    }
  }

  std::atomic<bool> turn_{false};  // ran-slot has it
  std::atomic<bool> closed_{false};
  bool in_turn_ = false;  // ran-slot only
  Notifier given_, returned_;
};

}  // namespace gstack::gnb
