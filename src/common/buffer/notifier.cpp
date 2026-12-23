#include "common/buffer/notifier.h"

#include <linux/futex.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cerrno>
#include <climits>
#include <ctime>

#include "common/arch/arch.h"

namespace gstack {
namespace {

constexpr int64_t kNsPerSecond = 1'000'000'000;

// The kernel compares 32 bits. Both targets keep the upper half of a word behind the lower one, and
// both read an aligned part of a 64-bit atomic in one piece (Intel SDM Vol. 3A, Guaranteed Atomic
// Operations; Arm ARM B2.2.1).
uint32_t* futex_address(std::atomic<uint64_t>& word) noexcept {
  static_assert(sizeof(std::atomic<uint64_t>) == sizeof(uint64_t));
  static_assert(std::atomic<uint64_t>::is_always_lock_free);
  static_assert(std::endian::native == std::endian::little);
  return reinterpret_cast<uint32_t*>(&word) + 1;
}

int64_t monotonic_ns() noexcept {
  timespec now{};
  clock_gettime(CLOCK_MONOTONIC, &now);
  return int64_t{now.tv_sec} * kNsPerSecond + now.tv_nsec;
}

uint64_t measure_ticks_per_us() noexcept {
  constexpr uint64_t kTicks = uint64_t{1} << 32;
  return kTicks * 1000 / static_cast<uint64_t>(arch::ticks_to_ns(kTicks));
}

}  // namespace

void detail::StdSync::futex_wake_all(std::atomic<uint64_t>& word) noexcept {
  syscall(SYS_futex, futex_address(word), FUTEX_WAKE_PRIVATE, INT_MAX, nullptr, nullptr, 0);
}

bool detail::StdSync::futex_wait(std::atomic<uint64_t>& word, uint32_t expected,
                                 const int64_t* deadline_ns) noexcept {
  timespec deadline{};
  if (deadline_ns != nullptr) {
    deadline = {*deadline_ns / kNsPerSecond, *deadline_ns % kNsPerSecond};
  }
  // FUTEX_WAIT_BITSET takes an absolute CLOCK_MONOTONIC time, unlike FUTEX_WAIT (futex(2)).
  const long result =
      syscall(SYS_futex, futex_address(word), FUTEX_WAIT_BITSET_PRIVATE, expected,
              deadline_ns != nullptr ? &deadline : nullptr, nullptr, FUTEX_BITSET_MATCH_ANY);
  return result == 0 || errno != ETIMEDOUT;
}

// Converting here also runs the one-time calibration of the tick counter outside the RT path.
Notifier::Notifier(uint32_t spin_us) noexcept
    : ticks_per_us_(measure_ticks_per_us()), spin_ns_(int64_t{spin_us} * 1000) {}

bool Notifier::poll(uint32_t seen, int64_t duration_ns) const noexcept {
  const uint64_t limit = static_cast<uint64_t>(duration_ns) * ticks_per_us_ / 1000;
  const uint64_t start = arch::ticks();
  while (!event_.changed(seen)) {
    if (arch::ticks() - start >= limit) {
      return false;
    }
    arch::cpu_relax();
  }
  return true;
}

void Notifier::wait(uint32_t seen) noexcept {
  if (!poll(seen, spin_ns_)) {
    event_.sleep(seen, nullptr);
  }
}

bool Notifier::wait_until(uint32_t seen, int64_t mono_ns) noexcept {
  const int64_t now = monotonic_ns();
  if (mono_ns <= now) {
    return event_.changed(seen);
  }
  return poll(seen, std::min(spin_ns_, mono_ns - now)) || event_.sleep(seen, &mono_ns);
}

}  // namespace gstack
