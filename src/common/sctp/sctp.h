#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

#include "common/result.h"
#include "common/sctp/transport.h"

namespace gstack {

// Streams asked for in each direction: 0 for signalling without a UE and one for each of 32 UEs,
// so that a lost packet of one UE holds up no other (ran-protocols.md 7.1).
inline constexpr uint16_t kSctpStreams = 33;

// A peer that sends a longer message is disconnected. The longest legitimate one carries a UE
// capability of 16 RRC segments of 9000 octets (TS 38.331 V17.18.0 6.2.2 ULDedicatedMessageSegment,
// TS 38.323 V17.5.0 4.3.1).
inline constexpr size_t kSctpMaxMessageBytes = size_t{256} * 1024;

// Starts an association and does not wait for it: on_connected() or on_closed() tells the outcome,
// for a silent peer after 7 s. Addresses are numeric IPv4. local_address must be one address:
// with 0.0.0.0, SCTP would offer the peer every address of the machine.
Result<std::unique_ptr<ISctpTransport>> sctp_connect(const std::string& local_address,
                                                     const std::string& address, uint16_t port,
                                                     uint16_t streams = kSctpStreams);

class SctpListener {
 public:
  static Result<std::unique_ptr<SctpListener>> create(const std::string& address, uint16_t port,
                                                      uint16_t streams = kSctpStreams);
  SctpListener(const SctpListener&) = delete;
  SctpListener& operator=(const SctpListener&) = delete;
  ~SctpListener();

  int fd() const noexcept { return fd_; }  // readable: an association waits for accept()
  // Null if none is waiting. on_connected() follows with the first on_readable().
  Result<std::unique_ptr<ISctpTransport>> accept();

 private:
  explicit SctpListener(int fd) noexcept : fd_(fd) {}

  int fd_;
};

}  // namespace gstack
