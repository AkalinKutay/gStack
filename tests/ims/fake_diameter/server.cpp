#include "tests/ims/fake_diameter/server.h"

#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>

#include <array>
#include <cerrno>
#include <utility>
#include <vector>

#include "tests/ims/fake_diameter/control.h"

namespace gstack::fake_diameter {
namespace {

constexpr std::chrono::milliseconds kTick{100};

// EWOULDBLOCK is the same number on Linux.
bool would_block() { return errno == EAGAIN || errno == EINTR; }

}  // namespace

Result<std::unique_ptr<Server>> Server::open(Config config, std::vector<Subscriber> subscribers,
                                             EventLog& log) {
  Result<Fd> listener = listen_tcp(config.listen, config.port);
  if (!listener) return listener.error();
  const Result<uint16_t> port = local_port(listener.value());
  if (!port) return port.error();
  Fd control;
  if (!config.control.empty()) {
    Result<Fd> opened = listen_unix(config.control);
    if (!opened) return opened.error();
    control = std::move(opened).value();
  }
  Fd wakeup(::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK));
  if (!wakeup.valid()) return errno_error("eventfd");
  config.node.address = config.listen;
  log.write("listening", JsonObject().add("address", config.listen).add("port", port.value()));
  // The constructor is private, so std::make_unique cannot call it.
  return std::unique_ptr<Server>(new Server(std::move(config), std::move(subscribers), log,
                                            std::move(listener).value(), std::move(control),
                                            std::move(wakeup), port.value()));
}

Server::Server(Config config, std::vector<Subscriber> subscribers, EventLog& log, Fd listener,
               Fd control, Fd wakeup, uint16_t port)
    : node_(std::move(config.node), Hss(std::move(subscribers)), *this, log),
      listener_(std::move(listener)),
      control_(std::move(control)),
      wakeup_(std::move(wakeup)),
      port_(port) {}

void Server::stop() {
  stopped_.store(true, std::memory_order_release);
  const uint64_t one = 1;
  // The counter cannot overflow here, and run() also sees stopped_ after one tick.
  [[maybe_unused]] const ssize_t written = ::write(wakeup_.get(), &one, sizeof one);
}

Result<void> Server::run() {
  while (!stopped_.load(std::memory_order_acquire)) {
    if (Result<void> done = step(kTick); !done) return done;
  }
  return {};
}

Result<void> Server::step(std::chrono::milliseconds timeout) {
  std::vector<pollfd> polled{{wakeup_.get(), POLLIN, 0}, {listener_.get(), POLLIN, 0}};
  polled.push_back({control_.get(), POLLIN, 0});  // poll() skips a negative descriptor
  std::vector<LinkId> links;
  for (const auto& [id, connection] : connections_) {
    const int events =
        (connection.closing ? 0 : POLLIN) | (connection.unsent.empty() ? 0 : POLLOUT);
    polled.push_back({connection.socket.get(), static_cast<int16_t>(events), 0});
    links.push_back(id);
  }
  for (const auto& [fd, client] : clients_) polled.push_back({fd, POLLIN, 0});

  if (::poll(polled.data(), polled.size(), static_cast<int>(timeout.count())) < 0) {
    if (errno == EINTR) return {};
    return errno_error("poll");
  }

  size_t at = 3;
  for (const LinkId id : links) {
    const int events = polled[at++].revents;
    if ((events & POLLOUT) != 0) flush(id);
    if ((events & (POLLIN | POLLHUP | POLLERR)) != 0) receive(id);
  }
  for (; at < polled.size(); ++at) {
    if (polled[at].revents == 0) continue;
    const auto client = clients_.find(polled[at].fd);
    if (!serve_client(client->second)) clients_.erase(client);
  }
  if (polled[1].revents != 0) accept_connection();
  if (polled[2].revents != 0) {
    Fd socket(::accept4(control_.get(), nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK));
    const int fd = socket.get();
    if (socket.valid()) clients_.emplace(fd, Client{std::move(socket), {}});
  }
  node_.on_tick(std::chrono::steady_clock::now());
  return {};
}

void Server::accept_connection() {
  Fd socket(::accept4(listener_.get(), nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK));
  if (!socket.valid()) return;
  const LinkId id = next_link_++;
  connections_[id].socket = std::move(socket);
  node_.on_connect(id, std::chrono::steady_clock::now());
}

void Server::receive(LinkId link) {
  auto found = connections_.find(link);
  if (found == connections_.end() || found->second.closing) return;
  std::array<uint8_t, 16384> buffer{};
  const ssize_t size = ::recv(found->second.socket.get(), buffer.data(), buffer.size(), 0);
  if (size < 0 && would_block()) return;
  if (size <= 0) {
    lose(link, size == 0 ? "closed by the peer" : errno_error("recv").message);
    return;
  }
  found->second.reader.append(ByteView(buffer).first(static_cast<size_t>(size)));
  // A message may close the connection, which ends the loop.
  while (found != connections_.end() && !found->second.closing) {
    const Result<std::optional<Bytes>> frame = found->second.reader.next();
    if (!frame) {
      lose(link, frame.error().message);
      return;
    }
    if (!frame.value()) return;
    node_.on_message(link, *frame.value(), std::chrono::steady_clock::now());
    found = connections_.find(link);
  }
}

void Server::send(LinkId link, const Bytes& message) {
  const auto found = connections_.find(link);
  if (found == connections_.end()) return;
  found->second.unsent.insert(found->second.unsent.end(), message.begin(), message.end());
  flush(link);
}

void Server::flush(LinkId link) {
  const auto found = connections_.find(link);
  if (found == connections_.end()) return;
  Connection& connection = found->second;
  while (!connection.unsent.empty()) {
    const ssize_t size = ::send(connection.socket.get(), connection.unsent.data(),
                                connection.unsent.size(), MSG_NOSIGNAL);
    if (size < 0) {
      // Any other error also shows up in recv(), which reports the loss.
      if (would_block()) return;
      connection.unsent.clear();
      break;
    }
    connection.unsent.erase(connection.unsent.begin(), connection.unsent.begin() + size);
  }
  if (connection.closing) connections_.erase(found);
}

void Server::close(LinkId link) {
  const auto found = connections_.find(link);
  if (found == connections_.end()) return;
  found->second.closing = true;
  flush(link);
}

void Server::lose(LinkId link, const std::string& reason) {
  connections_.erase(link);
  node_.on_disconnect(link, reason);
}

bool Server::serve_client(Client& client) {
  std::array<char, 4096> buffer{};
  const ssize_t size = ::recv(client.socket.get(), buffer.data(), buffer.size(), 0);
  if (size < 0) return would_block();
  if (size == 0) return false;
  client.received.append(buffer.data(), static_cast<size_t>(size));
  for (size_t end = client.received.find('\n'); end != std::string::npos;
       end = client.received.find('\n')) {
    const std::string reply = run_command(node_, client.received.substr(0, end)) + "\n";
    client.received.erase(0, end + 1);
    // A client that does not read its replies is dropped.
    if (::send(client.socket.get(), reply.data(), reply.size(), MSG_NOSIGNAL) !=
        static_cast<ssize_t>(reply.size())) {
      return false;
    }
  }
  return true;
}

}  // namespace gstack::fake_diameter
