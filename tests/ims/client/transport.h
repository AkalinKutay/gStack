#pragma once

#include <cstdint>
#include <string_view>

#include "common/result.h"
#include "tests/ims/client/aka.h"
#include "tests/ims/client/sec_agree.h"

namespace gstack::ims_client {

enum class Protocol : uint8_t { udp, tcp };

// Between which ports a message travels; both addresses are fixed, so for TCP this also names the
// connection. With IPsec the pair of ports names the SA (TS 33.203 V17.1.0, 7.1).
struct Flow {
  Protocol protocol = Protocol::udp;
  uint16_t local_port = 0;
  uint16_t remote_port = 0;
  friend bool operator==(const Flow&, const Flow&) = default;
};

// SIP sockets of the client towards the P-CSCF. Received messages and broken connections go to the
// Client, not through this interface.
class SipTransport {
 public:
  SipTransport() = default;
  SipTransport(const SipTransport&) = delete;
  SipTransport& operator=(const SipTransport&) = delete;
  virtual ~SipTransport() = default;

  // Opens UDP and TCP on a local port.
  virtual Result<void> open(uint16_t port) = 0;
  virtual void close(uint16_t port) = 0;  // also its connections
  virtual void disconnect(uint16_t local_port, uint16_t remote_port) = 0;
  // A TCP connection that does not exist yet is made.
  virtual Result<void> send(const Flow& flow, std::string_view message) = 0;
};

// The kernel's IPsec state of the UE.
class SaDatabase {
 public:
  SaDatabase() = default;
  SaDatabase(const SaDatabase&) = delete;
  SaDatabase& operator=(const SaDatabase&) = delete;
  virtual ~SaDatabase() = default;

  // From here on the port carries nothing but ESP (TS 33.203, 7.1, "no unprotected messages").
  virtual Result<void> guard(uint16_t port) = 0;
  virtual void unguard(uint16_t port) = 0;
  virtual Result<void> install(const SaSet& sa, const Block& ck, const Block& ik) = 0;
  virtual void remove(const SaSet& sa) = 0;
};

}  // namespace gstack::ims_client
