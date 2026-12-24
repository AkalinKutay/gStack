#include "tests/ims/client/socket_transport.h"

#include <arpa/inet.h>
#include <netinet/tcp.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <optional>
#include <vector>

namespace gstack::ims_client {
namespace {

constexpr size_t kMaxDatagram = 65535;
constexpr int kBacklog = 8;

// An aborted connection leaves nothing behind that could still want to use a removed SA.
void prepare_connection(int fd) {
  const linger abort{.l_onoff = 1, .l_linger = 0};
  setsockopt(fd, SOL_SOCKET, SO_LINGER, &abort, sizeof(abort));
  const int on = 1;
  setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
}

}  // namespace

SocketTransport::SocketTransport(EventLoop& loop, LocalAddress local, std::string pcscf,
                                 Trace trace)
    : loop_(loop), local_(std::move(local)), pcscf_(std::move(pcscf)), trace_(std::move(trace)) {}

SocketTransport::~SocketTransport() {
  while (!connections_.empty()) drop(connections_.begin()->first);
  while (!ports_.empty()) close(ports_.begin()->first);
}

Result<void> SocketTransport::open(uint16_t port) {
  Result<FileDescriptor> udp = bound_socket(SOCK_DGRAM, local_, port);
  if (!udp) return udp.error();
  Result<FileDescriptor> listener = bound_socket(SOCK_STREAM, local_, port);
  if (!listener) return listener.error();
  if (listen(listener.value().get(), kBacklog) != 0) return socket_error("listen", errno);
  Port& entry = ports_[port];
  entry.udp = std::move(udp).value();
  entry.listener = std::move(listener).value();
  Result<void> added =
      loop_.add(entry.udp.get(), EPOLLIN,
                [this, port, fd = entry.udp.get()](uint32_t) { read_datagrams(port, fd); });
  if (added) {
    added = loop_.add(
        entry.listener.get(), EPOLLIN,
        [this, port, fd = entry.listener.get()](uint32_t) { accept_connections(port, fd); });
  }
  if (!added) close(port);
  return added;
}

void SocketTransport::close(uint16_t port) {
  for (auto it = connections_.begin(); it != connections_.end();) {
    const Ports ports = (it++)->first;
    if (ports.first == port) drop(ports);
  }
  const auto it = ports_.find(port);
  if (it == ports_.end()) return;
  loop_.remove(it->second.udp.get());
  loop_.remove(it->second.listener.get());
  ports_.erase(it);
}

void SocketTransport::disconnect(uint16_t local_port, uint16_t remote_port) {
  drop({local_port, remote_port});
}

Result<void> SocketTransport::send(const Flow& flow, std::string_view message) {
  if (flow.protocol == Protocol::udp) {
    const auto it = ports_.find(flow.local_port);
    if (it == ports_.end()) return Error{Errc::invalid_state, "the local port is not open"};
    const sockaddr_in to = socket_address(pcscf_, flow.remote_port);
    if (sendto(it->second.udp.get(), message.data(), message.size(), 0,
               reinterpret_cast<const sockaddr*>(&to), sizeof(to)) < 0) {
      return socket_error("sendto", errno);
    }
  } else {
    const Ports ports{flow.local_port, flow.remote_port};
    const auto it = connections_.find(ports);
    Result<Connection*> connection =
        it != connections_.end() ? Result<Connection*>(it->second.get()) : connect(ports);
    if (!connection) return connection.error();
    connection.value()->unsent.append(message);
    if (connection.value()->connected && !flush(*connection.value())) {
      drop(ports);
      return Error{Errc::io_error, "the TCP connection failed"};
    }
  }
  if (trace_) trace_(true, flow, message);
  return {};
}

void SocketTransport::read_datagrams(uint16_t port, int fd) {
  std::vector<char> buffer(kMaxDatagram);
  while (true) {
    sockaddr_in from{};
    socklen_t size = sizeof(from);
    const ssize_t length =
        recvfrom(fd, buffer.data(), buffer.size(), 0, reinterpret_cast<sockaddr*>(&from), &size);
    if (length < 0) return;
    if (from.sin_addr.s_addr != inet_addr(pcscf_.c_str())) continue;
    const Flow flow{
        .protocol = Protocol::udp, .local_port = port, .remote_port = ntohs(from.sin_port)};
    const std::string_view text(buffer.data(), static_cast<size_t>(length));
    if (text.find_first_not_of("\r\n") == std::string_view::npos) continue;  // keep-alive
    if (trace_) trace_(false, flow, text);
    const Result<SipMessage> message = SipMessage::parse(text);
    if (message) {
      receiver_.on_message(message.value(), flow);
    } else {
      receiver_.on_invalid(message.error().message, flow);
    }
    if (!ports_.contains(port)) return;  // closed by what the message caused
  }
}

void SocketTransport::accept_connections(uint16_t port, int fd) {
  while (true) {
    sockaddr_in from{};
    socklen_t size = sizeof(from);
    FileDescriptor connection(
        accept4(fd, reinterpret_cast<sockaddr*>(&from), &size, SOCK_NONBLOCK | SOCK_CLOEXEC));
    if (connection.get() < 0) return;
    if (from.sin_addr.s_addr != inet_addr(pcscf_.c_str())) continue;
    prepare_connection(connection.get());
    const Ports ports{port, ntohs(from.sin_port)};
    drop(ports);
    static_cast<void>(add_connection(ports, std::move(connection), true));
  }
}

Result<SocketTransport::Connection*> SocketTransport::connect(const Ports& ports) {
  Result<FileDescriptor> fd = bound_socket(SOCK_STREAM, local_, ports.first);
  if (!fd) return fd.error();
  prepare_connection(fd.value().get());
  const sockaddr_in to = socket_address(pcscf_, ports.second);
  if (::connect(fd.value().get(), reinterpret_cast<const sockaddr*>(&to), sizeof(to)) != 0 &&
      errno != EINPROGRESS) {
    return socket_error("connect", errno);
  }
  return add_connection(ports, std::move(fd).value(), false);
}

Result<SocketTransport::Connection*> SocketTransport::add_connection(const Ports& ports,
                                                                     FileDescriptor fd,
                                                                     bool connected) {
  auto connection = std::make_shared<Connection>();
  connection->fd = std::move(fd);
  connection->connected = connected;
  const uint32_t events = connected ? EPOLLIN : EPOLLIN | EPOLLOUT;
  if (Result<void> added = loop_.add(connection->fd.get(), events,
                                     [this, ports](uint32_t e) { on_connection(ports, e); });
      !added) {
    return added.error();
  }
  return connections_.insert_or_assign(ports, std::move(connection)).first->second.get();
}

void SocketTransport::on_connection(const Ports& ports, uint32_t events) {
  const auto it = connections_.find(ports);
  if (it == connections_.end()) return;
  const std::shared_ptr<Connection> connection = it->second;  // the callbacks may drop it
  bool good = true;
  if (!connection->connected) {
    int error = 0;
    socklen_t size = sizeof(error);
    getsockopt(connection->fd.get(), SOL_SOCKET, SO_ERROR, &error, &size);
    good = error == 0;
    connection->connected = good && (events & EPOLLOUT) != 0;
  }
  if (good && connection->connected && (events & EPOLLOUT) != 0) good = flush(*connection);
  if (good && (events & (EPOLLIN | EPOLLHUP | EPOLLERR)) != 0) good = read(ports, *connection);
  if (good) return;
  const auto now = connections_.find(ports);
  if (now == connections_.end() || now->second != connection) return;
  drop(ports);
  receiver_.on_broken(
      {.protocol = Protocol::tcp, .local_port = ports.first, .remote_port = ports.second});
}

bool SocketTransport::flush(Connection& connection) {
  while (!connection.unsent.empty()) {
    const ssize_t sent = ::send(connection.fd.get(), connection.unsent.data(),
                                connection.unsent.size(), MSG_NOSIGNAL);
    if (sent < 0 && errno != EAGAIN) return false;
    if (sent < 0) break;
    connection.unsent.erase(0, static_cast<size_t>(sent));
  }
  loop_.change(connection.fd.get(), connection.unsent.empty() ? EPOLLIN : EPOLLIN | EPOLLOUT);
  return true;
}

bool SocketTransport::read(const Ports& ports, Connection& connection) {
  const Flow flow{
      .protocol = Protocol::tcp, .local_port = ports.first, .remote_port = ports.second};
  std::array<char, 16384> buffer{};
  while (true) {
    const ssize_t length = recv(connection.fd.get(), buffer.data(), buffer.size(), 0);
    if (length < 0) return errno == EAGAIN;
    if (length == 0) return false;
    connection.parser.append({buffer.data(), static_cast<size_t>(length)});
    while (const std::optional<Result<SipMessage>> message = connection.parser.next()) {
      if (!*message) {
        receiver_.on_invalid(message->error().message, flow);
        return false;
      }
      if (trace_) trace_(false, flow, message->value().to_string());
      receiver_.on_message(message->value(), flow);
      // The message may have ended this connection.
      const auto it = connections_.find(ports);
      if (it == connections_.end() || it->second.get() != &connection) return true;
    }
  }
}

void SocketTransport::drop(const Ports& ports) {
  const auto it = connections_.find(ports);
  if (it == connections_.end()) return;
  loop_.remove(it->second->fd.get());
  connections_.erase(it);
}

}  // namespace gstack::ims_client
