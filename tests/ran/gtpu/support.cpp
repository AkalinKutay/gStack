#include "tests/ran/gtpu/support.h"

#include <arpa/inet.h>
#include <net/if.h>
#include <poll.h>
#include <sched.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>

namespace gstack::ran::test {
namespace {

void require(bool ok, const char* what) {
  if (!ok) {
    std::perror(what);
    std::abort();
  }
}

socklen_t to_sockaddr(const std::string& address, uint16_t port, sockaddr_storage& out) {
  out = {};
  if (address.find(':') == std::string::npos) {
    auto& v4 = reinterpret_cast<sockaddr_in&>(out);
    v4.sin_family = AF_INET;
    v4.sin_port = htons(port);
    require(inet_pton(AF_INET, address.c_str(), &v4.sin_addr) == 1, "address");
    return sizeof(v4);
  }
  auto& v6 = reinterpret_cast<sockaddr_in6&>(out);
  v6.sin6_family = AF_INET6;
  v6.sin6_port = htons(port);
  require(inet_pton(AF_INET6, address.c_str(), &v6.sin6_addr) == 1, "address");
  return sizeof(v6);
}

struct In6Request {  // in6_ifreq of linux/ipv6.h, which cannot be included with netinet/in.h
  in6_addr address;
  uint32_t prefix_bits;
  int interface;
};

}  // namespace

void enter_network() { require(unshare(CLONE_NEWUSER | CLONE_NEWNET) == 0, "unshare"); }

void set_up_network() {
  const int fd = socket(AF_INET6, SOCK_DGRAM, 0);
  require(fd >= 0, "socket");
  ifreq request{};
  std::strcpy(request.ifr_name, "lo");
  require(ioctl(fd, SIOCGIFFLAGS, &request) == 0, "SIOCGIFFLAGS");
  request.ifr_flags = static_cast<decltype(request.ifr_flags)>(request.ifr_flags | IFF_UP);
  require(ioctl(fd, SIOCSIFFLAGS, &request) == 0, "SIOCSIFFLAGS");
  const int interface = static_cast<int>(if_nametoindex("lo"));
  for (const char* address : {kUpf6, kGnb6}) {
    In6Request v6{.address = {}, .prefix_bits = 128, .interface = interface};
    require(inet_pton(AF_INET6, address, &v6.address) == 1, "address");
    require(ioctl(fd, SIOCSIFADDR, &v6) == 0, "SIOCSIFADDR");
  }
  close(fd);

  cpu_set_t cpus;
  CPU_ZERO(&cpus);
  CPU_SET(static_cast<size_t>(sched_getcpu()), &cpus);
  require(sched_setaffinity(0, sizeof(cpus), &cpus) == 0, "sched_setaffinity");
}

IpAddress ip(const std::string& text) {
  IpAddress out{};
  const bool v6 = text.find(':') != std::string::npos;
  out.len = v6 ? 16 : 4;
  require(inet_pton(v6 ? AF_INET6 : AF_INET, text.c_str(), out.bytes.data()) == 1, "address");
  return out;
}

Pool::Pool(uint32_t block_bytes, uint32_t blocks)
    : memory_(BufferPool::required_bytes(block_bytes, blocks)),
      pool_(std::move(BufferPool::create("test", block_bytes, blocks, memory_)).value()) {
  pool_->bind_owner();
}

BufferPtr Pool::buffer(std::span<const uint8_t> bytes, uint32_t headroom) {
  BufferPtr out = pool_->try_acquire();
  out.set_window(headroom, static_cast<uint32_t>(bytes.size()));
  std::copy(bytes.begin(), bytes.end(), out.bytes().begin());
  return out;
}

std::vector<BufferPtr> Pool::drain() {
  std::vector<BufferPtr> out;
  while (BufferPtr block = pool_->try_acquire()) {
    out.push_back(std::move(block));
  }
  return out;
}

Peer::Peer(const std::string& address, uint16_t port) {
  sockaddr_storage local{};
  const socklen_t size = to_sockaddr(address, port, local);
  fd_ = socket(local.ss_family, SOCK_DGRAM, 0);
  require(fd_ >= 0, "socket");
  require(bind(fd_, reinterpret_cast<sockaddr*>(&local), size) == 0, "bind");
}

Peer::~Peer() { close(fd_); }

void Peer::send(std::span<const uint8_t> datagram, const std::string& to) {
  sockaddr_storage address{};
  const socklen_t size = to_sockaddr(to, kGtpPort, address);
  require(sendto(fd_, datagram.data(), datagram.size(), 0, reinterpret_cast<sockaddr*>(&address),
                 size) == static_cast<ssize_t>(datagram.size()),
          "sendto");
}

std::optional<Datagram> Peer::receive() {
  pollfd polled{fd_, POLLIN, 0};
  if (poll(&polled, 1, 1000) != 1) {
    return std::nullopt;
  }
  sockaddr_storage from{};
  socklen_t from_size = sizeof(from);
  Bytes bytes(65536);
  const ssize_t size =
      recvfrom(fd_, bytes.data(), bytes.size(), 0, reinterpret_cast<sockaddr*>(&from), &from_size);
  require(size >= 0, "recvfrom");
  bytes.resize(static_cast<size_t>(size));
  const bool v6 = from.ss_family == AF_INET6;
  const auto& v4_from = reinterpret_cast<const sockaddr_in&>(from);
  const auto& v6_from = reinterpret_cast<const sockaddr_in6&>(from);
  std::array<char, INET6_ADDRSTRLEN> text{};
  inet_ntop(from.ss_family, v6 ? static_cast<const void*>(&v6_from.sin6_addr) : &v4_from.sin_addr,
            text.data(), text.size());
  return Datagram{text.data(), ntohs(v6 ? v6_from.sin6_port : v4_from.sin_port), std::move(bytes)};
}

size_t Peer::discard() {
  size_t count = 0;
  uint8_t octet = 0;
  while (recv(fd_, &octet, 1, MSG_DONTWAIT) >= 0) {
    ++count;
  }
  return count;
}

Bytes dl_g_pdu(uint32_t teid, uint8_t qfi, std::span<const uint8_t> t_pdu) {
  // Version 1, GTP, E; G-PDU. Then sequence and N-PDU number, unused; the container of 4 octets:
  // PDU Type 0, QFI, no further extension header.
  return Bytes{0x34, 0xFF} + be16(8 + t_pdu.size()) + be32(teid) + Bytes{0, 0, 0, 0x85} +
         Bytes{1, 0x00, qfi, 0} + Bytes(t_pdu.begin(), t_pdu.end());
}

Bytes operator+(Bytes a, const Bytes& b) {
  a.insert(a.end(), b.begin(), b.end());
  return a;
}

Bytes be16(size_t value) { return {static_cast<uint8_t>(value >> 8), static_cast<uint8_t>(value)}; }

Bytes be32(uint32_t value) { return be16(value >> 16) + be16(value & 0xFFFF); }

Bytes pattern(size_t size, uint32_t seed) {
  Bytes out(size);
  for (uint8_t& octet : out) {
    seed = seed * 1103515245 + 12345;
    octet = static_cast<uint8_t>(seed >> 16);
  }
  return out;
}

}  // namespace gstack::ran::test
