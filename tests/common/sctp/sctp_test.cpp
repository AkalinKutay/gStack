// The program runs itself again inside "unshare -Urn": a network of its own, no privilege needed.
// The other end is a plain kernel socket where the test is about the protocol, and a second
// transport where it is about the interface.

#include "common/sctp/sctp.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <gtest/gtest.h>
#include <linux/if_ether.h>
#include <linux/if_packet.h>
#include <net/if.h>
#include <netinet/in.h>
#include <netinet/sctp.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <climits>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <numeric>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "common/sctp/transport.h"
#include "tests/common/memory_search.h"

namespace gstack {
namespace {

using Octets = std::vector<uint8_t>;

constexpr const char* kServer = "127.0.0.1";
constexpr const char* kClient = "127.0.0.2";

Octets text(const std::string& in) { return {in.begin(), in.end()}; }

Octets pattern(size_t size) {
  Octets out(size);
  uint32_t value = 1;
  for (uint8_t& octet : out) {
    value = value * 1103515245 + 12345;
    octet = static_cast<uint8_t>(value >> 16);
  }
  return out;
}

void set_loopback(bool up) {
  const int fd = socket(AF_INET, SOCK_DGRAM, 0);
  ifreq request{};
  std::strcpy(request.ifr_name, "lo");
  ASSERT_EQ(ioctl(fd, SIOCGIFFLAGS, &request), 0);
  const int flags = up ? request.ifr_flags | IFF_UP : request.ifr_flags & ~IFF_UP;
  request.ifr_flags = static_cast<decltype(request.ifr_flags)>(flags);
  ASSERT_EQ(ioctl(fd, SIOCSIFFLAGS, &request), 0);
  close(fd);
}

sockaddr_in socket_address(const char* address, uint16_t port) {
  sockaddr_in out{};
  out.sin_family = AF_INET;
  out.sin_port = htons(port);
  EXPECT_EQ(inet_pton(AF_INET, address, &out.sin_addr), 1);
  return out;
}

struct Received {
  uint16_t stream;
  uint32_t ppid;
  Octets data;
  bool operator==(const Received&) const = default;
};

class Recorder : public ISctpHandler {
 public:
  void on_connected(uint16_t count) override { streams.push_back(count); }
  void on_message(uint16_t stream, uint32_t ppid, std::span<const uint8_t> data) override {
    received.push_back({stream, ppid, {data.begin(), data.end()}});
  }
  void on_closed() override {
    ++closed;
    if (after_closed) {
      after_closed();
    }
  }

  std::vector<uint16_t> streams;  // one entry per on_connected()
  std::vector<Received> received;
  int closed = 0;
  std::function<void()> after_closed;
};

using Transports = std::vector<ISctpTransport*>;

// A level-triggered event loop over the open transports. false: done() was not true in time.
bool run_until(const Transports& transports, const std::function<bool()>& done,
               std::chrono::milliseconds limit = std::chrono::seconds(20)) {
  const auto end = std::chrono::steady_clock::now() + limit;
  while (!done()) {
    if (std::chrono::steady_clock::now() > end) {
      return false;
    }
    std::vector<pollfd> polled;
    Transports open;
    for (ISctpTransport* transport : transports) {
      if (transport->fd() >= 0) {
        polled.push_back({transport->fd(), POLLIN, 0});
        open.push_back(transport);
      }
    }
    poll(polled.data(), polled.size(), 10);
    for (size_t i = 0; i < polled.size(); ++i) {
      if (polled[i].revents != 0) {
        open[i]->on_readable();
      }
    }
  }
  return true;
}

// These three throw, which fails the test: no caller can go on without the object.
std::unique_ptr<SctpListener> listen(uint16_t streams = kSctpStreams) {
  auto listener = SctpListener::create(kServer, kNgapPort, streams);
  if (!listener) {
    throw std::runtime_error("no listener: " + listener.error().message);
  }
  return std::move(listener).value();
}

std::unique_ptr<ISctpTransport> connect(uint16_t streams = kSctpStreams) {
  auto transport = sctp_connect(kClient, kServer, kNgapPort, streams);
  if (!transport) {
    throw std::runtime_error("no client: " + transport.error().message);
  }
  return std::move(transport).value();
}

std::unique_ptr<ISctpTransport> accept(SctpListener& listener) {
  pollfd polled{listener.fd(), POLLIN, 0};
  EXPECT_EQ(poll(&polled, 1, 5000), 1);
  auto transport = listener.accept();
  if (!transport) {
    throw std::runtime_error("no server end: " + transport.error().message);
  }
  if (transport.value() == nullptr) {
    throw std::runtime_error("no server end: no client is waiting");
  }
  return std::move(transport).value();
}

// Client and accepted server end, both connected.
struct Pair {
  explicit Pair(uint16_t client_streams = kSctpStreams, uint16_t server_streams = kSctpStreams)
      : listener(listen(server_streams)), client(connect(client_streams)) {
    client->set_handler(&at_client);
    server = accept(*listener);
    server->set_handler(&at_server);
    EXPECT_TRUE(run([&] { return !at_client.streams.empty() && !at_server.streams.empty(); }));
  }
  bool run(const std::function<bool()>& done) {
    return run_until({client.get(), server.get()}, done);
  }

  std::unique_ptr<SctpListener> listener;
  std::unique_ptr<ISctpTransport> client, server;
  Recorder at_client, at_server;
};

// A blocking one-to-one socket, used without the code under test.
class PlainSocket {
 public:
  PlainSocket() : fd_(socket(AF_INET, SOCK_STREAM, IPPROTO_SCTP)) {
    EXPECT_GE(fd_, 0);
    const timeval limit{.tv_sec = 10, .tv_usec = 0};
    setsockopt(fd_, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof(limit));
    sctp_event_subscribe events{};
    events.sctp_data_io_event = 1;
    setsockopt(fd_, IPPROTO_SCTP, SCTP_EVENTS, &events, sizeof(events));
  }
  PlainSocket(const PlainSocket&) = delete;
  PlainSocket& operator=(const PlainSocket&) = delete;
  ~PlainSocket() {
    if (fd_ >= 0) {
      ::close(fd_);
    }
  }

  int fd() const { return fd_; }
  bool connect(uint16_t local_port = 0) {
    const int on = 1;
    setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
    sockaddr_in local = socket_address(kClient, local_port);
    sockaddr_in peer = socket_address(kServer, kNgapPort);
    return bind(fd_, reinterpret_cast<sockaddr*>(&local), sizeof(local)) == 0 &&
           ::connect(fd_, reinterpret_cast<sockaddr*>(&peer), sizeof(peer)) == 0;
  }
  // ppid as it goes over the wire: the kernel does not convert it.
  bool send(uint16_t stream, uint32_t ppid_on_wire, const Octets& data, uint32_t lifetime_ms = 0) {
    return sctp_sendmsg(fd_, data.data(), data.size(), nullptr, 0, ppid_on_wire, 0, stream,
                        lifetime_ms, 0) >= 0;
  }
  // Empty data: the association has ended.
  Received receive() {
    Octets data(300'000);
    sctp_sndrcvinfo info{};
    int flags = 0;
    const ssize_t size =
        sctp_recvmsg(fd_, data.data(), data.size(), nullptr, nullptr, &info, &flags);
    data.resize(size > 0 ? static_cast<size_t>(size) : 0);
    return {info.sinfo_stream, info.sinfo_ppid, data};
  }
  void abort() {
    const linger now{.l_onoff = 1, .l_linger = 0};
    setsockopt(fd_, SOL_SOCKET, SO_LINGER, &now, sizeof(now));
    ::close(std::exchange(fd_, -1));
  }

 private:
  int fd_;
};

// Reads SCTP packets from the wire.
class Capture {
 public:
  struct Chunk {
    uint32_t source;  // IPv4, host byte order
    Octets octets;    // from the chunk type on (RFC 9260 3.2)
  };

  Capture() : fd_(socket(AF_PACKET, SOCK_DGRAM | SOCK_NONBLOCK, htons(ETH_P_IP))) {
    EXPECT_GE(fd_, 0);
  }
  Capture(const Capture&) = delete;
  Capture& operator=(const Capture&) = delete;
  ~Capture() { ::close(fd_); }

  std::vector<Chunk> chunks(uint8_t type) {
    std::vector<Chunk> out;
    Octets packet(70'000);
    sockaddr_ll from{};
    socklen_t from_size = sizeof(from);
    ssize_t size = 0;
    while ((size = recvfrom(fd_, packet.data(), packet.size(), 0,
                            reinterpret_cast<sockaddr*>(&from), &from_size)) > 0) {
      const size_t ip_header = size_t{packet[0]} % 16 * 4;
      if (from.sll_pkttype == PACKET_OUTGOING || packet[9] != IPPROTO_SCTP) {
        continue;  // the loopback device shows every packet twice
      }
      const uint32_t source = (uint32_t{packet[12]} << 24) | (uint32_t{packet[13]} << 16) |
                              (uint32_t{packet[14]} << 8) | packet[15];
      size_t at = ip_header + 12;
      while (at + 4 <= static_cast<size_t>(size)) {
        const size_t length = size_t{packet[at + 2]} * 256 + packet[at + 3];
        if (length < 4 || at + length > static_cast<size_t>(size)) {
          ADD_FAILURE() << "broken chunk";
          break;
        }
        if (packet[at] == type) {
          const auto start = packet.begin() + static_cast<std::ptrdiff_t>(at);
          out.push_back({source, Octets(start, start + static_cast<std::ptrdiff_t>(length))});
        }
        at += (length + 3) / 4 * 4;
      }
    }
    return out;
  }

 private:
  int fd_;
};

class Sctp : public testing::Test {
 protected:
  static void SetUpTestSuite() {
    set_loopback(true);
    // Nobody reads from this interface: no packet gets an answer.
    // NOLINTNEXTLINE(concurrency-mt-unsafe): there is one thread
    ASSERT_EQ(std::system("ip tuntap add mode tun name silent && ip link set silent up &&"
                          "ip addr add 10.9.9.1/24 dev silent"),
              0);
  }
  static void TearDownTestSuite() {
    // NOLINTNEXTLINE(concurrency-mt-unsafe): there is one thread
    EXPECT_EQ(std::system("ip link del silent"), 0);
  }
  static constexpr const char* kNextToSilent = "10.9.9.1";
  static constexpr const char* kSilent = "10.9.9.2";
};

// --- Protocol, as seen on the wire (RFC 9260 3.3.1, 3.3.2; TS 38.412 V17.1.0 clause 7)

TEST_F(Sctp, PpidAndStreamOnTheWire) {
  Capture capture;
  Pair pair;
  const std::vector<Capture::Chunk> inits = capture.chunks(1);
  ASSERT_EQ(inits.size(), 1U);
  EXPECT_EQ(inits[0].source, 0x7F000002U);  // the local address asked for
  // Type, flags, length, initiate tag, receiver window; then outbound and inbound streams.
  EXPECT_EQ(Octets(inits[0].octets.begin() + 12, inits[0].octets.begin() + 16),
            (Octets{0, 33, 0, 33}));

  const Octets uplink{0x00, 0x15, 0x00, 0x01};
  const Octets downlink{0x20, 0x15, 0x00, 0x02, 0x03};
  ASSERT_TRUE(pair.client->send(0, kNgapPpid, uplink));
  ASSERT_TRUE(pair.client->send(32, kNgapPpid, uplink));
  ASSERT_TRUE(pair.server->send(7, kNgapPpid, downlink));
  ASSERT_TRUE(pair.client->send(1, 0x01020304, uplink));
  ASSERT_TRUE(pair.run(
      [&] { return pair.at_server.received.size() == 3 && pair.at_client.received.size() == 1; }));

  // Type 0, flags B and E (unfragmented), length, TSN, stream identifier, stream sequence number,
  // payload protocol identifier, data.
  std::vector<Octets> seen;
  for (const Capture::Chunk& data : capture.chunks(0)) {
    EXPECT_EQ(data.octets[1] & 0x03, 0x03);
    seen.emplace_back(data.octets.begin() + 8, data.octets.end());
  }
  const std::vector<Octets> expected{
      {0, 0, 0, 0, 0, 0, 0, 60, 0x00, 0x15, 0x00, 0x01},
      {0, 32, 0, 0, 0, 0, 0, 60, 0x00, 0x15, 0x00, 0x01},
      {0, 7, 0, 0, 0, 0, 0, 60, 0x20, 0x15, 0x00, 0x02, 0x03},
      {0, 1, 0, 0, 1, 2, 3, 4, 0x00, 0x15, 0x00, 0x01},
  };
  EXPECT_EQ(seen, expected);
}

TEST_F(Sctp, UnderstandsAForeignPeer) {
  const auto listener = listen();
  PlainSocket peer;
  ASSERT_TRUE(peer.connect());
  const auto server = accept(*listener);
  Recorder at_server;
  server->set_handler(&at_server);
  ASSERT_TRUE(peer.send(3, htonl(60), text("from the peer")));
  ASSERT_TRUE(run_until({server.get()}, [&] { return at_server.received.size() == 1; }));
  EXPECT_EQ(at_server.received[0], (Received{3, 60, text("from the peer")}));

  ASSERT_TRUE(server->send(4, 60, text("to the peer")));
  EXPECT_EQ(peer.receive(), (Received{4, htonl(60), text("to the peer")}));
}

// --- Association

TEST_F(Sctp, StreamCountIsTheSmallerOne) {
  {
    Pair pair(5, 33);
    EXPECT_EQ(pair.at_client.streams, std::vector<uint16_t>{5});
    EXPECT_EQ(pair.at_server.streams, std::vector<uint16_t>{5});
    EXPECT_FALSE(pair.server->send(5, kNgapPpid, text("x")));
    EXPECT_TRUE(pair.server->send(4, kNgapPpid, text("x")));
  }
  {
    Pair pair(33, 2);
    EXPECT_EQ(pair.at_client.streams, std::vector<uint16_t>{2});
    EXPECT_EQ(pair.at_server.streams, std::vector<uint16_t>{2});
  }
}

// Other implementations ask for different numbers in the two directions.
TEST_F(Sctp, StreamCountCoversBothDirections) {
  const auto listener = listen();
  for (const auto& [outbound, inbound] : {std::pair{3, 10}, std::pair{10, 3}}) {
    PlainSocket peer;
    sctp_initmsg init{};
    init.sinit_num_ostreams = static_cast<uint16_t>(outbound);
    init.sinit_max_instreams = static_cast<uint16_t>(inbound);
    ASSERT_EQ(setsockopt(peer.fd(), IPPROTO_SCTP, SCTP_INITMSG, &init, sizeof(init)), 0);
    ASSERT_TRUE(peer.connect());
    const auto server = accept(*listener);
    Recorder at_server;
    server->set_handler(&at_server);
    EXPECT_FALSE(server->send(0, kNgapPpid, text("x")));  // on_connected() comes first
    ASSERT_TRUE(run_until({server.get()}, [&] { return !at_server.streams.empty(); }));
    EXPECT_EQ(at_server.streams, std::vector<uint16_t>{3});
  }
}

template <class T>
T option(int fd, int name) {
  T value{};
  socklen_t size = sizeof(value);
  EXPECT_EQ(getsockopt(fd, IPPROTO_SCTP, name, &value, &size), 0);
  return value;
}

TEST_F(Sctp, SocketsHaveTheOptions) {
  Pair pair;
  for (const int fd : {pair.client->fd(), pair.server->fd()}) {
    SCOPED_TRACE(fd == pair.server->fd() ? "accepted" : "client");
    EXPECT_EQ(option<int>(fd, SCTP_NODELAY), 1);
    EXPECT_NE(fcntl(fd, F_GETFL) & O_NONBLOCK, 0);
    EXPECT_NE(fcntl(fd, F_GETFD) & FD_CLOEXEC, 0);

    // How fast a silent loss is noticed (ran-protocols.md 7.1).
    const auto timeout = option<sctp_rtoinfo>(fd, SCTP_RTOINFO);
    EXPECT_EQ(timeout.srto_initial, 1000U);
    EXPECT_EQ(timeout.srto_min, 1000U);
    EXPECT_EQ(timeout.srto_max, 5000U);
    EXPECT_EQ(option<sctp_assocparams>(fd, SCTP_ASSOCINFO).sasoc_asocmaxrxt, 4);
    // What the only path of the association really uses, not the default of the socket.
    const auto status = option<sctp_status>(fd, SCTP_STATUS);
    sctp_paddrparams path{};
    path.spp_address = status.sstat_primary.spinfo_address;
    socklen_t size = sizeof(path);
    ASSERT_EQ(getsockopt(fd, IPPROTO_SCTP, SCTP_PEER_ADDR_PARAMS, &path, &size), 0);
    EXPECT_EQ(path.spp_hbinterval, 5000U);
    EXPECT_EQ(path.spp_pathmaxrxt, 4);
    EXPECT_NE(path.spp_flags & SPP_HB_ENABLE, 0U);
  }
  EXPECT_NE(fcntl(pair.listener->fd(), F_GETFD) & FD_CLOEXEC, 0);
}

TEST_F(Sctp, KeepsTheOrderOfAStream) {
  Pair pair;
  std::vector<Received> sent;
  for (uint32_t i = 0; i < 2000; ++i) {
    const auto stream = static_cast<uint16_t>(i % 33);
    sent.push_back({stream, kNgapPpid, pattern(1 + i % 700)});
    ASSERT_TRUE(pair.client->send(stream, kNgapPpid, sent.back().data));
    pair.server->on_readable();
  }
  ASSERT_TRUE(pair.run([&] { return pair.at_server.received.size() == sent.size(); }));
  const auto by_stream = [](const Received& a, const Received& b) { return a.stream < b.stream; };
  std::stable_sort(sent.begin(), sent.end(), by_stream);
  std::stable_sort(pair.at_server.received.begin(), pair.at_server.received.end(), by_stream);
  EXPECT_TRUE(pair.at_server.received == sent);
}

TEST_F(Sctp, SeveralAssociationsOnOneListener) {
  const auto listener = listen();
  EXPECT_EQ(listener->accept().value(), nullptr);  // none is waiting
  std::array<std::unique_ptr<ISctpTransport>, 3> clients, servers;
  std::array<Recorder, 3> at_client, at_server;
  Transports all;
  for (size_t i = 0; i < 3; ++i) {
    clients[i] = connect();
    clients[i]->set_handler(&at_client[i]);
    servers[i] = accept(*listener);
    servers[i]->set_handler(&at_server[i]);
    all.push_back(clients[i].get());
    all.push_back(servers[i].get());
  }
  ASSERT_TRUE(run_until(all, [&] {
    return std::all_of(at_client.begin(), at_client.end(),
                       [](const Recorder& r) { return r.streams.size() == 1; });
  }));
  for (size_t i = 0; i < 3; ++i) {
    ASSERT_TRUE(clients[i]->send(1, kNgapPpid, {{static_cast<uint8_t>(i)}}));
  }
  ASSERT_TRUE(run_until(all, [&] {
    return std::all_of(at_server.begin(), at_server.end(),
                       [](const Recorder& r) { return r.received.size() == 1; });
  }));
  for (size_t i = 0; i < 3; ++i) {
    EXPECT_EQ(at_server[i].received[0].data, Octets{static_cast<uint8_t>(i)});
  }
  EXPECT_EQ(listener->accept().value(), nullptr);
}

TEST_F(Sctp, WaitsForASilentPeer) {
  auto client = sctp_connect(kNextToSilent, kSilent, kNgapPort);
  ASSERT_TRUE(client) << client.error().message;
  Recorder at_client;
  client.value()->set_handler(&at_client);
  client.value()->on_readable();
  EXPECT_FALSE(client.value()->send(0, kNgapPpid, text("x")));
  EXPECT_FALSE(run_until(
      {client.value().get()}, [&] { return at_client.closed != 0 || !at_client.streams.empty(); },
      std::chrono::milliseconds(300)));
  client.value()->close();
  EXPECT_EQ(client.value()->fd(), -1);
  EXPECT_EQ(at_client.closed, 0);
}

TEST_F(Sctp, GivesUpOnASilentPeer) {
  const auto start = std::chrono::steady_clock::now();
  auto client = sctp_connect(kNextToSilent, kSilent, kNgapPort);
  ASSERT_TRUE(client) << client.error().message;
  Recorder at_client;
  client.value()->set_handler(&at_client);
  EXPECT_TRUE(run_until({client.value().get()}, [&] { return at_client.closed != 0; }));
  const auto waited = std::chrono::steady_clock::now() - start;
  EXPECT_TRUE(at_client.streams.empty());
  // Three INITs: 1 + 2 + 4 s. Two would be 3 s, four 12 s.
  EXPECT_GE(waited, std::chrono::milliseconds(6500));
  EXPECT_LT(waited, std::chrono::milliseconds(11'000));
}

TEST_F(Sctp, ReadingWithoutAnEventDoesNothing) {
  Pair pair;
  pair.client->on_readable();
  pair.server->on_readable();
  EXPECT_EQ(pair.at_client.closed, 0);
  EXPECT_EQ(pair.at_server.closed, 0);
  EXPECT_TRUE(pair.at_server.received.empty());
}

// --- Loss and reconnection

TEST_F(Sctp, ReconnectsAfterEveryKindOfLoss) {
  auto listener = listen();
  for (int round = 0; round < 6; ++round) {
    SCOPED_TRACE(round);
    const auto client = connect();
    Recorder at_client;
    client->set_handler(&at_client);
    auto server = accept(*listener);
    Recorder at_server;
    server->set_handler(&at_server);
    ASSERT_TRUE(run_until({client.get(), server.get()}, [&] {
      return at_client.streams.size() == 1 && at_server.streams.size() == 1;
    }));
    const auto id = static_cast<uint8_t>(round);
    ASSERT_TRUE(client->send(0, kNgapPpid, {{id}}));
    ASSERT_TRUE(
        run_until({client.get(), server.get()}, [&] { return at_server.received.size() == 1; }));
    EXPECT_EQ(at_server.received[0], (Received{0, kNgapPpid, {id}}));

    if (round % 2 == 0) {
      server->close();
      EXPECT_EQ(server->fd(), -1);
    } else {  // the server's process ends
      server.reset();
      listener.reset();
    }
    ASSERT_TRUE(run_until({client.get()}, [&] { return at_client.closed != 0; }));
    EXPECT_EQ(at_client.closed, 1);
    EXPECT_EQ(client->fd(), -1);
    EXPECT_FALSE(client->send(0, kNgapPpid, text("x")));
    EXPECT_EQ(at_server.closed, 0);  // it closed itself

    if (listener == nullptr) {
      const auto refused = connect();
      Recorder at_refused;
      refused->set_handler(&at_refused);
      ASSERT_TRUE(run_until({refused.get()}, [&] { return at_refused.closed != 0; }));
      EXPECT_EQ(at_refused.closed, 1);
      EXPECT_TRUE(at_refused.streams.empty());
      EXPECT_EQ(refused->fd(), -1);
      listener = listen();
    }
  }
}

TEST_F(Sctp, NoticesAPeerThatIsKilled) {
  const auto listener = listen();
  const pid_t child = fork();
  if (child == 0) {
    PlainSocket peer;
    const bool connected = peer.connect();
    pause();
    _exit(connected ? 0 : 1);
  }
  const auto server = accept(*listener);
  Recorder at_server;
  server->set_handler(&at_server);
  ASSERT_TRUE(run_until({server.get()}, [&] { return at_server.streams.size() == 1; }));
  kill(child, SIGKILL);
  waitpid(child, nullptr, 0);
  ASSERT_TRUE(run_until({server.get()}, [&] { return at_server.closed != 0; }));
  EXPECT_EQ(at_server.closed, 1);
}

TEST_F(Sctp, SendAfterAnAbortFails) {
  const auto listener = listen();
  PlainSocket peer;
  ASSERT_TRUE(peer.connect());
  const auto server = accept(*listener);
  Recorder at_server;
  server->set_handler(&at_server);
  ASSERT_TRUE(run_until({server.get()}, [&] { return at_server.streams.size() == 1; }));
  peer.abort();
  // The first call takes the pending error of the socket; the second would raise SIGPIPE.
  EXPECT_FALSE(server->send(0, kNgapPpid, text("x")));
  EXPECT_FALSE(server->send(0, kNgapPpid, text("x")));
  EXPECT_EQ(at_server.closed, 0);
  ASSERT_TRUE(run_until({server.get()}, [&] { return at_server.closed != 0; }));
  EXPECT_EQ(at_server.closed, 1);
}

// The reason of an ABORT is part of the notification. Only a one-to-many socket can give one.
TEST_F(Sctp, AbortWithALongReason) {
  const auto listener = listen();
  const int peer = socket(AF_INET, SOCK_SEQPACKET, IPPROTO_SCTP);
  sockaddr_in to = socket_address(kServer, kNgapPort);
  const auto peer_sends = [&](const Octets& data, uint32_t flags) {
    return sctp_sendmsg(peer, data.data(), data.size(), reinterpret_cast<sockaddr*>(&to),
                        sizeof(to), htonl(60), flags, 1, 0, 0);
  };
  ASSERT_GT(peer_sends(text("last words"), 0), 0);
  const auto server = accept(*listener);
  Recorder at_server;
  server->set_handler(&at_server);
  ASSERT_TRUE(run_until({server.get()}, [&] { return at_server.received.size() == 1; }));
  ASSERT_GE(peer_sends(pattern(60'000), SCTP_ABORT), 0);
  ASSERT_TRUE(run_until({server.get()}, [&] { return at_server.closed != 0; }));
  EXPECT_EQ(at_server.closed, 1);
  EXPECT_EQ(at_server.received.size(), 1U);
  EXPECT_EQ(at_server.received[0].data, text("last words"));
  ::close(peer);
}

// The peer comes back from the same port, and the server never saw it leave.
TEST_F(Sctp, PeerRestartIsASecondConnection) {
  const auto listener = listen();
  constexpr uint16_t kPort = 40'000;
  PlainSocket before;
  ASSERT_TRUE(before.connect(kPort));
  const auto server = accept(*listener);
  Recorder at_server;
  server->set_handler(&at_server);
  ASSERT_TRUE(before.send(1, htonl(60), text("before")));
  ASSERT_TRUE(run_until({server.get()}, [&] { return at_server.received.size() == 1; }));

  set_loopback(false);
  before.abort();
  set_loopback(true);
  PlainSocket after;
  ASSERT_TRUE(after.connect(kPort));
  ASSERT_TRUE(after.send(1, htonl(60), text("after")));
  ASSERT_TRUE(run_until({server.get()}, [&] { return at_server.received.size() == 2; }));
  EXPECT_EQ(at_server.received[1].data, text("after"));
  EXPECT_EQ(at_server.streams.size(), 2U);
  EXPECT_EQ(at_server.closed, 0);
  EXPECT_EQ(listener->accept().value(), nullptr);  // still the same association
  ASSERT_TRUE(server->send(1, kNgapPpid, text("answer")));
  EXPECT_EQ(after.receive().data, text("answer"));
}

TEST_F(Sctp, ListensAgainWhileAnOldAssociationWaitsForADeadPeer) {
  auto listener = listen();
  PlainSocket peer;
  ASSERT_TRUE(peer.connect());
  auto server = accept(*listener);
  set_loopback(false);
  server.reset();  // its SHUTDOWN never arrives
  listener.reset();
  const auto again = SctpListener::create(kServer, kNgapPort);
  EXPECT_TRUE(again) << again.error().message;
  set_loopback(true);
}

// --- close() and the handler

TEST_F(Sctp, CloseDeliversWhatWasSent) {
  for (const bool destroy : {false, true}) {
    SCOPED_TRACE(destroy);
    Pair pair;
    // Unread messages at the closing end must not turn the shutdown into an abort.
    for (int i = 0; i < 50; ++i) {
      ASSERT_TRUE(pair.client->send(1, kNgapPpid, pattern(1000)));
    }
    // More than the client's kernel takes while nobody reads there.
    size_t sent = 0;
    while (pair.server->send(2, kNgapPpid, pattern(10'000))) {
      ++sent;
    }
    if (destroy) {
      pair.server.reset();
    } else {
      pair.server->close();
    }
    ASSERT_TRUE(run_until({pair.client.get()}, [&] { return pair.at_client.closed != 0; }));
    EXPECT_EQ(pair.at_client.received.size(), sent);
    EXPECT_TRUE(pair.at_server.received.empty());
  }
}

TEST_F(Sctp, HandlerMayCloseInAMessage) {
  class Closing : public Recorder {
   public:
    void on_message(uint16_t stream, uint32_t ppid, std::span<const uint8_t> data) override {
      transport->close();
      Recorder::on_message(stream, ppid, data);  // the message is still there
    }
    ISctpTransport* transport = nullptr;
  };
  Pair pair;
  Closing closing;
  closing.transport = pair.server.get();
  pair.server->set_handler(&closing);
  for (int i = 0; i < 3; ++i) {
    ASSERT_TRUE(pair.client->send(1, kNgapPpid, text(std::string("bye") + std::to_string(i))));
  }
  ASSERT_TRUE(pair.run([&] { return pair.at_client.closed != 0; }));
  pair.server->on_readable();  // an event of the same epoll batch
  ASSERT_EQ(closing.received.size(), 1U);
  EXPECT_EQ(closing.received[0].data, text("bye0"));
  EXPECT_EQ(closing.closed, 0);
}

TEST_F(Sctp, HandlerMayDestroyTheTransportWhenItCloses) {
  Pair pair;
  pair.at_client.after_closed = [&] { pair.client.reset(); };
  pair.server->close();
  ISctpTransport* const client = pair.client.get();
  const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (pair.client != nullptr && std::chrono::steady_clock::now() < end) {
    pollfd polled{client->fd(), POLLIN, 0};
    poll(&polled, 1, 1000);
    client->on_readable();
  }
  EXPECT_EQ(pair.client, nullptr);
  EXPECT_EQ(pair.at_client.closed, 1);
}

TEST_F(Sctp, HandlerMayCloseWhenItConnects) {
  class Closing : public Recorder {
   public:
    void on_connected(uint16_t count) override {
      Recorder::on_connected(count);
      transport->close();
    }
    ISctpTransport* transport = nullptr;
  };
  const auto listener = listen();
  const auto client = connect();
  Recorder at_client;
  client->set_handler(&at_client);
  ASSERT_TRUE(run_until({client.get()}, [&] { return !at_client.streams.empty(); }));
  ASSERT_TRUE(client->send(1, kNgapPpid, text("unread")));
  const auto server = accept(*listener);
  Closing closing;
  closing.transport = server.get();
  server->set_handler(&closing);
  server->on_readable();
  EXPECT_EQ(closing.streams.size(), 1U);
  EXPECT_TRUE(closing.received.empty());
  EXPECT_EQ(closing.closed, 0);
  EXPECT_TRUE(run_until({client.get()}, [&] { return at_client.closed != 0; }));
}

TEST_F(Sctp, HandlerMustNotDestroyOrReadInACallback) {
  enum class Fault { destroy_connected, destroy_message, read_message };
  class Faulty : public Recorder {
   public:
    void on_connected(uint16_t) override {
      if (fault == Fault::destroy_connected) {
        transport.reset();
      }
    }
    void on_message(uint16_t, uint32_t, std::span<const uint8_t>) override {
      if (fault == Fault::destroy_message) {
        transport.reset();
      } else {
        transport->on_readable();
      }
    }
    Fault fault{};
    std::unique_ptr<ISctpTransport> transport;
  };
  // Runs in the child process of the death test only.
  const auto provoke = [](Fault fault) {
    const auto listener = listen();
    PlainSocket peer;
    peer.connect();
    peer.send(1, htonl(60), text("x"));
    Faulty faulty;
    faulty.fault = fault;
    faulty.transport = accept(*listener);
    faulty.transport->set_handler(&faulty);
    faulty.transport->on_readable();
  };
  EXPECT_DEATH(provoke(Fault::destroy_connected), "in_callback_");
  EXPECT_DEATH(provoke(Fault::destroy_message), "in_callback_");
  EXPECT_DEATH(provoke(Fault::read_message), "in_callback_");
}

// --- Sizes

TEST_F(Sctp, LongMessagesArriveWhole) {
  Pair pair;
  std::vector<Received> sent;
  for (const size_t size :
       std::vector<size_t>{1, 16'383, 16'384, 16'385, 65'535, 144'000, kSctpMaxMessageBytes, 3}) {
    sent.push_back({9, kNgapPpid, pattern(size)});
    ASSERT_TRUE(pair.run([&] { return pair.client->send(9, kNgapPpid, sent.back().data); }));
  }
  ASSERT_TRUE(pair.run([&] { return pair.at_server.received.size() == sent.size(); }));
  EXPECT_TRUE(pair.at_server.received == sent);
  EXPECT_EQ(pair.at_server.closed, 0);
}

TEST_F(Sctp, TooLongAMessageEndsTheAssociation) {
  Pair pair;
  ASSERT_TRUE(pair.client->send(9, kNgapPpid, pattern(kSctpMaxMessageBytes + 1)));
  ASSERT_TRUE(pair.run([&] { return pair.at_server.closed != 0 && pair.at_client.closed != 0; }));
  EXPECT_TRUE(pair.at_server.received.empty());
  EXPECT_EQ(pair.at_server.closed, 1);
  EXPECT_EQ(pair.at_client.closed, 1);
}

// A server end that has read the first pieces of a message which its peer then gave up (RFC 3758).
struct HalfMessage {
  explicit HalfMessage(uint16_t port) : listener(listen()) {
    // Small enough for the kernel to hand out the message in pieces.
    const int bytes = 40'000;
    EXPECT_EQ(setsockopt(listener->fd(), SOL_SOCKET, SO_RCVBUF, &bytes, sizeof(bytes)), 0);
    const uint32_t piece = 1000;
    EXPECT_EQ(setsockopt(listener->fd(), IPPROTO_SCTP, SCTP_PARTIAL_DELIVERY_POINT, &piece,
                         sizeof(piece)),
              0);
    sctp_assoc_value segment{.assoc_id = 0, .assoc_value = 1000};
    EXPECT_EQ(setsockopt(peer.fd(), IPPROTO_SCTP, SCTP_MAXSEG, &segment, sizeof(segment)), 0);
    EXPECT_TRUE(peer.connect(port));
    server = accept(*listener);
    server->set_handler(&at_server);
  }
  void send_and_give_up(const Octets& message = pattern(100'000)) {
    constexpr uint32_t kLifetimeMs = 50;
    EXPECT_TRUE(peer.send(1, htonl(60), message, kLifetimeMs));
    server->on_readable();  // the first pieces
    EXPECT_EQ(at_server.streams.size(), 1U);
    usleep(4 * kLifetimeMs * 1000);
  }

  std::unique_ptr<SctpListener> listener;
  PlainSocket peer;
  std::unique_ptr<ISctpTransport> server;
  Recorder at_server;
};

// What was read of it must not end up in front of the next one.
TEST_F(Sctp, AbandonedMessageLeavesNothing) {
  HalfMessage half(0);
  half.send_and_give_up();
  ASSERT_TRUE(half.peer.send(1, htonl(60), text("next")));
  ASSERT_TRUE(run_until({half.server.get()}, [&] { return !half.at_server.received.empty(); }));
  EXPECT_EQ(half.at_server.received[0], (Received{1, 60, text("next")}));
  EXPECT_EQ(half.at_server.closed, 0);
}

// A restart ends such a message too. The kernel reports the abandoned message before the restart;
// without that event only the restart is left to clear it.
TEST_F(Sctp, RestartLeavesNothingOfAMessage) {
  constexpr uint16_t kPort = 40'001;
  HalfMessage half(kPort);
  sctp_event_subscribe events{};
  events.sctp_data_io_event = 1;
  events.sctp_association_event = 1;
  ASSERT_EQ(setsockopt(half.server->fd(), IPPROTO_SCTP, SCTP_EVENTS, &events, sizeof(events)), 0);
  half.send_and_give_up();
  // The kernel has to finish with the message first: the peer tells that it is given up.
  ASSERT_TRUE(run_until({half.server.get()}, [&] {
    const auto status = option<sctp_status>(half.peer.fd(), SCTP_STATUS);
    return status.sstat_unackdata == 0 && status.sstat_penddata == 0;
  }));
  EXPECT_TRUE(half.at_server.received.empty());

  set_loopback(false);
  half.peer.abort();
  set_loopback(true);
  PlainSocket after;
  ASSERT_TRUE(after.connect(kPort));
  ASSERT_TRUE(after.send(1, htonl(60), text("after")));
  ASSERT_TRUE(run_until({half.server.get()}, [&] { return !half.at_server.received.empty(); }));
  EXPECT_EQ(half.at_server.received[0], (Received{1, 60, text("after")}));
  EXPECT_EQ(half.at_server.streams.size(), 2U);
}

TEST_F(Sctp, FullSendBufferRefusesAndLosesNothing) {
  Pair pair;
  size_t accepted = 0;
  while (pair.client->send(1, kNgapPpid, pattern(1000 + accepted % 100))) {
    ++accepted;
    ASSERT_LT(accepted, 100'000U);
  }
  EXPECT_GT(accepted, 50U);
  EXPECT_EQ(errno, EAGAIN);
  ASSERT_TRUE(pair.run([&] { return pair.at_server.received.size() == accepted; }));
  for (size_t i = 0; i < accepted; ++i) {
    ASSERT_EQ(pair.at_server.received[i].data, pattern(1000 + i % 100));
  }
  EXPECT_TRUE(pair.run([&] { return pair.client->send(1, kNgapPpid, text("again")); }));
}

// --- Keys in messages

// The handler reads the message and keeps nothing of it.
class Reader : public Recorder {
 public:
  explicit Reader(const test::HiddenSecret& secret) : secret_(secret) {}
  void on_message(uint16_t, uint32_t, std::span<const uint8_t>) override {
    ++messages;
    EXPECT_GE(secret_.traces(), 1U) << "the search does not find what must be there";
  }
  int messages = 0;

 private:
  const test::HiddenSecret& secret_;
};

// Calls f with a message that is full of the secret and exists only for that time.
template <class F>
void with_message(const test::HiddenSecret& secret, size_t size, F f) {
  constexpr size_t kSize = test::HiddenSecret::kSize;
  Octets message(size);
  for (size_t at = 0; at + kSize <= size; at += kSize) secret.reveal({&message[at], kSize});
  f(message);
  test::HiddenSecret::wipe(message);
}

TEST_F(Sctp, MessageIsGoneAfterTheHandler) {
  Pair pair;
  uint8_t seed = 0;
  for (const size_t size :
       {size_t{200}, size_t{100'000}}) {  // the longer one makes the buffer grow
    SCOPED_TRACE(size);
    const test::HiddenSecret secret(++seed);
    Reader reader(secret);
    pair.server->set_handler(&reader);
    with_message(secret, size, [&](const Octets& message) {
      ASSERT_TRUE(pair.client->send(1, kNgapPpid, message));
    });
    ASSERT_TRUE(pair.run([&] { return reader.messages == 1; }));
    EXPECT_EQ(secret.traces(), 0U);
  }
}

TEST_F(Sctp, HalfAMessageIsGoneWithTheRest) {
  const test::HiddenSecret secret(3);
  HalfMessage half(0);
  with_message(secret, 100'000, [&](const Octets& message) { half.send_and_give_up(message); });
  EXPECT_GE(secret.traces(), 1U);
  ASSERT_TRUE(half.peer.send(1, htonl(60), text("next")));
  ASSERT_TRUE(run_until({half.server.get()}, [&] { return !half.at_server.received.empty(); }));
  EXPECT_EQ(secret.traces(), 0U);
}

TEST_F(Sctp, CloseLeavesNothingOfAMessage) {
  const test::HiddenSecret unread(4), half_read(5);
  {
    Pair pair;
    with_message(unread, 10'000, [&](const Octets& message) {
      ASSERT_TRUE(pair.client->send(1, kNgapPpid, message));
    });
    pollfd polled{pair.server->fd(), POLLIN, 0};
    ASSERT_EQ(poll(&polled, 1, 5000), 1);
    pair.server->close();
    EXPECT_EQ(unread.traces(), 0U);
  }
  HalfMessage half(0);
  with_message(half_read, 100'000, [&](const Octets& message) { half.send_and_give_up(message); });
  EXPECT_GE(half_read.traces(), 1U);
  half.server->close();
  EXPECT_EQ(half_read.traces(), 0U);
}

TEST_F(Sctp, TooLongAMessageIsGoneWithTheAssociation) {
  const test::HiddenSecret secret(6);
  Pair pair;
  with_message(secret, kSctpMaxMessageBytes + 1, [&](const Octets& message) {
    ASSERT_TRUE(pair.client->send(1, kNgapPpid, message));
  });
  ASSERT_TRUE(pair.run([&] { return pair.at_server.closed != 0; }));
  EXPECT_EQ(secret.traces(), 0U);
}

// --- Errors at the start

TEST_F(Sctp, ReportsWhatIsWrongAtTheStart) {
  EXPECT_EQ(sctp_connect(kClient, "localhost", 1).error().code, Errc::invalid_argument);
  EXPECT_EQ(sctp_connect("::1", kServer, 1).error().code, Errc::invalid_argument);
  EXPECT_EQ(sctp_connect(kClient, kServer, 1, 0).error().code, Errc::invalid_argument);
  // Without a local address the INIT would offer the peer every address of the machine.
  EXPECT_EQ(sctp_connect("", kServer, 1).error().code, Errc::invalid_argument);
  EXPECT_EQ(sctp_connect("0.0.0.0", kServer, 1).error().code, Errc::invalid_argument);
  EXPECT_EQ(SctpListener::create("", 1).error().code, Errc::invalid_argument);

  // TEST-NET-1 (RFC 5737) is on no interface.
  const auto foreign = sctp_connect("192.0.2.1", kServer, kNgapPort);
  ASSERT_FALSE(foreign);
  EXPECT_EQ(foreign.error().code, Errc::io_error);
  EXPECT_EQ(foreign.error().message, "SCTP: bind to 192.0.2.1: Cannot assign requested address");

  const auto unreachable = sctp_connect(kClient, "192.0.2.1", kNgapPort);
  ASSERT_FALSE(unreachable);
  EXPECT_EQ(unreachable.error().code, Errc::io_error);
  EXPECT_EQ(unreachable.error().message.rfind("SCTP: connect to 192.0.2.1: ", 0), 0U)
      << unreachable.error().message;

  const auto listener = listen();
  const auto second = SctpListener::create(kServer, kNgapPort);
  ASSERT_FALSE(second);
  EXPECT_EQ(second.error().code, Errc::io_error);
}

}  // namespace
}  // namespace gstack

int main(int argc, char** argv) {
  constexpr const char* kInside = "GSTACK_SCTP_TEST_INSIDE";
  // NOLINTNEXTLINE(concurrency-mt-unsafe): there is one thread
  if (std::getenv(kInside) == nullptr) {
    std::array<char, PATH_MAX> self{};
    if (readlink("/proc/self/exe", self.data(), self.size() - 1) < 0) {
      return 1;
    }
    setenv(kInside, "1", 1);  // NOLINT(concurrency-mt-unsafe)
    std::vector<const char*> command{"unshare", "-Urn", "--", self.data()};
    command.insert(command.end(), argv + 1, argv + argc);
    command.push_back(nullptr);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast): execvp does not change its arguments
    execvp("unshare", const_cast<char* const*>(command.data()));
    std::perror("unshare");
    return 1;
  }
  testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
