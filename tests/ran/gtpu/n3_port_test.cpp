// The program runs itself again inside "unshare -Urn": a network of its own, no privilege needed.
// The UPF is a plain socket (Peer). All its messages, and all that are expected from the gNB, are
// written octet by octet from TS 29.281 V17.5.0 (clauses without a document) and TS 38.415 V17.1.0.

#include "ran/gtpu/n3_port.h"

#include <fcntl.h>
#include <gtest/gtest.h>
#include <linux/sock_diag.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "common/log/log.h"
#include "common/metrics/metrics.h"
#include "common/rt/guard.h"
#include "tests/common/log/support.h"
#include "tests/common/rt_guard/require.h"
#include "tests/ran/gtpu/support.h"

namespace gstack::ran {
namespace {

GSTACK_REQUIRE_RT_GUARD();

using namespace test;

constexpr UeKey kUe{UeIndex{3}, 7};
constexpr UeKey kOtherUe{UeIndex{4}, 1};
constexpr PduSessionId kSession = 5;
constexpr uint32_t kUlTeid = 0xA1B2C3D4;
constexpr uint32_t kDlTeid = 0x00100305;  // generation 1, index 0x00305
constexpr uint8_t kQfi = 9;

// Figure 5.1-1; S = 1 and TEID 0 in all of them. Clauses 7.2.1, 7.2.2 with 8.2, 7.2.3 with 8.5,
// 7.3.1 with 8.3 and 8.4.
Bytes signalling(uint8_t type, uint16_t sequence, const Bytes& elements) {
  return Bytes{0x32, type} + be16(4 + elements.size()) + be32(0) + be16(sequence) + Bytes{0, 0} +
         elements;
}
Bytes echo_request(uint16_t sequence) { return signalling(1, sequence, {}); }
Bytes echo_response(uint16_t sequence) { return signalling(2, sequence, {14, 0}); }
Bytes error_indication(uint32_t teid, const Bytes& address) {
  return signalling(26, 0, Bytes{16} + be32(teid) + Bytes{133} + be16(address.size()) + address);
}
Bytes extension_notification() { return signalling(31, 0, {141, 1, 0x85}); }

// The other direction of dl_g_pdu(): PDU Type 1 (TS 38.415 figure 5.5.2.2-1).
Bytes ul_g_pdu(uint32_t teid, uint8_t qfi, const Bytes& t_pdu) {
  Bytes out = dl_g_pdu(teid, qfi, t_pdu);
  out[13] = 0x10;
  return out;
}

const Bytes kUpfOctets{127, 0, 0, 1};
const Bytes kGnbOctets{127, 0, 0, 2};
const Bytes kPacket{0x45, 0x00, 0x00, 0x04, 0xCA, 0xFE};

class Sink final : public IN3Sink {
 public:
  void on_error_indication(UeKey ue, PduSessionId session) noexcept override {
    const rt::RtExemption exempt;
    errors.emplace_back(ue, session);
    if (then) {
      then();
    }
  }
  void on_path_failure(const IpAddress& peer) noexcept override {
    const rt::RtExemption exempt;
    failures.emplace_back(peer.bytes.begin(), peer.bytes.begin() + peer.len);
    if (then) {
      then();
    }
  }

  std::vector<std::pair<UeKey, PduSessionId>> errors;
  std::vector<Bytes> failures;
  std::function<void()> then;
};

struct Item {
  UeKey ue;
  PduSessionId session;
  Qfi qfi;
  Bytes sdu;
  uint32_t capacity, front, behind;  // of the block
  friend bool operator==(const Item&, const Item&) = default;
};

// Counts from its construction on.
class Counted {
 public:
  explicit Counted(const char* name, const char* label = "")
      : counter_(metrics::counter(name, label)), start_(counter_.value()) {}
  uint64_t operator()() const { return counter_.value() - start_; }

 private:
  metrics::Counter& counter_;
  uint64_t start_;
};

class N3 : public testing::Test {
 protected:
  // Block sizes of ran-protocols.md 9.1
  explicit N3(uint32_t blocks = 256, uint32_t large_blocks = 32)
      : packets(2304, blocks), large(9344, large_blocks) {}

  void open(const N3Options& options = {}, const char* address = kGnb) {
    auto made = make_n3_port({.local_address = ip(address)}, *packets, *large, sink, options);
    ASSERT_TRUE(made) << made.error().message;
    port = std::move(made).value();
  }
  void open_with_tunnel(const N3Options& options = {}) {
    open(options);
    ASSERT_TRUE(add(kUe, kSession, kUlTeid, kDlTeid));
  }
  bool add(UeKey ue, PduSessionId session, uint32_t ul_teid, uint32_t dl_teid,
           const char* to = kUpf) {
    const rt::RtScope scope;
    return port->add_tunnel(ue, session, {.peer = ip(to), .teid = ul_teid}, dl_teid);
  }
  void remove(UeKey ue, PduSessionId session) {
    const rt::RtScope scope;
    port->remove_tunnel(ue, session);
  }
  void tick(uint64_t now_us) {
    const rt::RtScope scope;
    port->tick(now_us);
  }

  bool readable(int timeout_ms = 0) const {
    pollfd polled{port->fd(), POLLIN, 0};
    return poll(&polled, 1, timeout_ms) == 1;
  }
  size_t receive_batch(std::span<GtpRxItem> out) {
    const rt::RtScope scope;
    return port->receive(out);
  }
  // Waits for the first datagram, then takes what there is.
  std::vector<Item> receive() {
    std::vector<Item> out;
    EXPECT_TRUE(readable(1000)) << "nothing has arrived";
    while (readable()) {
      std::array<GtpRxItem, 32> items{};
      const size_t n = receive_batch(items);
      for (size_t i = 0; i < n; ++i) {
        out.push_back(describe(items[i]));
      }
    }
    return out;
  }
  static Item describe(GtpRxItem& item) {
    const std::span<const uint8_t> bytes = item.sdu.bytes();
    Item out{item.ue, item.session, item.qfi, {bytes.begin(), bytes.end()}, 0, 0, 0};
    const BufferRef ref = item.sdu.release();
    out.capacity = ref.block->capacity;
    out.front = ref.offset;
    out.behind = ref.block->capacity - ref.offset - ref.len;
    item.sdu = BufferPtr::adopt(ref);
    return out;
  }
  // Nothing was sent to the UPF: the answer to its next request comes first.
  void expect_no_answer() {
    upf.send(echo_request(0xEEEE));
    receive();
    const auto answer = upf.receive();
    ASSERT_TRUE(answer);
    EXPECT_EQ(answer->bytes, echo_response(0xEEEE));
  }
  void expect_answer(const Bytes& bytes) {
    const auto answer = upf.receive();
    ASSERT_TRUE(answer) << "no answer";
    EXPECT_EQ(*answer, (Datagram{kGnb, kGtpPort, bytes}));
  }
  void send(const std::vector<GtpTxItem>& items) {
    const rt::RtScope scope;
    port->send(items);
  }
  GtpTxItem ul(const Bytes& sdu, UeKey ue = kUe, PduSessionId session = kSession) {
    const BufferPtr buffer = packets.buffer(sdu, 77);
    return {ue, session, kQfi, BufferView(buffer, 0, static_cast<uint32_t>(sdu.size()))};
  }

  Pool packets, large;
  Sink sink;
  Peer upf;
  std::unique_ptr<IN3Port> port;
};

// --- Uplink

TEST_F(N3, UplinkOnTheWire) {
  open_with_tunnel();
  send({ul(kPacket)});
  const auto datagram = upf.receive();
  ASSERT_TRUE(datagram);
  EXPECT_EQ(*datagram, (Datagram{kGnb, kGtpPort, {0x34, 0xFF, 0x00, 0x0E, 0xA1, 0xB2, 0xC3, 0xD4,
                                                  0x00, 0x00, 0x00, 0x85, 0x01, 0x10, 0x09, 0x00,
                                                  0x45, 0x00, 0x00, 0x04, 0xCA, 0xFE}}));
}

TEST_F(N3, SendsEveryTunnelToItsUpf) {
  open_with_tunnel();
  Peer second("127.0.0.3");
  ASSERT_TRUE(add(kUe, 6, 0, kDlTeid + 1, "127.0.0.3"));  // TEID 0 of a peer is valid (5.1)
  ASSERT_TRUE(add(kOtherUe, kSession, 0xFFFFFFFF, kDlTeid + 2));
  send({ul({1}), ul({2}, kUe, 6), ul({3}, kOtherUe), ul({4})});
  EXPECT_EQ(second.receive()->bytes, ul_g_pdu(0, kQfi, {2}));
  EXPECT_EQ(upf.receive()->bytes, ul_g_pdu(kUlTeid, kQfi, {1}));
  EXPECT_EQ(upf.receive()->bytes, ul_g_pdu(0xFFFFFFFF, kQfi, {3}));
  EXPECT_EQ(upf.receive()->bytes, ul_g_pdu(kUlTeid, kQfi, {4}));
}

TEST_F(N3, SendsMoreThanOneBatchInOrder) {
  open_with_tunnel();
  std::vector<GtpTxItem> items;
  std::vector<Bytes> sdus;
  for (uint32_t i = 0; i < 70; ++i) {
    sdus.push_back(pattern(1 + i * 20, i));
    items.push_back(ul(sdus.back()));
  }
  send(items);
  for (const Bytes& sdu : sdus) {
    const auto datagram = upf.receive();
    ASSERT_TRUE(datagram);
    ASSERT_EQ(datagram->bytes, ul_g_pdu(kUlTeid, kQfi, sdu));
  }
}

TEST_F(N3, DropsUplinkWithoutATunnel) {
  open_with_tunnel();
  const Counted dropped("n3_tx_dropped", "no_tunnel");
  send({ul({1}, kUe, 6), ul({2}, {kUe.index, 8}), ul({3}, kNoUe), ul({4})});
  EXPECT_EQ(upf.receive()->bytes, ul_g_pdu(kUlTeid, kQfi, {4}));
  EXPECT_EQ(dropped(), 3U);
  remove(kUe, kSession);
  send({ul({5})});
  EXPECT_EQ(dropped(), 4U);
  EXPECT_EQ(upf.discard(), 0U);
}

// The rest of a batch still goes out if one of its packets cannot be sent.
TEST_F(N3, SkipsWhatTheSocketRefuses) {
  open_with_tunnel();
  ASSERT_TRUE(add(kUe, 6, 1, kDlTeid + 1, "192.0.2.1"));  // no route in this network
  const Counted refused("n3_tx_dropped", "socket");
  send({ul({1}), ul({2}, kUe, 6), ul({3}), ul({4}, kUe, 6)});
  EXPECT_EQ(upf.receive()->bytes, ul_g_pdu(kUlTeid, kQfi, {1}));
  EXPECT_EQ(upf.receive()->bytes, ul_g_pdu(kUlTeid, kQfi, {3}));
  EXPECT_EQ(refused(), 2U);
}

// --- Downlink

TEST_F(N3, DownlinkArrivesInPlace) {
  open_with_tunnel();
  upf.send(dl_g_pdu(kDlTeid, kQfi, kPacket));
  // 128 octets in front of the SDU (ran-protocols.md 9.1)
  EXPECT_EQ(receive(), (std::vector<Item>{{kUe, kSession, kQfi, kPacket, 2304, 128, 2304 - 134}}));
}

TEST_F(N3, AcceptsEveryHeaderOfADownlinkPacket) {
  open_with_tunnel();
  const auto g_pdu = [](uint8_t flags, const Bytes& rest) {
    return Bytes{flags, 0xFF} + be16(rest.size()) + be32(kDlTeid) + rest;
  };
  const std::vector<Bytes> datagrams{
      // E and S: a sequence number, not read
      g_pdu(0x36, Bytes{0x12, 0x34, 0, 0x85} + Bytes{1, 0x00, 0x3F, 0} + kPacket),
      // PPP and RQI, PPI = 5, padding
      g_pdu(0x34, Bytes{0, 0, 0, 0x85} + Bytes{2, 0x00, 0xFF, 0xA0, 0, 0, 0, 0} + kPacket),
      // QMP: a time stamp of 8 octets, padding
      g_pdu(0x34,
            Bytes{0, 0, 0, 0x85} + Bytes{3, 0x08, 0x3F} + Bytes(8, 0xEE) + Bytes{0} + kPacket),
      // An extension header that need not be understood follows the container.
      g_pdu(0x34,
            Bytes{0, 0, 0, 0x85} + Bytes{1, 0x00, 0x3F, 0x40} + Bytes{1, 0x08, 0x68, 0} + kPacket),
  };
  for (const Bytes& datagram : datagrams) {
    upf.send(datagram);
    const std::vector<Item> items = receive();
    ASSERT_EQ(items.size(), 1U);
    EXPECT_EQ(items[0].qfi, 63);
    EXPECT_EQ(items[0].sdu, kPacket);
    EXPECT_GE(items[0].front, 128U);
    EXPECT_GE(items[0].behind, 4U);
  }
}

// 2304 - 112 - 4: what a block of pkt_up takes in, with 16 octets of header. A longer SDU gets a
// block of pkt_up_large, up to 9200 octets; PDCP takes 9000 (TS 38.323 V17.5.0 4.3.1).
TEST_F(N3, TakesSdusOfEverySize) {
  open_with_tunnel();
  const Counted too_long("n3_rx_dropped", "too_long");
  for (const size_t size : {1U, 1400U, 1500U, 2160U, 2172U, 2173U, 5000U, 9000U, 9200U}) {
    const Bytes sdu = pattern(size);
    upf.send(dl_g_pdu(kDlTeid, kQfi, sdu));
    const std::vector<Item> items = receive();
    ASSERT_EQ(items.size(), 1U) << size;
    EXPECT_EQ(items[0].sdu, sdu) << size;
    EXPECT_EQ(items[0].capacity, size <= 2172 ? 2304U : 9344U) << size;
    EXPECT_EQ(items[0].front, 128U);
    EXPECT_GE(items[0].behind, 4U) << size;
  }
  EXPECT_EQ(too_long(), 0U);
  upf.send(dl_g_pdu(kDlTeid, kQfi, pattern(9201)));
  upf.send(dl_g_pdu(kDlTeid, kQfi, pattern(60000)));
  EXPECT_TRUE(receive().empty());
  EXPECT_EQ(too_long(), 2U);
  expect_no_answer();
}

TEST_F(N3, KeepsTheOrderOfABatch) {
  open_with_tunnel();
  ASSERT_TRUE(add(kOtherUe, 1, 1, 0xFFFFFFFF));
  std::vector<Item> expected;
  constexpr uint32_t kPackets = 70;  // no more than a socket holds on a stock kernel
  for (uint32_t i = 0; i < kPackets; ++i) {
    const Bytes sdu = pattern(1 + i * 50, i);  // some do not fit into a block of pkt_up
    const bool other = i % 3 == 0;
    upf.send(dl_g_pdu(other ? 0xFFFFFFFF : kDlTeid, static_cast<uint8_t>(i % 64), sdu));
    if (i % 5 == 0) {
      upf.send(echo_request(static_cast<uint16_t>(i)));
    }
    expected.push_back({other ? kOtherUe : kUe, other ? PduSessionId{1} : kSession,
                        static_cast<Qfi>(i % 64), sdu, 0, 0, 0});
  }
  std::vector<Item> items = receive();
  for (Item& item : items) {
    item.capacity = item.front = item.behind = 0;
  }
  EXPECT_EQ(items, expected);
  for (uint32_t i = 0; i < kPackets; i += 5) {
    EXPECT_EQ(upf.receive()->bytes, echo_response(static_cast<uint16_t>(i)));
  }
}

TEST_F(N3, TakesNoMoreThanAskedFor) {
  open_with_tunnel();
  const Counted errors("n3_rx_errors");
  for (uint8_t i = 0; i < 40; ++i) {
    upf.send(dl_g_pdu(kDlTeid, i, kPacket));
  }
  std::array<GtpRxItem, 40> items{};
  EXPECT_EQ(receive_batch(std::span(items).first(0)), 0U);
  ASSERT_EQ(receive_batch(std::span(items).first(3)), 3U);
  EXPECT_EQ(items[2].qfi, 2);
  ASSERT_EQ(receive_batch(items), 32U);  // ran-protocols.md 11
  EXPECT_EQ(items[0].qfi, 3);
  EXPECT_EQ(items[31].qfi, 34);
  ASSERT_EQ(receive_batch(items), 5U);
  EXPECT_EQ(items[4].qfi, 39);
  EXPECT_EQ(receive_batch(items), 0U);
  EXPECT_FALSE(readable());
  EXPECT_EQ(errors(), 0U);  // an empty socket is none
}

// --- G-PDUs that are not for ran-up

TEST_F(N3, AnswersAnUnknownTeidWithAnErrorIndication) {
  open_with_tunnel();
  const Counted unknown("n3_rx_dropped", "unknown_teid"), old("n3_rx_dropped", "old_teid");
  // From another port: the answer goes to 2152 all the same (4.4.2.4).
  Peer other_port(kUpf, 40000);
  other_port.send(dl_g_pdu(0x00100306, kQfi, kPacket));
  EXPECT_TRUE(receive().empty());
  expect_answer(error_indication(0x00100306, kGnbOctets));
  EXPECT_EQ(other_port.discard(), 0U);
  // Even without a PDU Session Container.
  upf.send(Bytes{0x30, 0xFF, 0, 1, 0x12, 0x34, 0x56, 0x78, 0x45});
  receive();
  expect_answer(error_indication(0x12345678, kGnbOctets));
  EXPECT_EQ(unknown(), 2U);
  EXPECT_EQ(old(), 0U);
}

TEST_F(N3, DoesNotAnswerTeidZero) {
  open_with_tunnel();
  const Counted unknown("n3_rx_dropped", "unknown_teid");
  upf.send(dl_g_pdu(0, kQfi, kPacket));
  EXPECT_TRUE(receive().empty());
  EXPECT_EQ(unknown(), 1U);
  expect_no_answer();
}

// The index of a TEID is used again with the next generation (ran-protocols.md 7.3).
TEST_F(N3, DropsAnOldGenerationOfATeid) {
  open_with_tunnel();
  remove(kUe, kSession);
  const Counted unknown("n3_rx_dropped", "unknown_teid"), old("n3_rx_dropped", "old_teid");
  upf.send(dl_g_pdu(kDlTeid, kQfi, kPacket));
  EXPECT_TRUE(receive().empty());
  expect_answer(error_indication(kDlTeid, kGnbOctets));
  EXPECT_EQ(unknown(), 1U);

  constexpr UeKey kNextUe{kUe.index, 8};
  constexpr uint32_t kNextTeid = kDlTeid + 0x00100000;
  ASSERT_TRUE(add(kNextUe, kSession, 1, kNextTeid));
  upf.send(dl_g_pdu(kDlTeid, kQfi, kPacket));
  upf.send(dl_g_pdu(kNextTeid, kQfi, Bytes{7}));
  const std::vector<Item> items = receive();
  ASSERT_EQ(items.size(), 1U);
  EXPECT_EQ(items[0].ue, kNextUe);
  EXPECT_EQ(items[0].sdu, Bytes{7});
  expect_answer(error_indication(kDlTeid, kGnbOctets));
  EXPECT_EQ(old(), 1U);
  EXPECT_EQ(unknown(), 1U);
}

TEST_F(N3, DropsAPacketWithoutADlContainer) {
  open_with_tunnel();
  const Counted no_qfi("n3_rx_dropped", "no_qfi");
  upf.send(Bytes{0x30, 0xFF} + be16(kPacket.size()) + be32(kDlTeid) + kPacket);
  upf.send(ul_g_pdu(kDlTeid, kQfi, kPacket));
  EXPECT_TRUE(receive().empty());
  EXPECT_EQ(no_qfi(), 2U);
  expect_no_answer();
}

// For the delay measurement (5.2.2.7)
TEST_F(N3, DropsAPacketWithoutData) {
  open_with_tunnel();
  const Counted no_data("n3_rx_dropped", "no_data");
  upf.send(dl_g_pdu(kDlTeid, kQfi, {}));
  EXPECT_TRUE(receive().empty());
  EXPECT_EQ(no_data(), 1U);
  expect_no_answer();
}

// Clause 9.1 with TS 29.060 V17.4.0 11.1.1 and 11.1.2
TEST_F(N3, DropsWhatCannotBeRead) {
  open_with_tunnel();
  const Counted malformed("n3_rx_dropped", "malformed"), other("n3_rx_dropped", "unsupported");
  Bytes longer = dl_g_pdu(kDlTeid, kQfi, kPacket);
  ++longer[3];  // the Length field, against the size of the datagram
  Bytes shorter = dl_g_pdu(kDlTeid, kQfi, kPacket);
  --shorter[3];
  Bytes large_one = dl_g_pdu(kDlTeid, kQfi, pattern(5000));
  --large_one[3];
  Bytes request = echo_request(1);
  ++request[3];
  for (const Bytes& datagram :
       {longer, shorter, large_one, request, Bytes{}, Bytes{0x30, 0xFF, 0, 0, 0, 0, 0},
        // the chain ends within the container
        Bytes{0x34, 0xFF, 0, 5} + be32(kDlTeid) + Bytes{0, 0, 0, 0x85, 1},
        // an Error Indication without the address
        signalling(26, 0, Bytes{16} + be32(kUlTeid))}) {
    upf.send(datagram);
  }
  EXPECT_TRUE(receive().empty());
  EXPECT_EQ(malformed(), 8U);
  Bytes version2 = dl_g_pdu(kDlTeid, kQfi, kPacket);
  version2[0] = 0x54;
  Bytes gtp_prime = dl_g_pdu(kDlTeid, kQfi, kPacket);
  gtp_prime[0] = 0x24;
  Bytes later_pdu_type = dl_g_pdu(kDlTeid, kQfi, kPacket);
  later_pdu_type[13] = 0x20;
  for (const Bytes& datagram : {version2, gtp_prime, later_pdu_type}) {
    upf.send(datagram);
  }
  EXPECT_TRUE(receive().empty());
  EXPECT_EQ(other(), 3U);
  expect_no_answer();
  EXPECT_TRUE(sink.errors.empty());
}

// Clauses 5.2.1, 7.2.3, 4.4.2.5
TEST_F(N3, ReportsAnExtensionHeaderItMustUnderstand) {
  open_with_tunnel();
  const Counted extension("n3_rx_dropped", "extension");
  Peer other_port(kUpf, 40000);
  // 0x84, NR RAN Container
  other_port.send(Bytes{0x34, 0xFF} + be16(8 + kPacket.size()) + be32(kDlTeid) +
                  Bytes{0, 0, 0, 0x84, 1, 0, 0, 0} + kPacket);
  EXPECT_TRUE(receive().empty());
  expect_answer(extension_notification());
  other_port.send(Bytes{0x36, 1} + be16(8) + be32(0) + Bytes{0, 9, 0, 0xC0, 1, 0, 0, 0});
  EXPECT_TRUE(receive().empty());
  expect_answer(extension_notification());
  EXPECT_EQ(other_port.discard(), 0U);
  EXPECT_EQ(extension(), 2U);
}

// --- Signalling

TEST_F(N3, AnswersAnEchoRequest) {
  open();  // also without a session (7.2.1)
  const Counted requests("n3_rx_signalling", "echo_request");
  Peer other_port(kUpf, 40000);
  other_port.send(echo_request(0xBEEF));
  EXPECT_TRUE(receive().empty());
  const auto answer = other_port.receive();  // back to the source port (4.4.2.2)
  ASSERT_TRUE(answer);
  EXPECT_EQ(*answer, (Datagram{kGnb, kGtpPort, echo_response(0xBEEF)}));
  // With a Private Extension (8.6) that makes it longer than a block of pkt_up
  upf.send(signalling(1, 2, Bytes{255} + be16(3000) + Bytes(3000, 0xAB)));
  EXPECT_TRUE(receive().empty());
  expect_answer(echo_response(2));
  // S = 0, against 5.1: every request is answered all the same (11).
  upf.send(Bytes{0x30, 1, 0, 0} + be32(0));
  EXPECT_TRUE(receive().empty());
  expect_answer(echo_response(0));
  for (uint16_t i = 0; i < 40; ++i) {
    upf.send(echo_request(i));
  }
  EXPECT_TRUE(receive().empty());
  for (uint16_t i = 0; i < 40; ++i) {
    expect_answer(echo_response(i));
  }
  EXPECT_EQ(requests(), 43U);
}

TEST_F(N3, ReportsAnErrorIndicationOncePerTunnel) {
  open_with_tunnel();
  ASSERT_TRUE(add(kUe, 6, kUlTeid, kDlTeid + 1, "127.0.0.3"));  // the same TEID of another UPF
  ASSERT_TRUE(add(kOtherUe, 1, kUlTeid + 1, kDlTeid + 2));
  const Counted indications("n3_rx_signalling", "error_indication");
  // The TEID and the address are those of the UL packet; where the message comes from is of no
  // importance (4.4.2.4 NOTE).
  Peer elsewhere("127.0.0.9", 40000);
  elsewhere.send(error_indication(kUlTeid, kUpfOctets));
  elsewhere.send(error_indication(kUlTeid, kUpfOctets));
  EXPECT_TRUE(receive().empty());
  using Errors = std::vector<std::pair<UeKey, PduSessionId>>;
  EXPECT_EQ(sink.errors, (Errors{{kUe, kSession}}));
  // Tunnels that are not ours: another TEID, another address
  upf.send(error_indication(kUlTeid + 9, kUpfOctets));
  upf.send(error_indication(kUlTeid, {127, 0, 0, 8}));
  upf.send(error_indication(kUlTeid, Bytes(16, 1)));
  receive();
  EXPECT_EQ(sink.errors.size(), 1U);
  upf.send(error_indication(kUlTeid, {127, 0, 0, 3}));
  upf.send(error_indication(kUlTeid + 1, kUpfOctets));
  receive();
  EXPECT_EQ(sink.errors, (Errors{{kUe, kSession}, {kUe, 6}, {kOtherUe, 1}}));
  EXPECT_EQ(indications(), 7U);

  // ModifySession
  remove(kUe, kSession);
  upf.send(error_indication(kUlTeid, kUpfOctets));
  receive();
  EXPECT_EQ(sink.errors.size(), 3U);
  ASSERT_TRUE(add(kUe, kSession, kUlTeid, kDlTeid));
  upf.send(error_indication(kUlTeid, kUpfOctets));
  receive();
  EXPECT_EQ(sink.errors.size(), 4U);
}

TEST_F(N3, IgnoresAnErrorIndicationForARemovedTunnel) {
  open_with_tunnel();
  remove(kUe, kSession);
  upf.send(error_indication(kUlTeid, kUpfOctets));
  EXPECT_TRUE(receive().empty());
  EXPECT_TRUE(sink.errors.empty());
}

TEST_F(N3, CountsWhatItNeedNotAnswer) {
  open_with_tunnel();
  const Counted end("n3_rx_signalling", "end_marker"), unexpected("n3_rx_signalling", "unexpected"),
      notification("n3_rx_signalling", "extension_notification");
  upf.send(Bytes{0x30, 254, 0, 0} + be32(kDlTeid));  // 7.3.2
  upf.send(Bytes{0x30, 254, 0, 0} + be32(0x55));     // without a context: ignored
  EXPECT_TRUE(receive().empty());
  EXPECT_EQ(end(), 2U);
  upf.send(extension_notification());
  EXPECT_TRUE(receive().empty());
  EXPECT_EQ(notification(), 1U);
  upf.send(echo_response(77));                       // nobody has asked
  upf.send(Bytes{0x30, 253, 0, 0} + be32(kDlTeid));  // Tunnel Status
  upf.send(Bytes{0x30, 200, 0, 0} + be32(0));        // TS 29.060 V17.4.0 11.1.3
  EXPECT_TRUE(receive().empty());
  EXPECT_EQ(unexpected(), 3U);
  expect_no_answer();
}

// --- Supervision of the paths (7.2.1, 11, 12.3; ran-protocols.md 7.3)

constexpr uint64_t kSecond = 1'000'000;
constexpr uint64_t kStart = 5'000 * kSecond;

class N3Path : public N3 {
 protected:
  // The sequence number of the one Echo Request that this tick sends; nullopt: none.
  std::optional<uint16_t> echo_at(uint64_t second, Peer& peer) {
    tick(kStart + second * kSecond);
    pollfd polled{peer.fd(), POLLIN, 0};
    if (poll(&polled, 1, 0) != 1) {
      return std::nullopt;
    }
    const Datagram request = *peer.receive();
    const auto sequence =
        static_cast<uint16_t>(uint32_t{request.bytes.at(8)} << 8 | request.bytes.at(9));
    EXPECT_EQ(request, (Datagram{kGnb, kGtpPort, echo_request(sequence)}));
    EXPECT_EQ(peer.discard(), 0U);
    return sequence;
  }
  std::optional<uint16_t> echo_at(uint64_t second) { return echo_at(second, upf); }
  void respond(uint16_t sequence, Peer& peer) {
    peer.send(echo_response(sequence));
    EXPECT_TRUE(receive().empty());
  }
};

TEST_F(N3Path, AsksOnceAMinuteWhileAnswersCome) {
  open();
  EXPECT_EQ(echo_at(0), std::nullopt);  // no session uses the path
  ASSERT_TRUE(add(kUe, kSession, kUlTeid, kDlTeid));
  ASSERT_TRUE(add(kUe, 6, 1, kDlTeid + 1));  // the same path
  std::vector<uint64_t> asked;
  const Counted responses("n3_rx_signalling", "echo_response");
  std::optional<uint16_t> last;
  for (uint64_t second = 1; second <= 200; ++second) {
    if (const auto sequence = echo_at(second)) {
      EXPECT_NE(sequence, last);
      last = sequence;
      asked.push_back(second);
      respond(*sequence, upf);
    }
  }
  EXPECT_EQ(asked, (std::vector<uint64_t>{1, 61, 121, 181}));
  EXPECT_EQ(responses(), 4U);
  EXPECT_TRUE(sink.failures.empty());
}

TEST_F(N3Path, ReportsASilentPathAfterFiveRequests) {
  open_with_tunnel();
  const Counted failures("n3_path_failures");
  std::vector<uint64_t> asked;
  std::vector<uint16_t> sequences;
  for (uint64_t second = 0; second < 15; ++second) {
    if (const auto sequence = echo_at(second)) {
      asked.push_back(second);
      sequences.push_back(*sequence);
    }
  }
  EXPECT_EQ(asked, (std::vector<uint64_t>{0, 3, 6, 9, 12}));
  EXPECT_EQ(sequences, std::vector<uint16_t>(5, sequences[0]));
  EXPECT_TRUE(sink.failures.empty());
  EXPECT_EQ(echo_at(15), std::nullopt);
  EXPECT_EQ(sink.failures, std::vector<Bytes>{kUpfOctets});
  // The sessions that ran-cp has not released yet stay supervised.
  for (uint64_t second = 16; second < 60; ++second) {
    EXPECT_EQ(echo_at(second), std::nullopt);
  }
  EXPECT_EQ(sink.failures.size(), 1U);
  const auto next = echo_at(60);
  ASSERT_TRUE(next);
  EXPECT_NE(*next, sequences[0]);
  EXPECT_EQ(failures(), 1U);
}

TEST_F(N3Path, TakesALateAnswerButNoOther) {
  open_with_tunnel();
  const Counted unexpected("n3_rx_signalling", "unexpected");
  const auto sequence = echo_at(0);
  ASSERT_TRUE(sequence);
  Peer elsewhere("127.0.0.9");
  respond(*sequence, elsewhere);
  respond(static_cast<uint16_t>(*sequence + 1), upf);
  EXPECT_EQ(unexpected(), 2U);
  // S = 0: the sequence number is missing, though it would be the right one if read (5.1).
  upf.send(Bytes{0x30, 2, 0, 6} + be32(0) + be16(*sequence) + Bytes{0, 0, 14, 0});
  upf.send(Bytes{0x30, 2, 0, 2} + be32(0) + Bytes{14, 0});
  EXPECT_TRUE(receive().empty());
  EXPECT_EQ(unexpected(), 4U);
  EXPECT_EQ(echo_at(3), sequence);
  EXPECT_EQ(echo_at(6), sequence);
  respond(*sequence, upf);
  EXPECT_EQ(unexpected(), 4U);
  respond(*sequence, upf);  // to the request that was sent again
  EXPECT_EQ(unexpected(), 5U);
  for (uint64_t second = 7; second < 60; ++second) {
    EXPECT_EQ(echo_at(second), std::nullopt);
  }
  EXPECT_TRUE(echo_at(60));
  EXPECT_TRUE(sink.failures.empty());
}

TEST_F(N3Path, SupervisesEveryPathOnItsOwn) {
  open_with_tunnel();
  Peer second_upf("127.0.0.3");
  ASSERT_TRUE(add(kOtherUe, 1, 1, kDlTeid + 1, "127.0.0.3"));
  tick(kStart);
  const auto first = upf.receive(), second = second_upf.receive();
  ASSERT_TRUE(first && second);
  EXPECT_NE(first->bytes, second->bytes);  // unique among the outstanding ones (11)
  respond(second->bytes[9], second_upf);
  for (uint64_t at = 3; at <= 15; at += 3) {
    tick(kStart + at * kSecond);
  }
  EXPECT_EQ(sink.failures, std::vector<Bytes>{kUpfOctets});
  EXPECT_EQ(second_upf.discard(), 0U);
}

// A path that nobody uses is not asked, and the 60 s count for it even then.
TEST_F(N3Path, StopsWithTheLastTunnel) {
  open_with_tunnel();
  ASSERT_TRUE(add(kUe, 6, 1, kDlTeid + 1));
  const auto sequence = echo_at(0);
  ASSERT_TRUE(sequence);
  remove(kUe, 6);
  EXPECT_EQ(echo_at(3), sequence);
  remove(kUe, kSession);
  for (uint64_t second = 4; second < 40; ++second) {
    EXPECT_EQ(echo_at(second), std::nullopt);
  }
  ASSERT_TRUE(add(kUe, kSession, kUlTeid, kDlTeid));
  for (uint64_t second = 40; second < 60; ++second) {
    EXPECT_EQ(echo_at(second), std::nullopt);
  }
  EXPECT_TRUE(sink.failures.empty());
  EXPECT_TRUE(echo_at(60));
}

TEST_F(N3Path, TakesOtherTimes) {
  open({.echo_interval_s = 90, .t3_response_ms = 1000, .n3_requests = 2});
  ASSERT_TRUE(add(kUe, kSession, kUlTeid, kDlTeid));
  EXPECT_TRUE(echo_at(0));
  EXPECT_TRUE(echo_at(1));
  EXPECT_FALSE(echo_at(2));
  EXPECT_EQ(sink.failures.size(), 1U);
  EXPECT_FALSE(echo_at(89));
  EXPECT_TRUE(echo_at(90));
}

// ran-up may drop the tunnel at once.
TEST_F(N3Path, LetsTheSinkRemoveTheTunnel) {
  open_with_tunnel();
  sink.then = [this] { port->remove_tunnel(kUe, kSession); };
  upf.send(error_indication(kUlTeid, kUpfOctets));
  receive();
  ASSERT_EQ(sink.errors.size(), 1U);
  EXPECT_EQ(echo_at(0), std::nullopt);

  ASSERT_TRUE(add(kUe, kSession, kUlTeid, kDlTeid));
  for (uint64_t second = 0; second <= 200; ++second) {
    tick(kStart + second * kSecond);
  }
  EXPECT_EQ(sink.failures.size(), 1U);
  EXPECT_EQ(upf.discard(), 5U);
}

// --- Limits

TEST_F(N3, HasRoomForItsTunnelsOnly) {
  open({.tunnels = 2});
  EXPECT_TRUE(add(kUe, 1, 1, 1));
  EXPECT_TRUE(add(kUe, 2, 2, 2));
  EXPECT_FALSE(add(kUe, 3, 3, 3));
  remove(kUe, 9);             // unknown
  remove({kUe.index, 8}, 1);  // another generation
  EXPECT_FALSE(add(kUe, 3, 3, 3));
  remove(kUe, 1);
  EXPECT_TRUE(add(kUe, 3, 3, 3));
}

TEST_F(N3, RefusesAPeerOfAnotherAddressFamily) {
  open({.tunnels = 1});
  EXPECT_FALSE(add(kUe, 1, 1, 1, kUpf6));
  EXPECT_TRUE(add(kUe, 1, 1, 1));
}

class N3ShortOfBuffers : public N3 {
 protected:
  N3ShortOfBuffers() : N3(3, 1) {}
};

TEST_F(N3ShortOfBuffers, DropsPacketsButAnswersSignalling) {
  open_with_tunnel();
  const Counted no_buffer("n3_rx_dropped", "no_buffer");
  std::array<GtpRxItem, 32> items{};
  for (uint8_t i = 0; i < 5; ++i) {
    upf.send(dl_g_pdu(kDlTeid, i, kPacket));
  }
  upf.send(echo_request(4));
  upf.send(dl_g_pdu(0x77, kQfi, kPacket));
  ASSERT_EQ(receive_batch(items), 3U);
  EXPECT_EQ(items[2].qfi, 2);
  EXPECT_EQ(no_buffer(), 2U);
  EXPECT_EQ(upf.receive()->bytes, echo_response(4));
  EXPECT_EQ(upf.receive()->bytes, error_indication(0x77, kGnbOctets));
  EXPECT_FALSE(readable());

  items = {};
  upf.send(dl_g_pdu(kDlTeid, 8, kPacket));
  ASSERT_EQ(receive_batch(items), 1U);
  EXPECT_EQ(items[0].qfi, 8);
}

TEST_F(N3ShortOfBuffers, DropsLargePacketsWithoutALargeBlock) {
  open_with_tunnel();
  const Counted no_buffer("n3_rx_dropped", "no_buffer");
  std::array<GtpRxItem, 32> items{};
  upf.send(dl_g_pdu(kDlTeid, 1, pattern(3000)));
  upf.send(dl_g_pdu(kDlTeid, 2, pattern(3000)));
  upf.send(dl_g_pdu(kDlTeid, 3, pattern(100)));
  ASSERT_EQ(receive_batch(items), 2U);
  EXPECT_EQ(items[0].qfi, 1);
  EXPECT_EQ(items[1].qfi, 3);
  EXPECT_EQ(no_buffer(), 1U);
}

// What the kernel drops because the socket is full is counted once a second.
TEST_F(N3, CountsWhatTheSocketDrops) {
  open_with_tunnel();
  std::array<uint32_t, SK_MEMINFO_VARS> info{};
  socklen_t size = sizeof(info);
  getsockopt(port->fd(), SOL_SOCKET, SO_MEMINFO, info.data(), &size);
  const bool kernel_tells = size == sizeof(info);  // qemu-user does not

  const Counted full("n3_rx_dropped", "socket_full");
  tick(0);
  constexpr size_t kSent = 6000;
  const Bytes packet = dl_g_pdu(kDlTeid, kQfi, pattern(1400));
  for (size_t i = 0; i < kSent; ++i) {
    upf.send(packet);
  }
  const size_t received = receive().size();
  ASSERT_LT(received, kSent);
  EXPECT_GE(received, 80U);  // net.core.rmem_max of a stock kernel, 212992, doubled
  tick(kSecond - 1);
  EXPECT_EQ(full(), 0U);
  tick(kSecond);
  EXPECT_EQ(full(), kernel_tells ? kSent - received : 0);
  tick(3 * kSecond);
  EXPECT_EQ(full(), kernel_tells ? kSent - received : 0);
}

// --- IPv6

class N3Ipv6 : public N3 {
 protected:
  Peer upf6{kUpf6};
};

TEST_F(N3Ipv6, CarriesEverything) {
  open({}, kGnb6);
  ASSERT_TRUE(add(kUe, kSession, kUlTeid, kDlTeid, kUpf6));
  EXPECT_FALSE(add(kUe, 6, 1, kDlTeid + 1, kUpf));
  const Bytes gnb{0xFD, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2};
  const Bytes upf_octets{0xFD, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};

  send({ul(kPacket)});
  const auto uplink = upf6.receive();
  ASSERT_TRUE(uplink);
  EXPECT_EQ(*uplink, (Datagram{kGnb6, kGtpPort, ul_g_pdu(kUlTeid, kQfi, kPacket)}));

  upf6.send(dl_g_pdu(kDlTeid, kQfi, kPacket), kGnb6);
  upf6.send(dl_g_pdu(0x99, kQfi, kPacket), kGnb6);
  Peer other_port(kUpf6, 40000);
  other_port.send(echo_request(3), kGnb6);
  EXPECT_EQ(receive().size(), 1U);
  EXPECT_EQ(upf6.receive()->bytes, error_indication(0x99, gnb));
  EXPECT_EQ(other_port.receive()->bytes, echo_response(3));

  tick(kStart);
  const auto request = upf6.receive();
  ASSERT_TRUE(request);
  EXPECT_EQ(request->bytes, echo_request(request->bytes[9]));
  upf6.send(echo_response(request->bytes[9]), kGnb6);
  receive();
  tick(kStart + 3 * kSecond);
  EXPECT_EQ(upf6.discard(), 0U);

  upf6.send(error_indication(kUlTeid, upf_octets), kGnb6);
  receive();
  EXPECT_EQ(sink.errors.size(), 1U);
  for (uint64_t second = 60; second <= 75; second += 3) {
    tick(kStart + second * kSecond);
  }
  EXPECT_EQ(sink.failures, std::vector<Bytes>{upf_octets});
}

// --- Start

TEST_F(N3, ReportsWhatIsWrongAtTheStart) {
  const auto error = [&](const IpAddress& address, const N3Options& options = {}) {
    const auto made = make_n3_port({.local_address = address}, *packets, *large, sink, options);
    EXPECT_FALSE(made);
    return made ? Error{} : made.error();
  };
  EXPECT_EQ(error(IpAddress{}).code, Errc::invalid_argument);
  EXPECT_EQ(error(ip("0.0.0.0")).code, Errc::invalid_argument);
  EXPECT_EQ(error(ip("::")).code, Errc::invalid_argument);
  EXPECT_EQ(error(ip(kGnb), {.echo_interval_s = 59}).code, Errc::invalid_argument);
  EXPECT_EQ(error(ip(kGnb), {.t3_response_ms = 0}).code, Errc::invalid_argument);
  EXPECT_EQ(error(ip(kGnb), {.n3_requests = 0}).code, Errc::invalid_argument);
  EXPECT_EQ(error(ip(kGnb), {.receive_buffer_bytes = 0}).code, Errc::invalid_argument);

  const Error foreign = error(ip("192.0.2.1"));  // TEST-NET-1 (RFC 5737) is on no interface
  EXPECT_EQ(foreign.code, Errc::io_error);
  EXPECT_EQ(foreign.message, "N3: bind to 192.0.2.1 port 2152: Cannot assign requested address");
  EXPECT_EQ(error(ip("::ffff:127.0.0.2")).code, Errc::io_error);

  open();
  EXPECT_EQ(error(ip(kGnb)).message, "N3: bind to 127.0.0.2 port 2152: Address already in use");
}

TEST_F(N3, OpensAPlainNonBlockingSocket) {
  open();
  const auto option = [](int socket, int name) {
    int value = -1;
    socklen_t size = sizeof(value);
    EXPECT_EQ(getsockopt(socket, SOL_SOCKET, name, &value, &size), 0);
    return value;
  };
  EXPECT_EQ(option(port->fd(), SO_REUSEADDR), 0);
  EXPECT_EQ(option(port->fd(), SO_REUSEPORT), 0);
  // 1 Gb/s * 10 ms / 8, or what this kernel gives a plain socket that asks for it
  constexpr int kAsked = 1'250'000;
  EXPECT_EQ(setsockopt(upf.fd(), SOL_SOCKET, SO_RCVBUF, &kAsked, sizeof(kAsked)), 0);
  EXPECT_EQ(option(port->fd(), SO_RCVBUF), option(upf.fd(), SO_RCVBUF));
  EXPECT_NE(fcntl(port->fd(), F_GETFL) & O_NONBLOCK, 0);
  EXPECT_NE(fcntl(port->fd(), F_GETFD) & FD_CLOEXEC, 0);
  const int fd = port->fd();
  port.reset();
  EXPECT_EQ(fcntl(fd, F_GETFD), -1);
}

// --- The log

using Lines = std::vector<std::string>;

class N3Log : public N3Path {
 protected:
  void SetUp() override {
    std::string pattern = (std::filesystem::temp_directory_path() / "gstack-n3-XXXXXX").string();
    ASSERT_NE(mkdtemp(pattern.data()), nullptr);
    dir_ = pattern;
    log::Config config;
    config.path = (dir_ / "gnb.log").string();
    ASSERT_TRUE(log::init(config, log::named("log")));
  }
  void TearDown() override {
    log::shutdown();
    std::filesystem::remove_all(dir_);
  }
  // Ends the log and returns its lines without the time.
  Lines finish() {
    log::shutdown();
    Lines lines = log::read_lines(dir_ / "gnb.log");
    for (std::string& line : lines) {
      line = log::without_time(line);
    }
    return lines;
  }
  // What the kernel gives a plain socket that asks for so much. A port that asks for this gets it,
  // whatever net.core.rmem_max is, and has nothing to log.
  int granted(int bytes) const {
    int value = 0;
    socklen_t size = sizeof(value);
    EXPECT_EQ(setsockopt(upf.fd(), SOL_SOCKET, SO_RCVBUF, &bytes, sizeof(bytes)), 0);
    EXPECT_EQ(getsockopt(upf.fd(), SOL_SOCKET, SO_RCVBUF, &value, &size), 0);
    return value / 2;  // socket(7)
  }

 private:
  std::filesystem::path dir_;
};

TEST_F(N3Log, WarnsOfAReceiveBufferThatIsTooSmall) {
  constexpr int kTooMuch = INT_MAX;  // the kernel stops at INT_MAX / 2 even if rmem_max is higher
  const int most = granted(kTooMuch);
  ASSERT_LT(most, kTooMuch);
  open({.receive_buffer_bytes = kTooMuch});
  EXPECT_EQ(finish(), Lines{"[slot -] [GNB] [W] n3: receive buffer of " + std::to_string(most) +
                            " bytes instead of 2147483647, see net.core.rmem_max"});
}

TEST_F(N3Log, SaysNothingOfAReceiveBufferThatIsLargeEnough) {
  open({.receive_buffer_bytes = granted(1'250'000)});
  EXPECT_EQ(finish(), Lines{});
}

TEST_F(N3Log, WritesOneLineASecondAboutExtensionHeaders) {
  open_with_tunnel({.receive_buffer_bytes = granted(1'250'000)});
  const auto send_both = [&](uint8_t extension) {
    for (int i = 0; i < 2; ++i) {
      upf.send(Bytes{0x34, 0xFF, 0, 8} + be32(kDlTeid) + Bytes{0, 0, 0, extension, 1, 0, 0, 0});
      upf.send(extension_notification());
    }
    EXPECT_TRUE(receive().empty());
  };
  send_both(0x84);
  tick(kStart);
  tick(kStart + kSecond - 1);
  send_both(0x83);  // too early
  tick(kStart + kSecond);
  send_both(0x82);
  send_both(0x81);
  const std::string head = "[slot -] [GNB] ";
  const std::string unknown = head + "[W] n3: message type=255 with the unknown extension header ";
  const std::string refused = head + "[E] n3: the UPF does not know the PDU Session Container";
  EXPECT_EQ(finish(), (Lines{unknown + "0x84", refused, unknown + "0x82", refused}));
}

using N3DeathTest = N3;

TEST_F(N3DeathTest, RejectsWhatRanCpNeverSends) {
  open_with_tunnel();
  EXPECT_DEATH(add(kUe, kSession, 1, kDlTeid + 1), "was not removed");
  EXPECT_DEATH(add({kUe.index, 8}, kSession, 1, kDlTeid + 1), "was not removed");
  EXPECT_DEATH(add(kUe, 6, 1, kDlTeid), "is in use");
  EXPECT_DEATH(add(kUe, 6, 1, 0), "TEID 0");
  EXPECT_DEATH(add(kNoUe, 6, 1, kDlTeid + 1), "kMaxUe");
}

}  // namespace
}  // namespace gstack::ran

int main(int argc, char** argv) {
  constexpr const char* kInside = "GSTACK_GTPU_TEST_INSIDE";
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
  gstack::ran::test::set_up_network();
  testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
