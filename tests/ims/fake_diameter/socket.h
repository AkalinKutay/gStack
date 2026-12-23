#pragma once

#include <unistd.h>

#include <cstdint>
#include <string>
#include <utility>

#include "common/result.h"

namespace gstack::fake_diameter {

class Fd {
 public:
  Fd() = default;
  explicit Fd(int fd) : fd_(fd) {}
  Fd(Fd&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}
  Fd& operator=(Fd&& other) noexcept {
    std::swap(fd_, other.fd_);
    return *this;
  }
  Fd(const Fd&) = delete;
  Fd& operator=(const Fd&) = delete;
  ~Fd() {
    if (fd_ >= 0) ::close(fd_);
  }

  int get() const { return fd_; }
  bool valid() const { return fd_ >= 0; }

 private:
  int fd_ = -1;
};

Error errno_error(const std::string& what);
Result<Fd> listen_tcp(const std::string& address, uint16_t port);
Result<Fd> connect_tcp(const std::string& address, uint16_t port);
Result<uint16_t> local_port(const Fd& socket);
// Replaces a socket that an earlier run left behind, but no other kind of file.
Result<Fd> listen_unix(const std::string& path);

}  // namespace gstack::fake_diameter
