#pragma once

#include <cstdint>
#include <span>

namespace gstack {

// TS 38.412 V17.1.0 clause 7; other SCTP payloads would have other values.
inline constexpr uint16_t kNgapPort = 38412;
inline constexpr uint32_t kNgapPpid = 60;

// Called from ISctpTransport::on_readable() only. In every call the handler may send() and close();
// it must not call on_readable(), and only on_closed() may destroy the transport. Both are
// asserted.
class ISctpHandler {
 public:
  virtual ~ISctpHandler() = default;
  // The smaller of the stream counts agreed for the two directions; valid streams are below it.
  // A second call on the same transport means on_closed() and a new connection in one: the peer has
  // restarted the association (RFC 9260 5.2). It has lost its state, and messages sent before may
  // not have arrived.
  virtual void on_connected(uint16_t streams) = 0;
  // ppid in host byte order. The octets are valid until the call returns, also after close(); then
  // the transport wipes them.
  virtual void on_message(uint16_t stream, uint32_t ppid, std::span<const uint8_t>) = 0;
  // The association is gone or could not be set up. Last call; not made after close().
  virtual void on_closed() = 0;
};

// One association: a client, or the server's end of an accepted one. One thread.
class ISctpTransport {
 public:
  virtual ~ISctpTransport() = default;          // like close()
  virtual void set_handler(ISctpHandler*) = 0;  // before the first on_readable()
  // false: no association, no such stream, or no room in the send buffer; nothing was sent.
  virtual bool send(uint16_t stream, uint32_t ppid, std::span<const uint8_t>) = 0;
  // Messages accepted by send() still reach the peer, with one exception: if a message of the peer
  // has arrived only in part, the kernel aborts the association and what is on its way is lost.
  virtual void close() = 0;
  // For a level-triggered epoll; -1 once closed. A closed descriptor has left its epoll set.
  virtual int fd() const noexcept = 0;
  virtual void on_readable() = 0;  // on EPOLLIN, EPOLLERR and EPOLLHUP
};

}  // namespace gstack
