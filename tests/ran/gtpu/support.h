#pragma once

#include <netinet/in.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "common/buffer/pool.h"
#include "common/types.h"
#include "ran/api/interfaces.h"

namespace gstack::ran::test {

using Bytes = std::vector<uint8_t>;

inline constexpr const char* kUpf = "127.0.0.1";
inline constexpr const char* kGnb = "127.0.0.2";
inline constexpr const char* kUpf6 = "fd00::1";
inline constexpr const char* kGnb6 = "fd00::2";
inline constexpr uint16_t kGtpPort = 2152;  // TS 29.281 V17.5.0 4.4.2

// Moves the process, which must not have threads, into a network of its own.
void enter_network();
// Brings the loopback device of that network up, gives it the IPv6 addresses and keeps the process
// on one CPU: packets then arrive in the order in which they were sent, whoever sent them.
void set_up_network();

IpAddress ip(const std::string& text);

// A pool with its memory. It aborts at the end if a block is missing.
class Pool {
 public:
  Pool(uint32_t block_bytes, uint32_t blocks);
  BufferPool& operator*() noexcept { return *pool_; }
  BufferPtr buffer(std::span<const uint8_t> bytes, uint32_t headroom = 0);
  std::vector<BufferPtr> drain();  // all free blocks

 private:
  AlignedVector<std::byte> memory_;
  std::unique_ptr<BufferPool> pool_;
};

struct Datagram {
  std::string from;
  uint16_t port;
  Bytes bytes;
  friend bool operator==(const Datagram&, const Datagram&) = default;
};

// The other end of N3: a plain socket that knows nothing of GTP-U. Its messages are written octet
// by octet in the tests.
class Peer {
 public:
  explicit Peer(const std::string& address = kUpf, uint16_t port = kGtpPort);
  Peer(const Peer&) = delete;
  Peer& operator=(const Peer&) = delete;
  ~Peer();

  void send(std::span<const uint8_t> datagram, const std::string& to = kGnb);
  // The next one; nullopt: none within a second.
  std::optional<Datagram> receive();
  size_t discard();  // whatever has arrived; returns how many
  int fd() const noexcept { return fd_; }

 private:
  int fd_;
};

// A G-PDU with a DL PDU Session Container that holds the QFI only: figures 5.1-1 and 5.2.2.7-1 of
// TS 29.281, figure 5.5.2.1-1 of TS 38.415 V17.1.0.
Bytes dl_g_pdu(uint32_t teid, uint8_t qfi, std::span<const uint8_t> t_pdu);

Bytes operator+(Bytes a, const Bytes& b);
Bytes be16(size_t value);
Bytes be32(uint32_t value);
Bytes pattern(size_t size, uint32_t seed = 1);

}  // namespace gstack::ran::test
