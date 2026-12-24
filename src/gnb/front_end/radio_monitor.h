#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "common/rt/rt_path.h"

namespace gstack::gnb {

// platform.md 1.3. The value of the metric radio_state.
enum class RadioState : uint8_t { running, degraded, restart };
enum class RestartCause : uint8_t {
  none,
  tx_losses,     // 50 slots within 1 s
  no_data,       // no samples for 100 ms
  rx_late,       // a tick was more than 6 slots late
  device_error,  // the radio gave up, for example on a USB error
  stream_ended   // no more samples, for example at the end of a recording
};
// Aligned to its size: clang 14 reads an atomic of 2 bytes in one piece only then and calls
// libatomic otherwise.
struct alignas(2) RadioStatus {
  RadioState state = RadioState::running;
  RestartCause cause = RestartCause::none;
  friend constexpr bool operator==(const RadioStatus&, const RadioStatus&) = default;
};
static_assert(sizeof(RadioStatus) == 2 && std::atomic<RadioStatus>::is_always_lock_free);
std::string_view to_string(RadioState state) noexcept;
std::string_view to_string(RestartCause cause) noexcept;

// The state of the radio from its losses. Time is counted in slots, so the same losses give the
// same states whatever the speed of the machine. Used by one thread, radio-tx.
class RadioMonitor {
 public:
  // At the start of a stream.
  void reset() noexcept { *this = RadioMonitor(); }

  // Something of this slot was not on air. Losses are counted in slots, not in events: false if the
  // slot is known to be lost. Slots may come in any order.
  GSTACK_RT bool lose_slot(int64_t slot) noexcept;
  GSTACK_RT void lose_reception(int64_t slot) noexcept;  // RX overflow
  // The device cannot go on. The first cause stays.
  GSTACK_RT void fail(RestartCause cause) noexcept;

  // now: the slot radio-tx is at. `restart` stays until reset().
  GSTACK_RT RadioStatus update(int64_t now) noexcept;

 private:
  static constexpr size_t kRestartLosses = 50, kDegradedLosses = 3;
  static constexpr int64_t kRestartWindow = 2000, kDegradedWindow = 200;  // slots: 1 s, 100 ms
  static constexpr int64_t kRecovery = 2000;

  GSTACK_RT void degrade(int64_t slot) noexcept;

  std::array<int64_t, kRestartLosses> lost_{};  // the newest ones, descending
  size_t n_lost_ = 0;
  int64_t last_loss_ = 0;
  RadioStatus status_;
};

}  // namespace gstack::gnb
