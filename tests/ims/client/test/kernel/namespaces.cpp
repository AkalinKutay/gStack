#include "tests/ims/client/test/kernel/namespaces.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <fmt/format.h>
#include <gtest/gtest.h>
#include <linux/if_packet.h>
#include <net/ethernet.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <sched.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <iterator>

namespace gstack::ims_client {

std::string run(const std::string& command) {
  std::string output;
  std::FILE* pipe = popen((command + " 2>&1").c_str(), "re");
  if (pipe == nullptr) {
    ADD_FAILURE() << command;
    return output;
  }
  std::array<char, 4096> buffer{};
  size_t size = 0;
  while ((size = std::fread(buffer.data(), 1, buffer.size(), pipe)) > 0) {
    output.append(buffer.data(), size);
  }
  EXPECT_EQ(pclose(pipe), 0) << command << "\n" << output;
  return output;
}

Namespaces::Namespaces() : ue_(open("/proc/thread-self/ns/net", O_RDONLY | O_CLOEXEC)) {
  // A child holds the second namespace until the veth pair is made: "ip" takes a process number.
  std::array<int, 2> ready{};
  EXPECT_EQ(pipe2(ready.data(), O_CLOEXEC), 0);
  const pid_t child = fork();
  if (child == 0) {
    const char result = unshare(CLONE_NEWNET) == 0 ? 'y' : 'n';
    static_cast<void>(!write(ready[1], &result, 1));
    pause();
    _exit(0);
  }
  char result = 'n';
  EXPECT_EQ(read(ready[0], &result, 1), 1);
  EXPECT_EQ(result, 'y');
  close(ready[0]);
  close(ready[1]);
  pcscf_ =
      FileDescriptor(open(fmt::format("/proc/{}/ns/net", child).c_str(), O_RDONLY | O_CLOEXEC));
  run("ip link set lo up");
  run(fmt::format("ip link add ue0 type veth peer name cscf0 netns {}", child));
  run(fmt::format("ip addr add {}/24 dev ue0 && ip link set ue0 up", kUe));
  {
    const AtPcscf at(*this);
    run(fmt::format("ip link set lo up && ip addr add {}/24 dev cscf0 && ip link set cscf0 up",
                    kPcscf));
  }
  kill(child, SIGKILL);
  waitpid(child, nullptr, 0);
}

Namespaces::~Namespaces() { run("ip link del ue0 && ip xfrm state flush && ip xfrm policy flush"); }

Namespaces::AtPcscf::AtPcscf(const Namespaces& namespaces) : ue_(namespaces.ue_.get()) {
  EXPECT_EQ(setns(namespaces.pcscf_.get(), CLONE_NEWNET), 0) << errno;
}

Namespaces::AtPcscf::~AtPcscf() { EXPECT_EQ(setns(ue_, CLONE_NEWNET), 0); }

void add_peer_sas(const Namespaces& namespaces, const PeerSecurity& security, uint16_t port_uc,
                  uint16_t port_us, uint32_t spi_uc, uint32_t spi_us, unsigned number) {
  const Namespaces::AtPcscf at(namespaces);
  const auto port_pc = static_cast<uint16_t>(kPortPc + number);
  const uint32_t spi_pc = kSpiPc + 2 * number;
  const auto add = [&](const char* source, uint16_t source_port, const char* destination,
                       uint16_t destination_port, uint32_t spi, const char* direction) {
    run(
        fmt::format("ip xfrm state add src {} dst {} proto esp spi {} mode transport "
                    "replay-window 32 auth-trunc {} enc {}",
                    source, destination, spi, security.integrity, security.encryption));
    for (const char* protocol : {"udp", "tcp"}) {
      run(
          fmt::format("ip xfrm policy add src {}/32 dst {}/32 proto {} sport {} dport {} dir {} "
                      "tmpl src {} dst {} proto esp spi {} mode transport",
                      source, destination, protocol, source_port, destination_port, direction,
                      source, destination, spi));
    }
  };
  add(kUe, port_uc, kPcscf, kPortPs, spi_pc + 1, "in");
  add(kUe, port_us, kPcscf, port_pc, spi_pc, "in");
  add(kPcscf, kPortPs, kUe, port_uc, spi_uc, "out");
  add(kPcscf, port_pc, kUe, port_us, spi_us, "out");
}

namespace {

FileDescriptor packet_socket(const Namespaces& namespaces) {
  const Namespaces::AtPcscf at(namespaces);
  // Only ETH_P_ALL also shows what the host itself sends.
  return FileDescriptor(socket(AF_PACKET, SOCK_DGRAM | SOCK_CLOEXEC, htons(ETH_P_ALL)));
}

int peer_interface(const Namespaces& namespaces) {
  const Namespaces::AtPcscf at(namespaces);
  return static_cast<int>(if_nametoindex("cscf0"));
}

}  // namespace

Wire::Wire(const Namespaces& namespaces)
    : socket_(packet_socket(namespaces)), interface_(peer_interface(namespaces)) {
  EXPECT_GE(socket_.get(), 0);
  EXPECT_NE(interface_, 0);
}

std::vector<uint8_t> Wire::next_esp() {
  std::vector<uint8_t> packet(65536);
  pollfd polled{.fd = socket_.get(), .events = POLLIN, .revents = 0};
  while (poll(&polled, 1, 5000) > 0) {
    sockaddr_ll from{};
    socklen_t size = sizeof(from);
    const ssize_t length = recvfrom(socket_.get(), packet.data(), packet.size(), 0,
                                    reinterpret_cast<sockaddr*>(&from), &size);
    constexpr size_t kProtocolOffset = 9;  // RFC 791, 3.1
    if (length < 20 || from.sll_ifindex != interface_ || from.sll_pkttype != PACKET_OUTGOING ||
        packet[kProtocolOffset] != IPPROTO_ESP) {
      continue;
    }
    packet.resize(static_cast<size_t>(length));
    return packet;
  }
  ADD_FAILURE() << "no ESP packet";
  return {};
}

void Wire::send(const std::vector<uint8_t>& packet) {
  sockaddr_ll to{};
  to.sll_family = AF_PACKET;
  to.sll_protocol = htons(ETH_P_IP);
  to.sll_ifindex = interface_;
  to.sll_halen = ETH_ALEN;
  std::fill_n(std::begin(to.sll_addr), ETH_ALEN, uint8_t{0xFF});  // the veth has one other end
  EXPECT_EQ(sendto(socket_.get(), packet.data(), packet.size(), 0,
                   reinterpret_cast<const sockaddr*>(&to), sizeof(to)),
            static_cast<ssize_t>(packet.size()))
      << errno;
}

PeerSockets::PeerSockets(const Namespaces& namespaces, const std::vector<uint16_t>& ports)
    : namespaces_(namespaces) {
  for (const uint16_t port : ports) add(port);
}

void PeerSockets::add(uint16_t port) {
  const Namespaces::AtPcscf at(namespaces_);
  const LocalAddress local{.address = kPcscf, .interface = {}};
  Result<FileDescriptor> udp = bound_socket(SOCK_DGRAM, local, port);
  Result<FileDescriptor> listener = bound_socket(SOCK_STREAM, local, port);
  ASSERT_TRUE(udp && listener);
  ASSERT_EQ(listen(listener.value().get(), 4), 0);
  udp_.emplace(port, std::move(udp).value());
  listeners_.emplace(port, std::move(listener).value());
}

std::optional<PeerSockets::Received> PeerSockets::receive(int timeout_ms) {
  while (true) {
    for (Connection& connection : connections_) {
      if (auto message = connection.parser.next()) {
        EXPECT_TRUE(*message);
        return Received{.message = message->value(),
                        .local_port = connection.local_port,
                        .remote_port = connection.remote_port,
                        .connection = connection.fd.get()};
      }
    }
    std::vector<pollfd> polled;
    for (const auto& [port, fd] : udp_) polled.push_back({fd.get(), POLLIN, 0});
    for (const auto& [port, fd] : listeners_) polled.push_back({fd.get(), POLLIN, 0});
    for (const Connection& connection : connections_) {
      polled.push_back({connection.fd.get(), POLLIN, 0});
    }
    if (poll(polled.data(), polled.size(), timeout_ms) <= 0) return std::nullopt;

    std::array<char, 65536> buffer{};
    sockaddr_in from{};
    socklen_t size = sizeof(from);
    for (const auto& [port, fd] : udp_) {
      const ssize_t length = recvfrom(fd.get(), buffer.data(), buffer.size(), 0,
                                      reinterpret_cast<sockaddr*>(&from), &size);
      if (length < 0) continue;
      const auto message = SipMessage::parse({buffer.data(), static_cast<size_t>(length)});
      EXPECT_TRUE(message);
      if (!message) return std::nullopt;
      return Received{.message = message.value(),
                      .local_port = port,
                      .remote_port = ntohs(from.sin_port),
                      .connection = -1};
    }
    for (const auto& [port, fd] : listeners_) {
      FileDescriptor accepted(
          accept4(fd.get(), reinterpret_cast<sockaddr*>(&from), &size, SOCK_NONBLOCK));
      if (accepted.get() < 0) continue;
      Connection& connection = connections_.emplace_back();
      connection.fd = std::move(accepted);
      connection.local_port = port;
      connection.remote_port = ntohs(from.sin_port);
    }
    for (auto it = connections_.begin(); it != connections_.end();) {
      const ssize_t length = recv(it->fd.get(), buffer.data(), buffer.size(), 0);
      if (length > 0) it->parser.append({buffer.data(), static_cast<size_t>(length)});
      const bool closed = length == 0 || (length < 0 && errno != EAGAIN);
      it = closed ? connections_.erase(it) : it + 1;
    }
  }
}

void PeerSockets::answer(const Received& request, std::string_view status, uint16_t from_port,
                         const std::string& headers, const std::string& body) {
  std::string text = fmt::format("SIP/2.0 {}\r\n", status);
  for (const std::string_view name : {"Via", "From", "To", "Call-ID", "CSeq"}) {
    std::string value = request.message.header_or(name, "");
    if (name == "To" && tag_of(value).empty()) value += ";tag=net";
    text += fmt::format("{}: {}\r\n", name, value);
  }
  text += headers + fmt::format("Content-Length: {}\r\n\r\n", body.size()) + body;
  if (request.connection >= 0) {
    EXPECT_EQ(::send(request.connection, text.data(), text.size(), MSG_NOSIGNAL),
              static_cast<ssize_t>(text.size()));
    return;
  }
  const Result<Via> via = parse_via(request.message.header_or("Via", ""));
  ASSERT_TRUE(via);
  send(from_port, via.value().port, text);
}

void PeerSockets::send(uint16_t from_port, uint16_t to_port, std::string_view text) {
  const sockaddr_in to = socket_address(kUe, to_port);
  EXPECT_EQ(sendto(udp_.at(from_port).get(), text.data(), text.size(), 0,
                   reinterpret_cast<const sockaddr*>(&to), sizeof(to)),
            static_cast<ssize_t>(text.size()))
      << errno;
}

}  // namespace gstack::ims_client
