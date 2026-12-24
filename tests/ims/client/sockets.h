#pragma once

#include <netinet/in.h>

#include <cstdint>
#include <string>
#include <system_error>
#include <utility>

#include "common/result.h"

namespace gstack::ims_client {

// Owns a file descriptor.
class FileDescriptor {
 public:
  FileDescriptor() = default;
  explicit FileDescriptor(int fd) noexcept : fd_(fd) {}
  FileDescriptor(FileDescriptor&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}
  FileDescriptor& operator=(FileDescriptor&& other) noexcept {
    std::swap(fd_, other.fd_);
    return *this;
  }
  ~FileDescriptor();

  int get() const noexcept { return fd_; }

 private:
  int fd_ = -1;
};

// Where the client's sockets live. IPv4 only, like the ims PDU session (ims.md 2.2).
struct LocalAddress {
  std::string address;
  std::string interface;  // empty: any
};

sockaddr_in socket_address(const std::string& address, uint16_t port) noexcept;
Error socket_error(const char* what, int code);

// Non-blocking socket, bound to the port. type: SOCK_DGRAM or SOCK_STREAM.
Result<FileDescriptor> bound_socket(int type, const LocalAddress& local, uint16_t port);

// First IPv4 address of an interface.
Result<std::string> interface_address(const std::string& interface);

}  // namespace gstack::ims_client
