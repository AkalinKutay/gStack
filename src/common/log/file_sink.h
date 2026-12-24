#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "common/result.h"

namespace gstack::log::detail {

// Log file that is renamed when it is full. Lines are collected until flush().
class FileSink {
 public:
  FileSink() = default;
  FileSink(const FileSink&) = delete;
  FileSink& operator=(const FileSink&) = delete;
  ~FileSink();

  // Continues an existing file.
  Result<void> open(const std::string& path, uint64_t rotate_bytes, uint32_t keep_files);

  // One line with its line feed; it is never split between two files.
  void append(std::string_view line);
  void flush();
  void sync() noexcept;  // to the disk

 private:
  std::string numbered(uint32_t number) const;
  void rotate();
  void report(const char* what, int error);

  std::string path_;
  uint64_t rotate_bytes_ = 0;
  uint32_t keep_files_ = 0;
  int fd_ = -1;
  uint64_t file_bytes_ = 0;  // without pending_
  std::string pending_;
  bool failed_ = false;  // the last write, already reported
};

}  // namespace gstack::log::detail
