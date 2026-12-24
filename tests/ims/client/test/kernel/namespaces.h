#pragma once

#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "tests/ims/client/sip_message.h"
#include "tests/ims/client/sockets.h"

namespace gstack::ims_client {

inline constexpr const char* kUe = "10.46.0.10";
inline constexpr const char* kPcscf = "10.46.0.1";

// Runs a shell command in the namespace of the calling thread; a failure fails the test.
std::string run(const std::string& command);

// Two network namespaces joined by a veth pair: the test's own one is the UE, the other one the
// P-CSCF. XFRM needs this, it does nothing on the loopback interface.
class Namespaces {
 public:
  Namespaces();
  ~Namespaces();
  Namespaces(const Namespaces&) = delete;
  Namespaces& operator=(const Namespaces&) = delete;

  // The thread is in the P-CSCF's namespace while this lives. Sockets stay where they were made.
  class AtPcscf {
   public:
    explicit AtPcscf(const Namespaces& namespaces);
    ~AtPcscf();
    AtPcscf(const AtPcscf&) = delete;
    AtPcscf& operator=(const AtPcscf&) = delete;

   private:
    int ue_;
  };

 private:
  FileDescriptor ue_;
  FileDescriptor pcscf_;
};

// SAs of the P-CSCF, set with "ip xfrm": the keys and selectors are written down here once more,
// apart from the client's code.
struct PeerSecurity {
  std::string integrity;   // e.g. "'hmac(sha1)' 0x<key> 96"
  std::string encryption;  // e.g. "'cbc(aes)' 0x<key>"
};
void add_peer_sas(const Namespaces& namespaces, const PeerSecurity& security, uint16_t port_uc,
                  uint16_t port_us, uint32_t spi_uc, uint32_t spi_us, unsigned number = 0);

// Set number n uses port_pc 5100 + n and SPIs 2^30 + 2 n and the next one; port_ps stays
// (TS 33.203, 7.4.0).
inline constexpr uint16_t kPortPc = 5100;
inline constexpr uint16_t kPortPs = 6100;
inline constexpr uint32_t kSpiPc = 1U << 30;

// The wire between the two, at the P-CSCF's end: takes what leaves it and can send it again.
class Wire {
 public:
  explicit Wire(const Namespaces& namespaces);
  // The next ESP packet from the P-CSCF, with its IP header; empty after 5 s.
  std::vector<uint8_t> next_esp();
  void send(const std::vector<uint8_t>& packet);

 private:
  FileDescriptor socket_;
  int interface_;
};

// SIP sockets in the P-CSCF's namespace. Blocking, with a limit of 5 s that fails the test.
class PeerSockets {
 public:
  struct Received {
    SipMessage message;
    uint16_t local_port = 0;
    uint16_t remote_port = 0;
    int connection = -1;  // for TCP
  };

  PeerSockets(const Namespaces& namespaces, const std::vector<uint16_t>& ports);

  void add(uint16_t port);
  std::optional<Received> receive(int timeout_ms = 5000);
  // An answer over UDP leaves from the given port to the port of the Via.
  void answer(const Received& request, std::string_view status, uint16_t from_port,
              const std::string& headers = "", const std::string& body = "");
  void send(uint16_t from_port, uint16_t to_port, std::string_view text);

 private:
  struct Connection {
    FileDescriptor fd;
    uint16_t local_port = 0;
    uint16_t remote_port = 0;
    StreamParser parser;
  };

  const Namespaces& namespaces_;
  std::map<uint16_t, FileDescriptor> udp_;
  std::map<uint16_t, FileDescriptor> listeners_;
  std::deque<Connection> connections_;
};

}  // namespace gstack::ims_client
