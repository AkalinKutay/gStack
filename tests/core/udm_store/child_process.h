#pragma once

#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <csignal>
#include <cstdint>
#include <functional>
#include <optional>

#include "common/types.h"

namespace gstack::core::testing {

// A child process that reports the numbers it is done with.
class Child {
 public:
  using Report = std::function<void(uint64_t)>;
  explicit Child(const std::function<void(const Report&)>& body) {
    std::array<int, 2> ends{};
    GSTACK_ASSERT(::pipe(ends.data()) == 0);
    pid_ = ::fork();
    GSTACK_ASSERT(pid_ >= 0);
    if (pid_ == 0) {
      ::close(ends[0]);
      body([&](uint64_t number) {
        GSTACK_ASSERT(::write(ends[1], &number, sizeof number) == sizeof number);
      });
      ::_exit(0);
    }
    ::close(ends[1]);
    reports_ = ends[0];
  }
  Child(const Child&) = delete;
  Child& operator=(const Child&) = delete;
  ~Child() { ::close(reports_); }

  void kill() const { ::kill(pid_, SIGKILL); }
  // Until the child has stopped itself.
  void wait_for_stop() const {
    int status = 0;
    GSTACK_ASSERT(::waitpid(pid_, &status, WUNTRACED) == pid_ && WIFSTOPPED(status));
  }
  std::optional<uint64_t> next() const {  // empty: the child is gone
    uint64_t number = 0;
    return ::read(reports_, &number, sizeof number) == sizeof number ? std::optional(number)
                                                                     : std::nullopt;
  }
  int wait() const {
    int status = 0;
    GSTACK_ASSERT(::waitpid(pid_, &status, 0) == pid_);
    return status;
  }

 private:
  pid_t pid_ = -1;
  int reports_ = -1;
};

}  // namespace gstack::core::testing
