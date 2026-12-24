#pragma once

#include <atomic>
#include <cstdint>
#include <memory>

#include "common/buffer/detail/poll_word.h"
#include "common/result.h"
#include "common/rt/rt_path.h"
#include "common/types.h"

namespace gstack {
namespace detail {

struct StdPoll {
  template <class T>
  using Atomic = std::atomic<T>;

  class Signal {
   public:
    explicit Signal(int fd) noexcept : fd_(fd) {}
    void raise() noexcept;
    void drain() noexcept;
    int fd() const noexcept { return fd_; }
    // A thread is in raise().
    bool raising() const noexcept { return raising_.load(std::memory_order_relaxed) != 0; }

   private:
    int fd_;
    // Only a check of the lifetime rule of FdNotifier; costs nothing unless there is a system call.
    std::atomic<int> raising_{0};
  };
};

}  // namespace detail

// Notifier for a thread that waits for sockets and rings at once (platform.md 4.2). Any number of
// producers, one consumer. The consumer adds fd() to its epoll set, level-triggered, for EPOLLIN:
//
//   seen = prepare(); drain the rings and the sockets; if there was no work:
//   const bool sleep = arm(seen);
//   epoll_wait(..., sleep ? timeout : 0);
//   disarm();                              // whatever epoll_wait returned
//
// The sockets are read in every turn, not only when epoll_wait reports them: while the rings always
// have work, the consumer never gets there.
//
// Lifetime: the object lives until the last notify() has returned, so the producers stop first. A
// late notify() would write 8 bytes to whatever file has got the number of the closed descriptor.
class FdNotifier {
 public:
  static Result<std::unique_ptr<FdNotifier>> create();

  FdNotifier(const FdNotifier&) = delete;
  FdNotifier& operator=(const FdNotifier&) = delete;
  ~FdNotifier();

  int fd() const noexcept { return signal_.fd(); }

  // After the ring is written. Never blocks; makes a system call only if the consumer is armed.
  GSTACK_RT void notify() noexcept { word_.notify(signal_); }

  // Consumer only. Before the rings are drained.
  GSTACK_RT uint32_t prepare() const noexcept { return word_.prepare(); }
  // Consumer only. false: there was a notification since prepare(), epoll_wait must not sleep.
  [[nodiscard]] GSTACK_RT bool arm(uint32_t seen) noexcept { return word_.arm(seen); }
  // Consumer only. After every arm(), also if it returned false.
  GSTACK_RT void disarm() noexcept { word_.disarm(signal_); }

 private:
  explicit FdNotifier(int fd) noexcept : signal_(fd) {}

  // The descriptor never changes and is used only next to the word. The alignment keeps
  // neighbouring objects away.
  alignas(kCacheLine) detail::PollWord<detail::StdPoll> word_;
  detail::StdPoll::Signal signal_;
};

}  // namespace gstack
