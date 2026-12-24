#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "common/result.h"
#include "tests/ims/client/event_loop.h"
#include "tests/ims/client/sip_message.h"
#include "tests/ims/client/sockets.h"
#include "tests/ims/client/transport.h"

namespace gstack::ims_client {

// SIP over UDP and TCP to one P-CSCF. Messages from other addresses are ignored.
class SocketTransport final : public SipTransport {
 public:
  struct Receiver {
    std::function<void(const SipMessage&, const Flow&)> on_message;
    std::function<void(const Flow&)> on_broken;
    std::function<void(const std::string& reason, const Flow&)> on_invalid;
  };
  using Trace = std::function<void(bool sent, const Flow&, std::string_view message)>;

  SocketTransport(EventLoop& loop, LocalAddress local, std::string pcscf, Trace trace);
  ~SocketTransport() override;

  void set_receiver(Receiver receiver) { receiver_ = std::move(receiver); }

  Result<void> open(uint16_t port) override;
  void close(uint16_t port) override;
  void disconnect(uint16_t local_port, uint16_t remote_port) override;
  Result<void> send(const Flow& flow, std::string_view message) override;

 private:
  struct Port {
    FileDescriptor udp;
    FileDescriptor listener;
  };
  struct Connection {
    FileDescriptor fd;
    bool connected = false;
    std::string unsent;
    StreamParser parser;
  };
  using Ports = std::pair<uint16_t, uint16_t>;  // local, remote

  void read_datagrams(uint16_t port, int fd);
  void accept_connections(uint16_t port, int fd);
  Result<Connection*> connect(const Ports& ports);
  Result<Connection*> add_connection(const Ports& ports, FileDescriptor fd, bool connected);
  void on_connection(const Ports& ports, uint32_t events);
  bool flush(Connection& connection);  // false: broken
  bool read(const Ports& ports, Connection& connection);
  void drop(const Ports& ports);

  EventLoop& loop_;
  LocalAddress local_;
  std::string pcscf_;
  Trace trace_;
  Receiver receiver_;
  std::map<uint16_t, Port> ports_;
  std::map<Ports, std::shared_ptr<Connection>> connections_;
};

}  // namespace gstack::ims_client
