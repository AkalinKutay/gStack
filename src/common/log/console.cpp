#include "common/log/console.h"

#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <climits>

namespace gstack::log::detail {
namespace {

// Opens what stderr shows once more: O_NONBLOCK on stderr itself would hold for every process that
// shares it, for example the shell. -1: not possible.
int open_stderr_again() noexcept {
  constexpr int kFlags = O_WRONLY | O_NONBLOCK | O_NOCTTY | O_CLOEXEC;
  const int again = open("/proc/self/fd/2", kFlags);
  unsigned wanted = 0;
  if (again >= 0 || ioctl(STDERR_FILENO, TIOCGDEV, &wanted) != 0) {
    return again;
  }
  // No /proc, or the terminal belongs to another user, as after su. Everybody may open the
  // controlling terminal, which is not always the one of stderr.
  const int controlling = open("/dev/tty", kFlags);
  unsigned found = 0;
  if (controlling >= 0 && (ioctl(controlling, TIOCGDEV, &found) != 0 || found != wanted)) {
    close(controlling);
    return -1;
  }
  return controlling;
}

}  // namespace

size_t write_stderr(std::string_view text, int wait_ms) noexcept {
  struct stat status {};
  if (text.empty() || fstat(STDERR_FILENO, &status) != 0) {
    return 0;
  }
  // A socket cannot be opened again, but send() has a flag. A file never makes the writer wait, and
  // opened again it would be written from its beginning. Not kept open: stderr may be redirected.
  const bool socket = S_ISSOCK(status.st_mode);
  const int again = socket || S_ISREG(status.st_mode) ? -1 : open_stderr_again();
  if (again < 0 && isatty(STDERR_FILENO) != 0) {
    return 0;  // POLLOUT of a terminal says that there is some room, not how much
  }
  const int fd = again >= 0 ? again : STDERR_FILENO;

  size_t written = 0;
  int waited_ms = 0;
  while (written < text.size()) {
    pollfd stream{.fd = fd, .events = POLLOUT, .revents = 0};
    // An error comes with POLLOUT as well: writing to a pipe that nobody has open any more would
    // end the process with SIGPIPE.
    if (poll(&stream, 1, wait_ms) != 1 || stream.revents != POLLOUT) {
      break;
    }
    // PIPE_BUF for a pipe that could not be opened again: when it is ready it takes that much at
    // once (pipe(7)).
    const char* const rest = text.data() + written;
    const size_t size = std::min<size_t>(text.size() - written, PIPE_BUF);
    const ssize_t n =
        socket ? send(fd, rest, size, MSG_DONTWAIT | MSG_NOSIGNAL) : write(fd, rest, size);
    if (n > 0) {
      written += static_cast<size_t>(n);
      waited_ms = 0;
    } else if (n < 0 && errno == EAGAIN && waited_ms < wait_ms) {
      poll(nullptr, 0, 1);  // ready, but without room for the next character
      ++waited_ms;
    } else if (n == 0 || errno != EINTR) {
      break;
    }
  }
  if (again >= 0) {
    close(again);
  }
  return written;
}

void occupy_closed_stderr() noexcept {
  if (fcntl(STDERR_FILENO, F_GETFD) >= 0) {
    return;
  }
  const int null = open("/dev/null", O_WRONLY);
  if (null >= 0 && null != STDERR_FILENO) {
    dup2(null, STDERR_FILENO);
    close(null);
  }
}

void Console::append(std::string_view line) {
  if (waiting_.size() + line.size() > kMaxWaiting) {
    ++left_out_;
    return;
  }
  if (left_out_ != 0) {
    waiting_ +=
        "log: the console was not read, lines left out: " + std::to_string(left_out_) + "\n";
    left_out_ = 0;
  }
  waiting_ += line;
}

void Console::flush(int wait_ms) { waiting_.erase(0, write_stderr(waiting_, wait_ms)); }

}  // namespace gstack::log::detail
