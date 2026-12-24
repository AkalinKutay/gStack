#pragma once

#include <chrono>
#include <memory>
#include <string>

#include "common/result.h"

namespace gstack::core::store {

// One writer at a time among all processes: whoever opens, writes, checkpoints or closes the
// database holds the lock of the file <database>-lock.
//
// SQLite 3.7.0 to 3.51.2 can damage a database in WAL mode if one connection resets the log with a
// commit while another one starts a checkpoint (sqlite.org/wal.html 11); its own locks leave that
// gap, this one closes it. Programs that do not know the lock may only read. The kernel drops the
// lock when its holder dies.
class WriteLock {
 public:
  struct Release {
    void operator()(WriteLock* lock) const noexcept;
  };
  using Held = std::unique_ptr<WriteLock, Release>;

  // database: the path without symbolic links, sqlite3_db_filename(). Makes the file of the lock,
  // mode 0600, if there is none. It is never deleted: another process could hold
  // the lock of the deleted file.
  static Result<std::unique_ptr<WriteLock>> open(const std::string& database);
  WriteLock(const WriteLock&) = delete;
  WriteLock& operator=(const WriteLock&) = delete;
  ~WriteLock();

  // io_error: somebody else had it all the time. Not again while it is held.
  Result<Held> take(std::chrono::milliseconds wait);

 private:
  explicit WriteLock(int fd) noexcept : fd_(fd) {}

  int fd_;
  bool held_ = false;
};

}  // namespace gstack::core::store
