#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace gstack::log::detail {

// Writes to stderr only as long as it takes the text without waiting: whoever reads it may have
// stopped, for example a terminal after Ctrl-S. Returns the number of bytes written; waits up to
// wait_ms for room in between.
size_t write_stderr(std::string_view text, int wait_ms = 0) noexcept;

// If stderr is closed, the next file or socket would get its number and then the console output.
// Opens /dev/null in its place.
void occupy_closed_stderr() noexcept;

// The console output of the log thread.
class Console {
 public:
  // One line with its line feed. Lines wait for a slow reader up to a limit; then they are left out
  // and counted.
  void append(std::string_view line);
  void flush(int wait_ms = 0);

 private:
  static constexpr size_t kMaxWaiting = size_t{256} << 10;

  std::string waiting_;
  size_t left_out_ = 0;
};

}  // namespace gstack::log::detail
