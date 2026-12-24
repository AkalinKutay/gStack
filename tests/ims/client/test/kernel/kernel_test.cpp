// The parts that need a kernel: XFRM, sockets, and the whole program against a handwritten P-CSCF.
// The program runs itself again inside "unshare -Urn", so no privilege is needed.

#include <fcntl.h>
#include <fmt/format.h>
#include <gtest/gtest.h>
#include <sys/socket.h>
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
#include <fstream>
#include <functional>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "tests/ims/client/event_loop.h"
#include "tests/ims/client/isolation.h"
#include "tests/ims/client/rtp.h"
#include "tests/ims/client/socket_transport.h"
#include "tests/ims/client/test/kernel/namespaces.h"
#include "tests/ims/client/text.h"
#include "tests/ims/client/xfrm.h"

namespace gstack::ims_client {
namespace {

using std::chrono::milliseconds;
using std::chrono::seconds;

// CK and IK for the first challenge of fake_network.h.
constexpr std::string_view kNonce = "ABEiM0RVZneImaq7zN3u/zy8MaQwBwAAOoUOheAU4SA=";
constexpr std::string_view kCk = "4461e8daf40de2d786931d9d4ae45f9f";
constexpr std::string_view kIk = "91ab134c94f05233daf7d74b9a3419e2";
constexpr std::string_view kNonce2 = "ASNFZ4mrze8BI0VniavN75swfa9dCgAARRaul/Gr8oM=";
constexpr std::string_view kIk2 = "5cfc34b878b71b3ddbb067d0e8e8b97a";

Block block(std::string_view text) {
  Block out{};
  EXPECT_TRUE(from_hex(text, out));
  return out;
}

// TS 33.203 V11.2.0, Annex I, written out: IK || 32 zero bits for SHA-1, CK1 || CK2 || CK1 for
// 3DES.
std::string sha1(std::string_view ik) { return fmt::format("'hmac(sha1)' 0x{}00000000 96", ik); }
const std::string kNullCipher = "'ecb(cipher_null)' ''";

SaSet sa_set() {
  SaSet sa;
  sa.ue = {.spi_c = 1111111111, .spi_s = 1222222222, .port_c = 20071, .port_s = 20070};
  sa.pcscf = {.spi_c = kSpiPc, .spi_s = kSpiPc + 1, .port_c = kPortPc, .port_s = kPortPs};
  return sa;
}

void add_peer(const Namespaces& namespaces, const PeerSecurity& security) {
  const SaSet sa = sa_set();
  add_peer_sas(namespaces, security, sa.ue.port_c, sa.ue.port_s, sa.ue.spi_c, sa.ue.spi_s);
}

std::string message(std::string_view id, size_t body_size = 0) {
  return fmt::format(
      "OPTIONS sip:x SIP/2.0\r\nVia: SIP/2.0/UDP {}:20070;branch=z9hG4bK1\r\n"
      "From: <sip:a>;tag=1\r\nTo: <sip:b>\r\nCSeq: 1 OPTIONS\r\nCall-ID: {}\r\n"
      "Content-Length: {}\r\n\r\n{}",
      kUe, id, body_size, std::string(body_size, 'x'));
}

class KernelTest : public testing::Test {
 protected:
  KernelTest() {
    EXPECT_TRUE(loop_.open());
    EXPECT_TRUE(xfrm_.open());
    transport_.set_receiver({.on_message =
                                 [this](const SipMessage& m, const Flow& flow) {
                                   received_.push_back(m.header_or("Call-ID", ""));
                                   flows_.push_back(flow);
                                 },
                             .on_broken = [this](const Flow& flow) { broken_.push_back(flow); },
                             .on_invalid = [](const std::string&, const Flow&) { FAIL(); }});
  }

  // Guards and opens the ports of the set, as the registration does.
  void install(const SaSet& sa, std::string_view ik = kIk) {
    for (const uint16_t port : {sa.ue.port_c, sa.ue.port_s}) {
      const Result<void> guarded = xfrm_.guard(port);
      ASSERT_TRUE(guarded) << guarded.error().message;
      ASSERT_TRUE(transport_.open(port));
    }
    const Result<void> installed = xfrm_.install(sa, block(kCk), block(ik));
    ASSERT_TRUE(installed) << installed.error().message;
  }

  void run_until(const std::function<bool()>& done, milliseconds limit = seconds(5)) {
    const auto end = TimerQueue::Clock::now() + limit;
    while (!done() && TimerQueue::Clock::now() < end) loop_.run_once(milliseconds(20));
  }

  // The messages until the expected number is there; for 0 whatever arrives within a short time.
  std::vector<std::string> arrivals(size_t expected) {
    run_until([&] { return received_.size() >= std::max<size_t>(expected, 1); },
              expected == 0 ? milliseconds(300) : milliseconds(5000));
    return std::exchange(received_, {});
  }

  using Ids = std::vector<std::string>;

  Namespaces namespaces_;
  EventLoop loop_;
  XfrmDatabase xfrm_{kUe, kPcscf};
  SocketTransport transport_{loop_, {.address = kUe, .interface = "ue0"}, kPcscf, {}};
  std::vector<std::string> received_;
  std::vector<Flow> flows_;
  std::vector<Flow> broken_;
};

// Every pair that phones offer (ims.md 5.2). The peer's keys are written out by hand.
TEST_F(KernelTest, TalksToAPeerWithEveryAlgorithm) {
  const std::string three_des_key = fmt::format("{}{}", kCk, kCk.substr(0, 16));
  const std::vector<std::tuple<Integrity, Encryption, PeerSecurity>> cases{
      {Integrity::hmac_sha1_96, Encryption::null, {sha1(kIk), kNullCipher}},
      {Integrity::hmac_sha1_96,
       Encryption::aes_cbc,
       {sha1(kIk), fmt::format("'cbc(aes)' 0x{}", kCk)}},
      {Integrity::hmac_sha1_96,
       Encryption::des_ede3_cbc,
       {sha1(kIk), fmt::format("'cbc(des3_ede)' 0x{}", three_des_key)}},
      {Integrity::hmac_md5_96,
       Encryption::null,
       {fmt::format("'hmac(md5)' 0x{} 96", kIk), kNullCipher}},
      {Integrity::hmac_md5_96,
       Encryption::aes_cbc,
       {fmt::format("'hmac(md5)' 0x{} 96", kIk), fmt::format("'cbc(aes)' 0x{}", kCk)}},
      {Integrity::hmac_md5_96,
       Encryption::des_ede3_cbc,
       {fmt::format("'hmac(md5)' 0x{} 96", kIk),
        fmt::format("'cbc(des3_ede)' 0x{}", three_des_key)}}};
  PeerSockets peer(namespaces_, {kPortPc, kPortPs});
  for (const auto& [integrity, encryption, security] : cases) {
    SaSet sa = sa_set();
    sa.integrity = integrity;
    sa.encryption = encryption;
    install(sa);
    add_peer(namespaces_, security);

    ASSERT_TRUE(transport_.send({.local_port = sa.ue.port_c, .remote_port = kPortPs},
                                message("up", 3000)));  // in two fragments
    const auto up = peer.receive();
    ASSERT_TRUE(up) << security.integrity << security.encryption;
    EXPECT_EQ(up->remote_port, sa.ue.port_c);
    EXPECT_EQ(up->message.body().size(), 3000U);
    ASSERT_TRUE(
        transport_.send({.local_port = sa.ue.port_s, .remote_port = kPortPc}, message("answer")));
    ASSERT_TRUE(peer.receive());
    peer.send(kPortPc, sa.ue.port_s, message("down"));
    EXPECT_EQ(arrivals(1), Ids{"down"});
    EXPECT_EQ(flows_.back(), (Flow{.local_port = sa.ue.port_s, .remote_port = kPortPc}));

    // All of it was ESP: each SA has counted its packets.
    const std::string state = run("ip -s xfrm state");
    EXPECT_EQ(state.find("lifetime current:\n\t  0(bytes), 0(packets)"),
              state.rfind("lifetime current:\n\t  0(bytes), 0(packets)"))
        << state;  // only P-CSCF server port -> UE client port is unused with UDP
    for (const uint16_t port : {sa.ue.port_c, sa.ue.port_s}) {
      transport_.close(port);
      xfrm_.unguard(port);
    }
    xfrm_.remove(sa);
    const Namespaces::AtPcscf at(namespaces_);
    run("ip xfrm state flush && ip xfrm policy flush");
  }
}

// TS 33.203, 7.1: the same SAs carry TCP, in both directions of the connection setup.
TEST_F(KernelTest, CarriesTcpOverTheSameAssociations) {
  const SaSet sa = sa_set();
  install(sa);
  add_peer(namespaces_, {sha1(kIk), kNullCipher});
  PeerSockets peer(namespaces_, {kPortPc, kPortPs});
  const Flow flow{.protocol = Protocol::tcp, .local_port = sa.ue.port_c, .remote_port = kPortPs};
  ASSERT_TRUE(transport_.send(flow, message("one", 5000)));
  ASSERT_TRUE(transport_.send(flow, message("two")));
  run_until([] { return false; }, milliseconds(100));
  const auto one = peer.receive();
  ASSERT_TRUE(one);
  EXPECT_GE(one->connection, 0);
  EXPECT_EQ(one->message.body().size(), 5000U);
  const auto two = peer.receive();
  ASSERT_TRUE(two);
  EXPECT_EQ(two->connection, one->connection);
  peer.answer(*two, "200 OK", 0);
  EXPECT_EQ(arrivals(1), Ids{"two"});
  EXPECT_EQ(flows_.back(), flow);

  FileDescriptor from_peer;
  {
    const Namespaces::AtPcscf at(namespaces_);
    Result<FileDescriptor> fd =
        bound_socket(SOCK_STREAM, {.address = kPcscf, .interface = {}}, kPortPc);
    ASSERT_TRUE(fd);
    from_peer = std::move(fd).value();
  }
  const sockaddr_in to = socket_address(kUe, sa.ue.port_s);
  EXPECT_LT(connect(from_peer.get(), reinterpret_cast<const sockaddr*>(&to), sizeof(to)), 0);
  run_until([] { return false; }, milliseconds(100));
  const std::string text = message("down");
  ASSERT_EQ(send(from_peer.get(), text.data(), text.size(), 0), static_cast<ssize_t>(text.size()));
  EXPECT_EQ(arrivals(1), Ids{"down"});
  EXPECT_EQ(flows_.back(),
            (Flow{.protocol = Protocol::tcp, .local_port = sa.ue.port_s, .remote_port = kPortPc}));
  from_peer = {};
  run_until([&] { return !broken_.empty(); });
  EXPECT_EQ(broken_.size(), 1U);
}

// TS 33.203, 7.1: "No unprotected messages shall be sent from or received on" these ports.
TEST_F(KernelTest, ProtectedPortsCarryNothingElse) {
  const SaSet sa = sa_set();
  PeerSockets peer(namespaces_, {5060, kPortPc, kPortPs});
  install(sa);  // the peer has no SAs: it sends in the clear
  peer.send(kPortPc, sa.ue.port_s, message("clear"));
  peer.send(kPortPs, sa.ue.port_c, message("clear"));
  peer.send(5060, sa.ue.port_s, message("clear"));
  EXPECT_EQ(arrivals(0), Ids{});
  EXPECT_FALSE(transport_.send({.local_port = sa.ue.port_s, .remote_port = 5060}, message("x")));
  EXPECT_FALSE(peer.receive(200));

  // Another port of the same host is not affected.
  ASSERT_TRUE(transport_.open(5060));
  peer.send(5060, 5060, message("clear"));
  EXPECT_EQ(arrivals(1), Ids{"clear"});
}

// Protected with a valid SA, but between ports that do not belong to it. Kamailio's module has
// policies for such pairs.
TEST_F(KernelTest, AnAssociationCountsOnlyBetweenItsPorts) {
  const SaSet sa = sa_set();
  install(sa);
  PeerSockets peer(namespaces_, {kPortPc, kPortPs});
  add_peer(namespaces_, {sha1(kIk), kNullCipher});
  {
    const Namespaces::AtPcscf at(namespaces_);
    run(
        fmt::format("ip xfrm policy add src {}/32 dst {}/32 proto udp sport {} dport {} dir out "
                    "tmpl src {} dst {} proto esp spi {} mode transport",
                    kPcscf, kUe, kPortPs, sa.ue.port_s, kPcscf, kUe, sa.ue.spi_c));
  }
  peer.send(kPortPs, sa.ue.port_s, message("crossed"));
  EXPECT_EQ(arrivals(0), Ids{});
  peer.send(kPortPc, sa.ue.port_s, message("right"));
  EXPECT_EQ(arrivals(1), Ids{"right"});
}

// ims.md 2.3, "IK yanlış türetilmiş".
TEST_F(KernelTest, AWrongIntegrityKeyIsDropped) {
  const SaSet sa = sa_set();
  install(sa, kIk2);
  add_peer(namespaces_, {sha1(kIk), kNullCipher});
  PeerSockets peer(namespaces_, {kPortPc, kPortPs});
  ASSERT_TRUE(transport_.send({.local_port = sa.ue.port_c, .remote_port = kPortPs}, message("up")));
  EXPECT_FALSE(peer.receive(200));
  peer.send(kPortPc, sa.ue.port_s, message("down"));
  EXPECT_EQ(arrivals(0), Ids{});
}

// TS 33.203, 6.3: anti-replay protection is on. The same packet arrives once.
TEST_F(KernelTest, ARepeatedPacketIsDropped) {
  const SaSet sa = sa_set();
  install(sa);
  add_peer(namespaces_, {sha1(kIk), kNullCipher});
  PeerSockets peer(namespaces_, {kPortPc, kPortPs});
  Wire wire(namespaces_);
  peer.send(kPortPc, sa.ue.port_s, message("once"));
  EXPECT_EQ(arrivals(1), Ids{"once"});
  const std::vector<uint8_t> packet = wire.next_esp();
  ASSERT_FALSE(packet.empty());
  wire.send(packet);
  wire.send(packet);
  EXPECT_EQ(arrivals(0), Ids{});
  // They did reach the SA.
  const std::string state = run("ip -s xfrm state");
  EXPECT_NE(state.find("replay 2 failed 0"), std::string::npos) << state;
}

TEST_F(KernelTest, SetsLiveSideBySideAndLeaveNothingBehind) {
  const SaSet first = sa_set();
  install(first);
  SaSet second = first;
  second.ue.spi_c += 10;
  second.ue.spi_s += 10;
  second.ue.port_c += 1;
  second.pcscf = {.spi_c = kSpiPc + 2, .spi_s = kSpiPc + 3, .port_c = 5101, .port_s = kPortPs};
  ASSERT_TRUE(xfrm_.install(second, block(kCk), block(kIk2)));
  EXPECT_FALSE(xfrm_.install(second, block(kCk), block(kIk2)));  // and leaves the rest alone
  ASSERT_TRUE(xfrm_.install(second, block(kCk), block(kIk2)));
  EXPECT_EQ(run("ip xfrm state count"), "\t SAD count 8\n");
  xfrm_.remove(first);
  EXPECT_EQ(run("ip xfrm state count"), "\t SAD count 4\n");

  add_peer_sas(namespaces_, {sha1(kIk2), kNullCipher}, second.ue.port_c, second.ue.port_s,
               second.ue.spi_c, second.ue.spi_s, 1);
  PeerSockets peer(namespaces_, {5101});
  peer.send(5101, second.ue.port_s, message("new"));
  EXPECT_EQ(arrivals(1), Ids{"new"});

  xfrm_.remove(second);
  xfrm_.unguard(first.ue.port_c);
  xfrm_.unguard(first.ue.port_s);
  EXPECT_EQ(run("ip xfrm state"), "");
  EXPECT_EQ(run("ip xfrm policy"), "");
}

TEST_F(KernelTest, IgnoresOtherHosts) {
  {
    const Namespaces::AtPcscf at(namespaces_);
    run("ip addr add 10.46.0.2/24 dev cscf0");
  }
  ASSERT_TRUE(transport_.open(5060));
  Result<FileDescriptor> stranger = Error{Errc::internal, ""};
  {
    const Namespaces::AtPcscf at(namespaces_);
    stranger = bound_socket(SOCK_DGRAM, {.address = "10.46.0.2", .interface = {}}, 5060);
  }
  ASSERT_TRUE(stranger);
  const std::string text = message("stranger");
  const sockaddr_in to = socket_address(kUe, 5060);
  ASSERT_GT(sendto(stranger.value().get(), text.data(), text.size(), 0,
                   reinterpret_cast<const sockaddr*>(&to), sizeof(to)),
            0);
  EXPECT_EQ(arrivals(0), Ids{});
}

TEST_F(KernelTest, ReportsAConnectionThatCannotBeMade) {
  ASSERT_TRUE(transport_.open(5060));
  const Flow flow{.protocol = Protocol::tcp, .local_port = 5060, .remote_port = 5999};
  ASSERT_TRUE(transport_.send(flow, message("x")));
  run_until([&] { return !broken_.empty(); });
  ASSERT_EQ(broken_.size(), 1U);
  EXPECT_EQ(broken_[0], flow);
}

TEST_F(KernelTest, FindsTheAddressOfTheInterface) {
  EXPECT_EQ(interface_address("ue0").value(), kUe);
  EXPECT_FALSE(interface_address("none0"));
}

TEST_F(KernelTest, TwoSessionsExchangeSpeech) {
  const LocalAddress local{.address = kUe, .interface = {}};
  auto a = RtpSession::open(loop_, local, 49152);
  auto b = RtpSession::open(loop_, local, 49152);
  ASSERT_TRUE(a && b);
  EXPECT_EQ(a.value()->port(), 49152);
  EXPECT_EQ(b.value()->port(), 49154);
  const ChosenCodec codec{find_codec("EVS", 24400), {.number = 96, .encoding = {}, .fmtp = {}}};
  const auto to = [&](uint16_t port, bool send) {
    return MediaPath{.address = kUe,
                     .rtp_port = port,
                     .rtcp_port = static_cast<uint16_t>(port + 1),
                     .codec = codec,
                     .send = send};
  };
  a.value()->start(to(49154, true));
  b.value()->start(to(49152, false));
  run_until([&] { return b.value()->report().received >= 50; });
  a.value()->start(to(49154, false));
  run_until([] { return false; }, milliseconds(100));

  const MediaReport sent = a.value()->report();
  const MediaReport heard = b.value()->report();
  EXPECT_GE(sent.sent, 50);
  EXPECT_EQ(heard.received, sent.sent);
  EXPECT_EQ(heard.lost, 0);
  EXPECT_EQ(heard.duplicates, 0);
  EXPECT_EQ(heard.delay_samples, heard.received);
  EXPECT_GT(heard.delay_min_ms, 0);
  EXPECT_LE(heard.delay_min_ms, heard.delay_mean_ms);
  EXPECT_GE(heard.silence_ms, 60);
  EXPECT_EQ(sent.received, 0);
  EXPECT_EQ(heard.sent, 0);
  // RTCP every 5 s, also from the side that sends no speech.
  run_until(
      [&] {
        return a.value()->report().rtcp_received > 0 && b.value()->report().rtcp_received > 0;
      },
      seconds(8));
  EXPECT_EQ(a.value()->report().rtcp_received, 1);
  EXPECT_EQ(b.value()->report().rtcp_received, 1);
}

// The program with its input and output.
class Program {
 public:
  Program(const std::string& config, const std::string& commands) : pid_(start(config, commands)) {}
  ~Program() {
    if (pid_ > 0) {
      kill(pid_, SIGKILL);
      waitpid(pid_, nullptr, 0);
    }
    run("rm -r " + dir_);
  }
  Program(const Program&) = delete;
  Program& operator=(const Program&) = delete;

  int wait() {
    int status = 0;
    waitpid(std::exchange(pid_, 0), &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
  }
  void signal(int number) const { EXPECT_EQ(kill(pid_, number), 0); }
  // True once the event is in the output; false after 5 s.
  bool reached(std::string_view event) const {
    const std::string line = fmt::format("\"event\":\"{}\"", event);
    for (int i = 0; i < 500; ++i) {
      if (text("events").find(line) != std::string::npos) return true;
      usleep(10'000);
    }
    return false;
  }
  std::string text(const std::string& file) const {
    std::ostringstream out;
    out << std::ifstream(dir_ + "/" + file).rdbuf();
    return out.str();
  }

 private:
  static std::string make_directory() {
    std::string name = testing::TempDir() + "ims_client_XXXXXX";
    EXPECT_NE(mkdtemp(name.data()), nullptr);
    return name;
  }

  pid_t start(const std::string& config, const std::string& commands) const {
    std::ofstream(dir_ + "/ue.yaml") << config;
    std::ofstream(dir_ + "/commands") << commands;
    const pid_t child = fork();
    if (child != 0) return child;
    const int in = open((dir_ + "/commands").c_str(), O_RDONLY | O_CLOEXEC);
    const int out = open((dir_ + "/events").c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
    dup2(in, STDIN_FILENO);
    dup2(out, STDOUT_FILENO);
    const std::string file = dir_ + "/ue.yaml";
    const std::string trace = dir_ + "/trace";
    execl(GSTACK_IMS_CLIENT, GSTACK_IMS_CLIENT, file.c_str(), trace.c_str(), nullptr);
    _exit(127);
  }

  const std::string dir_ = make_directory();
  pid_t pid_;
};

constexpr std::string_view kConfig =
    "ue: {interface: ue0, pcscf: 10.46.0.1}\n"
    "identity: {imsi: \"001010000000001\"}\n"
    "sim: {k: 465b5ce8b199b49faa5f0a2ee238a6bc, op: cdc202d5123e20f62b6d676ac72cb318}\n"
    "registration: {subscribe: false}\n";

std::string challenge(std::string_view nonce, unsigned number) {
  return fmt::format(
      "WWW-Authenticate: Digest realm=\"r\", nonce=\"{}\", algorithm=AKAv1-MD5, qop=\"auth\"\r\n"
      "Security-Server: ipsec-3gpp;q=0.1;prot=esp;mod=trans;spi-c={};spi-s={};port-c={};"
      "port-s={};alg=hmac-sha-1-96;ealg=null\r\n",
      nonce, kSpiPc + 2 * number, kSpiPc + 2 * number + 1, kPortPc + number, kPortPs);
}

// The peer's side of the SAs follows from the Security-Client that it received.
void secure(const Namespaces& namespaces, const SipMessage& request, std::string_view ik,
            unsigned number) {
  const auto offer = parse_params(request.header_or("Security-Client", ""), ';');
  const auto value = [&](std::string_view name) {
    const std::string* text = find_param(offer, name);
    return text != nullptr ? parse_number<uint32_t>(*text).value_or(0) : 0U;
  };
  add_peer_sas(namespaces, {sha1(ik), kNullCipher}, static_cast<uint16_t>(value("port-c")),
               static_cast<uint16_t>(value("port-s")), value("spi-c"), value("spi-s"), number);
}

std::string accept(const SipMessage& request, int expires) {
  const auto contact = parse_name_addr(request.header_or("Contact", ""));
  return fmt::format("Contact: <{}>;expires={}\r\nP-Associated-URI: <sip:a@h>\r\n",
                     contact.value().uri, expires);
}

// Registers, calls, renews with new SAs and deregisters, all over real ESP, UDP and TCP.
TEST_F(KernelTest, TheProgramRunsAScenario) {
  PeerSockets peer(namespaces_, {5060, kPortPc, kPortPs, kPortPc + 1});
  Program program(std::string(kConfig),
                  "# a comment\nregister\nwait registered 5\ncall sip:b@h preconditions=off\n"
                  "wait established 5\nsleep 0.3\nhangup\nwait ended 5\nregister\n"
                  "wait registered 5\nderegister\nwait deregistered 5\n");

  auto request = peer.receive();
  ASSERT_TRUE(request && request->message.method() == "REGISTER");
  EXPECT_EQ(request->local_port, 5060);
  secure(namespaces_, request->message, kIk, 0);
  peer.answer(*request, "401 Unauthorized", 5060, challenge(kNonce, 0));
  request = peer.receive();
  ASSERT_TRUE(request && request->message.method() == "REGISTER");
  EXPECT_EQ(request->local_port, kPortPs);
  peer.answer(*request, "200 OK", kPortPc, accept(request->message, 3600));

  // The INVITE is longer than 1300 bytes, so it comes over TCP.
  request = peer.receive();
  ASSERT_TRUE(request && request->message.method() == "INVITE");
  EXPECT_GE(request->connection, 0);
  EXPECT_EQ(request->local_port, kPortPs);
  const auto offer = parse_sdp(request->message.body());
  ASSERT_TRUE(offer);
  Result<FileDescriptor> rtp = Error{Errc::internal, ""};
  {
    const Namespaces::AtPcscf at(namespaces_);
    rtp = bound_socket(SOCK_DGRAM, {.address = kPcscf, .interface = {}}, 50000);
  }
  ASSERT_TRUE(rtp);
  peer.answer(*request, "200 OK", 0,
              "Contact: <sip:b@10.46.0.1:6100>\r\nContent-Type: application/sdp\r\n",
              "v=0\r\nc=IN IP4 10.46.0.1\r\nm=audio 50000 RTP/AVP 96\r\n"
              "a=rtpmap:96 EVS/16000/1\r\n");
  request = peer.receive();
  ASSERT_TRUE(request && request->message.method() == "ACK");
  request = peer.receive();
  ASSERT_TRUE(request && request->message.method() == "BYE");
  peer.answer(*request, "200 OK", kPortPc);
  std::array<uint8_t, 2048> packet{};
  int packets = 0;
  while (recv(rtp.value().get(), packet.data(), packet.size(), 0) == 12 + 63) ++packets;
  EXPECT_GE(packets, 10);  // 0.3 s of 20 ms packets, less what the machine delays

  // The renewal: 401 over the old SAs, the rest over new ones.
  request = peer.receive();
  ASSERT_TRUE(request && request->message.method() == "REGISTER");
  EXPECT_EQ(request->local_port, kPortPs);
  secure(namespaces_, request->message, kIk2, 1);
  peer.answer(*request, "401 Unauthorized", kPortPc, challenge(kNonce2, 1));
  const uint16_t old_port_uc = request->remote_port;
  request = peer.receive();
  ASSERT_TRUE(request && request->message.method() == "REGISTER");
  EXPECT_EQ(request->local_port, kPortPs);
  EXPECT_NE(request->remote_port, old_port_uc);
  peer.answer(*request, "200 OK", kPortPc + 1, accept(request->message, 3600));

  const uint16_t new_port_uc = request->remote_port;
  request = peer.receive();
  ASSERT_TRUE(request && request->message.method() == "REGISTER");
  EXPECT_EQ(request->message.header_or("Expires", ""), "0");
  EXPECT_EQ(request->remote_port, new_port_uc);
  peer.answer(*request, "200 OK", kPortPc + 1);
  EXPECT_EQ(program.wait(), 0);
  const std::string events = program.text("events");
  for (const char* name :
       {"challenge", "registered", "calling", "established", "media", "ended", "deregistered"}) {
    EXPECT_NE(events.find(fmt::format("\"event\":\"{}\"", name)), std::string::npos) << name << "\n"
                                                                                     << events;
  }
  EXPECT_EQ(events.find("discarded"), std::string::npos) << events;
  EXPECT_EQ(events.find("deviation"), std::string::npos) << events;
  EXPECT_NE(program.text("trace").find(" esp\nREGISTER "), std::string::npos);
  EXPECT_EQ(run("ip xfrm state"), "");
  EXPECT_EQ(run("ip xfrm policy"), "");
}

// SAs and policies belong to the kernel and would outlive the process: with the challenge answered,
// and with one set in use and another one half made.
TEST_F(KernelTest, ASignalLeavesNothingBehind) {
  for (const int number : {SIGTERM, SIGINT, SIGHUP}) {
    PeerSockets peer(namespaces_, {5060, kPortPc, kPortPs});
    Program program(std::string(kConfig), "register\nwait registered 5\nregister\nsleep 60\n");
    auto request = peer.receive();
    ASSERT_TRUE(request);
    secure(namespaces_, request->message, kIk, 0);
    peer.answer(*request, "401 Unauthorized", 5060, challenge(kNonce, 0));
    request = peer.receive();
    ASSERT_TRUE(request);
    if (number != SIGHUP) {
      peer.answer(*request, "200 OK", kPortPc, accept(request->message, 3600));
      request = peer.receive();
      ASSERT_TRUE(request);
      peer.answer(*request, "401 Unauthorized", kPortPc, challenge(kNonce2, 1));
      EXPECT_TRUE(program.reached("registered"));
      for (int i = 0; i < 500 && run("ip xfrm state count") != "\t SAD count 8\n"; ++i) {
        usleep(10'000);
      }
    }
    EXPECT_EQ(run("ip xfrm state count"),
              number == SIGHUP ? "\t SAD count 4\n" : "\t SAD count 8\n");
    program.signal(number);
    EXPECT_EQ(program.wait(), 128 + number);
    EXPECT_EQ(run("ip xfrm state"), "");
    EXPECT_EQ(run("ip xfrm policy"), "");
    const Namespaces::AtPcscf at(namespaces_);
    run("ip xfrm state flush && ip xfrm policy flush");
  }
}

std::string own_path() {
  std::array<char, PATH_MAX> path{};
  const ssize_t size = readlink("/proc/self/exe", path.data(), path.size());
  return {path.data(), size > 0 ? static_cast<size_t>(size) : 0};
}

// Runs as a program of its own: unshare(CLONE_NEWUSER) fails in a process with several threads, and
// under TSan a forked child has a second one.
constexpr std::string_view kUseForeignNetwork = "--use-foreign-network";
int use_foreign_network() {
  XfrmDatabase xfrm(kUe, kPcscf);
  const Result<void> opened = xfrm.open();
  if (opened) return 1;
  std::puts(opened.error().message.c_str());
  return xfrm.guard(20000) ? 1 : 0;
}

// In a namespace that the program's user namespace does not own it touches nothing. The machine's
// own namespace looks the same from "unshare -Ur".
TEST_F(KernelTest, TheProgramRefusesANetworkThatIsNotItsOwn) {
  const std::string file = testing::TempDir() + "ims_client_refused_" + random_token() + ".yaml";
  std::ofstream(file) << kConfig;
  const std::string output = run(fmt::format(
      "(echo register | unshare -Ur {} {}) 2>&1; test $? -eq 2", GSTACK_IMS_CLIENT, file));
  EXPECT_NE(output.find("IPsec needs a network namespace of its own"), std::string::npos) << output;
  EXPECT_EQ(output.find("event"), std::string::npos) << output;
  EXPECT_EQ(run("ip xfrm policy"), "");
  std::remove(file.c_str());

  // The library itself refuses as well, whoever uses it.
  const std::string library = run(fmt::format("unshare -Ur {} {}", own_path(), kUseForeignNetwork));
  EXPECT_NE(library.find("IPsec needs a network namespace of its own"), std::string::npos)
      << library;
  EXPECT_EQ(run("ip xfrm policy"), "");
}

TEST_F(KernelTest, TheProgramReportsAFailedScenario) {
  PeerSockets peer(namespaces_, {5060});
  Program silent(std::string(kConfig), "register\nwait registered 0.2\ncall sip:b@h\n");
  EXPECT_EQ(silent.wait(), 1);
  EXPECT_EQ(silent.text("events"), "");  // nothing after the failed wait
  Program wrong(std::string(kConfig), "dance\nquit\nregister\n");
  EXPECT_EQ(wrong.wait(), 1);
  Program unreadable("ue: 1\n", "");
  EXPECT_EQ(unreadable.wait(), 2);
}

}  // namespace
}  // namespace gstack::ims_client

int main(int argc, char** argv) {
  constexpr std::string_view kInside = "--inside-unshare";
  using namespace gstack::ims_client;
  std::vector<std::string> arguments(argv + 1, argv + argc);
  if (!arguments.empty() && arguments.front() == kUseForeignNetwork) return use_foreign_network();
  if (!arguments.empty() && arguments.front() == kInside) {
    // The tests flush XFRM: as root in the machine's own namespace that would end its VPNs.
    if (const auto isolated = require_isolation(read_network_namespace()); !isolated) {
      std::fputs((isolated.error().message + "\n").c_str(), stderr);
      return 1;
    }
    testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
  }
  arguments.insert(arguments.begin(), {"unshare", "-Urn", "--", own_path(), std::string(kInside)});
  std::vector<char*> command;
  command.reserve(arguments.size() + 1);
  for (std::string& argument : arguments) command.push_back(argument.data());
  command.push_back(nullptr);
  execvp(command.front(), command.data());
  std::perror("unshare");
  return 1;
}
