#include "tests/core/udm_store/faulty_vfs.h"

#include <fcntl.h>
#include <sqlite3.h>
#include <sys/file.h>
#include <unistd.h>

#include <csignal>
#include <filesystem>
#include <new>
#include <string_view>
#include <vector>

#include "common/types.h"

namespace gstack::core::testing {
namespace {

struct State {
  sqlite3_vfs* base = nullptr;
  sqlite3_vfs vfs{};
  int operations = 0;
  int kill_at = 0;
  int stop_at = 0;
  int unlocked = 0;
  bool fail_syncs = false;
  std::string image;
  std::vector<std::filesystem::path> deleted;  // the directory was not synced since
};
State& state() {
  static State instance;
  return instance;
}

struct File {
  sqlite3_file header;  // first: SQLite sees only this
  std::string* path;
  bool syncs_directory;  // with its first sync, as the unix VFS does for a new journal or log
  // The file of the real VFS follows.
};
constexpr size_t kRealOffset = (sizeof(File) + 15) / 16 * 16;

File& self(sqlite3_file* file) { return *reinterpret_cast<File*>(file); }
sqlite3_file* real(sqlite3_file* file) {
  return reinterpret_cast<sqlite3_file*>(reinterpret_cast<std::byte*>(file) + kRealOffset);
}

// Another open file cannot have the lock of the database: somebody holds it.
bool is_locked(std::string path) {
  for (const std::string_view suffix : {"-wal", "-journal"}) {
    if (path.ends_with(suffix)) {
      path.erase(path.size() - suffix.size());
    }
  }
  const int fd = ::open((path + "-lock").c_str(), O_RDWR | O_CLOEXEC);
  if (fd < 0) {
    return false;
  }
  const bool locked = ::flock(fd, LOCK_EX | LOCK_NB) != 0;
  ::close(fd);
  return locked;
}

// True: die in this operation.
bool count_operation(sqlite3_file* file) {
  State& s = state();
  ++s.operations;
  if (self(file).path != nullptr && !is_locked(*self(file).path)) {
    ++s.unlocked;
  }
  if (s.operations == s.stop_at) {
    ::raise(SIGSTOP);
  }
  return s.operations == s.kill_at;
}

void sync_directory() {
  for (const std::filesystem::path& name : state().deleted) {
    std::filesystem::remove(state().image / name);
  }
  state().deleted.clear();
}

int close(sqlite3_file* file) {
  delete self(file).path;
  return real(file)->pMethods->xClose(real(file));
}
int read(sqlite3_file* file, void* data, int size, sqlite3_int64 offset) {
  return real(file)->pMethods->xRead(real(file), data, size, offset);
}
int write(sqlite3_file* file, const void* data, int size, sqlite3_int64 offset) {
  if (count_operation(file)) {
    real(file)->pMethods->xWrite(real(file), data, size / 2, offset);
    ::raise(SIGKILL);
  }
  return real(file)->pMethods->xWrite(real(file), data, size, offset);
}
int truncate(sqlite3_file* file, sqlite3_int64 size) {
  if (count_operation(file)) {
    ::raise(SIGKILL);
  }
  return real(file)->pMethods->xTruncate(real(file), size);
}
int sync(sqlite3_file* file, int flags) {
  if (count_operation(file)) {
    ::raise(SIGKILL);
  }
  if (state().fail_syncs) {
    return SQLITE_IOERR_FSYNC;
  }
  const int code = real(file)->pMethods->xSync(real(file), flags);
  if (code == SQLITE_OK && !state().image.empty() && self(file).path != nullptr) {
    const std::filesystem::path path(*self(file).path);
    std::filesystem::copy_file(path, state().image / path.filename(),
                               std::filesystem::copy_options::overwrite_existing);
    if (self(file).syncs_directory) {
      self(file).syncs_directory = false;
      sync_directory();
    }
  }
  return code;
}
int file_size(sqlite3_file* file, sqlite3_int64* size) {
  return real(file)->pMethods->xFileSize(real(file), size);
}
int lock(sqlite3_file* file, int level) { return real(file)->pMethods->xLock(real(file), level); }
int unlock(sqlite3_file* file, int level) {
  return real(file)->pMethods->xUnlock(real(file), level);
}
int check_reserved_lock(sqlite3_file* file, int* result) {
  return real(file)->pMethods->xCheckReservedLock(real(file), result);
}
int file_control(sqlite3_file* file, int operation, void* argument) {
  return real(file)->pMethods->xFileControl(real(file), operation, argument);
}
int sector_size(sqlite3_file* file) { return real(file)->pMethods->xSectorSize(real(file)); }
int device_characteristics(sqlite3_file* file) {
  return real(file)->pMethods->xDeviceCharacteristics(real(file));
}
int shm_map(sqlite3_file* file, int region, int size, int extend, void volatile** out) {
  return real(file)->pMethods->xShmMap(real(file), region, size, extend, out);
}
int shm_lock(sqlite3_file* file, int offset, int n, int flags) {
  return real(file)->pMethods->xShmLock(real(file), offset, n, flags);
}
void shm_barrier(sqlite3_file* file) { real(file)->pMethods->xShmBarrier(real(file)); }
int shm_unmap(sqlite3_file* file, int remove) {
  return real(file)->pMethods->xShmUnmap(real(file), remove);
}

constexpr sqlite3_io_methods kMethods{2,
                                      close,
                                      read,
                                      write,
                                      truncate,
                                      sync,
                                      file_size,
                                      lock,
                                      unlock,
                                      check_reserved_lock,
                                      file_control,
                                      sector_size,
                                      device_characteristics,
                                      shm_map,
                                      shm_lock,
                                      shm_barrier,
                                      shm_unmap,
                                      nullptr,
                                      nullptr};

int open(sqlite3_vfs*, const char* name, sqlite3_file* file, int flags, int* out_flags) {
  auto* const wrapped = new (file) File{{nullptr}, nullptr, false};
  if (name != nullptr && (flags & (SQLITE_OPEN_MAIN_JOURNAL | SQLITE_OPEN_WAL)) != 0) {
    wrapped->syncs_directory = !std::filesystem::exists(name);
  }
  const int code = state().base->xOpen(state().base, name, real(file), flags, out_flags);
  if (code == SQLITE_OK) {
    wrapped->path = name == nullptr ? nullptr : new std::string(name);
    wrapped->header.pMethods = &kMethods;
  }
  return code;
}

int remove(sqlite3_vfs*, const char* name, int sync) {
  if (!is_locked(name)) {
    ++state().unlocked;
  }
  const int code = state().base->xDelete(state().base, name, sync);
  if (code == SQLITE_OK && !state().image.empty()) {
    state().deleted.push_back(std::filesystem::path(name).filename());
    if (sync != 0) {
      sync_directory();
    }
  }
  return code;
}

}  // namespace

void FaultyVfs::install() {
  State& s = state();
  if (s.base != nullptr) {
    return;
  }
  s.base = sqlite3_vfs_find(nullptr);
  GSTACK_ASSERT(s.base != nullptr);
  s.vfs = *s.base;
  s.vfs.pNext = nullptr;
  s.vfs.zName = "gstack-faulty";
  s.vfs.szOsFile = s.base->szOsFile + static_cast<int>(kRealOffset);
  s.vfs.xOpen = open;
  s.vfs.xDelete = remove;
  GSTACK_ASSERT(sqlite3_vfs_register(&s.vfs, 1) == SQLITE_OK);
}

int FaultyVfs::operations() { return state().operations; }
void FaultyVfs::kill_at(int operation) { state().kill_at = operation; }
void FaultyVfs::stop_at(int operation) { state().stop_at = operation; }
int FaultyVfs::unlocked_operations() { return state().unlocked; }
void FaultyVfs::fail_syncs(bool fail) { state().fail_syncs = fail; }
void FaultyVfs::keep_image(const std::string& directory) { state().image = directory; }

}  // namespace gstack::core::testing
