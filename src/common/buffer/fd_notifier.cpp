#include "common/buffer/fd_notifier.h"

#include <sys/eventfd.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <system_error>

#include "common/types.h"

namespace gstack {

// Fails only with EAGAIN, when the counter is at its maximum: the descriptor is readable then,
// which is all a signal is for (eventfd(2)).
void detail::StdPoll::Signal::raise() noexcept {
  raising_.fetch_add(1, std::memory_order_relaxed);
  static_cast<void>(eventfd_write(fd_, 1));
  raising_.fetch_sub(1, std::memory_order_relaxed);
}

// EAGAIN: nobody has signalled.
void detail::StdPoll::Signal::drain() noexcept {
  eventfd_t ignored = 0;
  static_cast<void>(eventfd_read(fd_, &ignored));
}

Result<std::unique_ptr<FdNotifier>> FdNotifier::create() {
  const int fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
  if (fd < 0) {
    return Error{Errc::no_resource, "eventfd: " + std::generic_category().message(errno)};
  }
  return std::unique_ptr<FdNotifier>(new FdNotifier(fd));
}

FdNotifier::~FdNotifier() {
  GSTACK_ASSERT(!signal_.raising() && "destroyed during notify()");
  close(signal_.fd());
}

}  // namespace gstack
