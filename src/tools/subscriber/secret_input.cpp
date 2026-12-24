#include "tools/subscriber/secret_input.h"

#include <poll.h>
#include <sys/signalfd.h>
#include <termios.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <optional>
#include <string>

namespace gstack::tools {
namespace {

// Switches the echo off, and back on however the program ends. ISIG goes too, as in getpass(3): ^C
// is a wrong key then, not a signal. Signals from outside wait: they end the read, and when the
// echo is back they do what they always do.
class NoEcho {
 public:
  NoEcho() noexcept {
    sigset_t signals;
    sigemptyset(&signals);
    for (const int signal : {SIGHUP, SIGINT, SIGQUIT, SIGTERM}) {
      sigaddset(&signals, signal);
    }
    blocked_ = ::pthread_sigmask(SIG_BLOCK, &signals, &old_signals_) == 0;
    signals_ = ::signalfd(-1, &signals, SFD_CLOEXEC);
    if (blocked_ && signals_ >= 0 && ::tcgetattr(STDIN_FILENO, &old_) == 0) {
      termios quiet = old_;
      quiet.c_lflag &= ~static_cast<tcflag_t>(ECHO | ISIG);
      changed_ = ::tcsetattr(STDIN_FILENO, TCSAFLUSH, &quiet) == 0;
    }
  }
  NoEcho(const NoEcho&) = delete;
  NoEcho& operator=(const NoEcho&) = delete;
  ~NoEcho() {
    if (changed_) {
      ::tcsetattr(STDIN_FILENO, TCSAFLUSH, &old_);
      std::fputc('\n', stderr);
    }
    if (signals_ >= 0) {
      ::close(signals_);
    }
    if (blocked_) {
      ::pthread_sigmask(SIG_SETMASK, &old_signals_, nullptr);  // a signal that waits arrives here
    }
  }
  bool active() const noexcept { return changed_; }

  // Waits for input. false: a signal came first
  bool wait_for_input() const noexcept {
    std::array<pollfd, 2> events{{{signals_, POLLIN, 0}, {STDIN_FILENO, POLLIN, 0}}};
    while (::poll(events.data(), events.size(), -1) < 0 && errno == EINTR) {
    }
    return events[0].revents == 0;
  }

 private:
  termios old_{};
  sigset_t old_signals_{};
  int signals_ = -1;
  bool blocked_ = false;
  bool changed_ = false;
};

// One octet per call: a buffer would keep the rest of the input. Empty: end of the input.
Result<std::optional<char>> read_character(const NoEcho* terminal = nullptr) {
  char c = 0;
  for (;;) {
    if (terminal != nullptr && !terminal->wait_for_input()) {
      return Error{Errc::io_error, "interrupted"};
    }
    const ssize_t count = ::read(STDIN_FILENO, &c, 1);
    if (count == 1) {
      return std::optional(c);
    }
    if (count == 0) {
      return std::optional<char>();
    }
    if (errno != EINTR) {
      return Error{Errc::io_error, "cannot read the standard input"};
    }
  }
}

bool is_space(char c) { return c == ' ' || c == '\t' || c == '\r'; }

std::optional<uint8_t> nibble(char c) {
  if (c >= '0' && c <= '9') {
    return static_cast<uint8_t>(c - '0');
  }
  if (c >= 'a' && c <= 'f') {
    return static_cast<uint8_t>(c - 'a' + 10);
  }
  if (c >= 'A' && c <= 'F') {
    return static_cast<uint8_t>(c - 'A' + 10);
  }
  return std::nullopt;
}

}  // namespace

Result<core::SecretBuffer<32>> SecretInput::read_key(std::string_view name) {
  const std::string label(name);
  const auto wrong = [&](const char* reason) {
    return Error{Errc::invalid_argument, label + ": " + reason};
  };
  std::optional<NoEcho> no_echo;
  if (::isatty(STDIN_FILENO) == 1) {
    no_echo.emplace();
    if (!no_echo->active()) {
      return Error{Errc::io_error, "cannot switch off the echo of the terminal"};
    }
    std::fprintf(stderr, "%s (hexadecimal): ", label.c_str());
  }

  core::SecretBuffer<32> key;
  size_t digits = 0;
  bool ended = false;  // a space after the key
  for (;;) {
    const Result<std::optional<char>> next = read_character(no_echo ? &*no_echo : nullptr);
    if (!next) {
      return next.error();
    }
    const std::optional<char> c = next.value();
    if (!c || *c == '\n') {
      break;
    }
    if (is_space(*c)) {
      ended = digits != 0;
      continue;
    }
    const std::optional<uint8_t> value = nibble(*c);
    if (!value || ended) {
      return wrong("not a hexadecimal number");
    }
    if (digits == 64) {
      return wrong("longer than 32 octets");
    }
    if (digits % 2 == 0) {
      key.resize(digits / 2 + 1);
    }
    uint8_t& octet = key.bytes()[digits / 2];
    octet = static_cast<uint8_t>(octet << 4 | *value);
    ++digits;
  }
  if (digits == 0) {
    return wrong("missing on the standard input");
  }
  if (digits % 2 != 0) {
    return wrong("the number of digits is odd");
  }
  return key;
}

Result<void> SecretInput::finish() {
  if (::isatty(STDIN_FILENO) == 1) {
    return {};
  }
  for (;;) {
    const Result<std::optional<char>> c = read_character();
    if (!c) {
      return c.error();
    }
    if (!c.value()) {
      return {};
    }
    if (*c.value() != '\n' && !is_space(*c.value())) {
      return Error{Errc::invalid_argument, "more lines on the standard input than keys"};
    }
  }
}

}  // namespace gstack::tools
