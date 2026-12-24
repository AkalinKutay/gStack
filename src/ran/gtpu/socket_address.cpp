#include "ran/gtpu/socket_address.h"

#include <arpa/inet.h>

#include <algorithm>
#include <array>
#include <cstring>

#include "common/types.h"

namespace gstack::ran::n3 {

bool same_address(const IpAddress& a, const IpAddress& b) noexcept {
  return a.len == b.len && std::equal(a.bytes.begin(), a.bytes.begin() + a.len, b.bytes.begin());
}

// NOLINTNEXTLINE(cppcoreguidelines-pro-type-member-init): the largest member of the union
SocketAddress::SocketAddress(const IpAddress& ip, uint16_t port) noexcept : v6_{} {
  GSTACK_ASSERT(ip.len == 4 || ip.len == 16);
  if (ip.len == 4) {
    v4_.sin_family = AF_INET;
    v4_.sin_port = htons(port);
    std::memcpy(&v4_.sin_addr, ip.bytes.data(), 4);
  } else {
    v6_.sin6_family = AF_INET6;
    v6_.sin6_port = htons(port);
    std::memcpy(&v6_.sin6_addr, ip.bytes.data(), 16);
  }
}

IpAddress SocketAddress::ip() const noexcept {
  IpAddress out{};
  if (family() == AF_INET) {
    out.len = 4;
    std::memcpy(out.bytes.data(), &v4_.sin_addr, 4);
  } else {
    out.len = 16;
    std::memcpy(out.bytes.data(), &v6_.sin6_addr, 16);
  }
  return out;
}

SocketAddress SocketAddress::with_port(uint16_t port) const noexcept {
  SocketAddress out = *this;  // keeps the scope of a link-local address
  if (family() == AF_INET) {
    out.v4_.sin_port = htons(port);
  } else {
    out.v6_.sin6_port = htons(port);
  }
  return out;
}

std::string SocketAddress::text() const {
  std::array<char, INET6_ADDRSTRLEN> out{};
  const IpAddress address = ip();
  inet_ntop(family(), address.bytes.data(), out.data(), out.size());
  return out.data();
}

}  // namespace gstack::ran::n3
