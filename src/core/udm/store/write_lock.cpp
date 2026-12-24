#include "core/udm/store/write_lock.h"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <system_error>
#include <thread>

#include "common/types.h"

namespace gstack::core::store {
namespace {

Error failed(const std::string& path) {
  return {Errc::io_error, path + ": " + std::generic_category().message(errno)};
}

}  // namespace

Result<std::unique_ptr<WriteLock>> WriteLock::open(const std::string& database) {
  const std::string path = database + "-lock";
  const int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
  if (fd < 0) {
    return failed(path);
  }
  std::unique_ptr<WriteLock> lock(new WriteLock(fd));
  // As SQLite does with its -wal and -shm files: a file that root made must not shut out the owner
  // of the database.
  struct stat owner {};
  if (::geteuid() == 0 &&
      (::stat(database.c_str(), &owner) != 0 || ::fchown(fd, owner.st_uid, owner.st_gid) != 0)) {
    return failed(path);
  }
  return lock;
}

WriteLock::~WriteLock() { ::close(fd_); }

Result<WriteLock::Held> WriteLock::take(std::chrono::milliseconds wait) {
  // flock() cannot wait for a limited time. The others need a few milliseconds.
  constexpr std::chrono::milliseconds kPause{1};
  GSTACK_ASSERT(!held_);
  const auto deadline = std::chrono::steady_clock::now() + wait;
  while (::flock(fd_, LOCK_EX | LOCK_NB) != 0) {
    if (errno != EWOULDBLOCK && errno != EINTR) {
      return Error{Errc::io_error,
                   "cannot lock the database: " + std::generic_category().message(errno)};
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      return Error{Errc::io_error, "the database is locked by another process"};
    }
    std::this_thread::sleep_for(kPause);
  }
  held_ = true;
  return Held(this);
}

void WriteLock::Release::operator()(WriteLock* lock) const noexcept {
  lock->held_ = false;
  ::flock(lock->fd_, LOCK_UN);
}

}  // namespace gstack::core::store
