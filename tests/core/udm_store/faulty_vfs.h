#pragma once

#include <string>

namespace gstack::core::testing {

// Wraps the file system layer of SQLite for the whole process, below the code under test. An
// operation is a write, truncate or sync of any database file.
class FaultyVfs {
 public:
  static void install();  // becomes the default; once per process

  static int operations();
  // SIGKILL in the middle of the operation with this number: half of a write is done by then.
  static void kill_at(int operation);
  // The process stops (SIGSTOP) in front of the operation with this number.
  static void stop_at(int operation);
  // Operations, and deletions of files, that ran while nobody held <database>-lock.
  static int unlocked_operations();
  // Every sync fails, as on a broken disk.
  static void fail_syncs(bool fail);
  // From now on `directory` holds what a power cut would leave: of each file the state of its last
  // sync, no file that was never synced, and the files that were deleted if the directory was not
  // synced since. Empty: off.
  static void keep_image(const std::string& directory);
};

}  // namespace gstack::core::testing
