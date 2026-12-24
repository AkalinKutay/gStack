#include "common/log/file_sink.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <system_error>
#include <utility>

#include "common/log/console.h"

namespace gstack::log::detail {
namespace {

std::string describe(int error) { return std::generic_category().message(error); }

int open_file(const std::string& path, int extra_flags) noexcept {
  return open(path.c_str(), O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC | extra_flags,
              S_IRUSR | S_IWUSR | S_IRGRP);
}

}  // namespace

FileSink::~FileSink() {
  if (fd_ >= 0) {
    close(fd_);
  }
}

Result<void> FileSink::open(const std::string& path, uint64_t rotate_bytes, uint32_t keep_files) {
  path_ = path;
  rotate_bytes_ = rotate_bytes;
  keep_files_ = keep_files;
  fd_ = open_file(path, 0);
  struct stat status {};
  if (fd_ < 0 || fstat(fd_, &status) != 0) {
    const int error = errno;
    return Error{error == EACCES || error == EPERM ? Errc::permission_denied : Errc::io_error,
                 "log: cannot open " + path + ": " + describe(error)};
  }
  file_bytes_ = static_cast<uint64_t>(status.st_size);
  return {};
}

void FileSink::append(std::string_view line) {
  const uint64_t used = file_bytes_ + pending_.size();
  if (rotate_bytes_ != 0 && used != 0 && used + line.size() > rotate_bytes_) {
    flush();
    rotate();
  }
  pending_ += line;
}

void FileSink::flush() {
  std::string_view rest = pending_;
  while (!rest.empty()) {
    const ssize_t n = write(fd_, rest.data(), rest.size());
    if (n >= 0) {
      rest.remove_prefix(static_cast<size_t>(n));
      file_bytes_ += static_cast<uint64_t>(n);
      failed_ = false;
    } else if (errno != EINTR) {
      report("cannot write, messages are lost", errno);
      break;
    }
  }
  pending_.clear();
}

void FileSink::sync() noexcept { fdatasync(fd_); }

std::string FileSink::numbered(uint32_t number) const {
  return number == 0 ? path_ : path_ + "." + std::to_string(number);
}

void FileSink::rotate() {
  for (uint32_t number = keep_files_; number > 0; --number) {
    if (std::rename(numbered(number - 1).c_str(), numbered(number).c_str()) != 0 &&
        errno != ENOENT) {
      report("cannot rename", errno);
    }
  }
  // O_TRUNC: without files to keep, and after a failed rename, the full file is still there. The
  // limit protects the disk, so it holds in these cases too.
  const int fd = open_file(path_, O_TRUNC);
  if (fd < 0) {
    report("cannot start a new file", errno);  // the old one stays open and grows
    return;
  }
  close(std::exchange(fd_, fd));
  file_bytes_ = 0;
}

// stderr: the log itself is what does not work. Once per series of failures.
void FileSink::report(const char* what, int error) {
  if (!std::exchange(failed_, true)) {
    write_stderr("error: log: " + path_ + ": " + what + ": " + describe(error) + "\n");
  }
}

}  // namespace gstack::log::detail
