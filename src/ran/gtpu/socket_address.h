#pragma once

#include <netinet/in.h>
#include <sys/socket.h>

#include <cstdint>
#include <span>
#include <string>

#include "common/rt/rt_path.h"
#include "ran/api/types.h"

namespace gstack::ran::n3 {

// The bytes that are in use.
GSTACK_RT inline std::span<const uint8_t> octets(const IpAddress& ip) noexcept {
  return std::span(ip.bytes).first(ip.len);
}
GSTACK_RT bool same_address(const IpAddress& a, const IpAddress& b) noexcept;

// Address and port as the socket calls take them.
class SocketAddress {
 public:
  static constexpr socklen_t kMaxBytes = sizeof(sockaddr_in6);

  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-member-init): the largest member of the union
  SocketAddress() noexcept : v6_{} {}
  GSTACK_RT SocketAddress(const IpAddress& ip, uint16_t port) noexcept;  // ip.len: 4 | 16

  GSTACK_RT IpAddress ip() const noexcept;
  GSTACK_RT SocketAddress with_port(uint16_t port) const noexcept;
  sockaddr* data() noexcept { return &any_; }
  socklen_t size() const noexcept {
    return any_.sa_family == AF_INET ? sizeof(sockaddr_in) : sizeof(sockaddr_in6);
  }
  int family() const noexcept { return any_.sa_family; }
  std::string text() const;  // without the port

 private:
  union {
    sockaddr any_;
    sockaddr_in v4_;
    sockaddr_in6 v6_;
  };
};

}  // namespace gstack::ran::n3
