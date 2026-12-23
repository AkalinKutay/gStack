#pragma once

#include <atomic>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "common/result.h"

namespace gstack::rt {

using CpuSet = std::bitset<64>;

enum class SchedPolicy : uint8_t { other, fifo };

// One thread of the plan (platform.md 4.9).
struct ThreadSpec {
  std::string name;  // at most 15 characters
  CpuSet cpus;       // empty: no mask is set
  SchedPolicy policy = SchedPolicy::other;
  int priority = 0;  // fifo: 1-99, other: 0
  int nice = 0;      // other only
  uint32_t stack_kib = 1024;
  uint32_t spin_us = 5;   // how long the thread's Notifier polls
  bool external = false;  // threads that an external library starts (UHD)
};

// Threads that can run at the same time, including the shared index 0.
inline constexpr size_t kMaxThreads = 32;

namespace detail {
extern constinit thread_local uint8_t current_index;
}  // namespace detail

// Index of the calling thread in per-thread tables such as the metric cells: 1 ... kMaxThreads - 1,
// unique among the running rt::Threads. All other threads (main, UHD) share 0.
inline uint8_t thread_index() noexcept { return detail::current_index; }

// Called in every new rt::Thread before its entry, with its final name, index, priority and CPU,
// outside the real-time path: the log and trace modules allocate the thread's ring here. Register
// before the first thread starts; the same hook twice counts once.
using StartHook = void (*)(std::string_view thread_name);
void add_start_hook(StartHook hook) noexcept;

// The only way to start a thread (platform.md 2.4): a std::thread would inherit the policy and the
// CPU of its creator.
class Thread {
 public:
  using Entry = void (*)(void* ctx, const std::atomic<bool>& stop) noexcept;

  // Policy, priority and mask are in force before the first instruction runs. Returns when the
  // start hooks are done. Fails if a part of spec cannot be granted; nothing is lowered silently.
  static Result<Thread> start(const ThreadSpec& spec, Entry entry, void* ctx);

  Thread(Thread&& other) noexcept;
  Thread& operator=(Thread&& other) noexcept;
  ~Thread();  // request_stop() and join()

  // Sets stop. An entry that sleeps in a Notifier must be woken by the caller as well.
  void request_stop() noexcept;
  void join() noexcept;  // returns at once if there is nothing to join

 private:
  struct State;
  explicit Thread(std::unique_ptr<State> state) noexcept;

  static void* run(void* state) noexcept;

  std::unique_ptr<State> state_;  // nullptr: joined or moved from
};

}  // namespace gstack::rt
