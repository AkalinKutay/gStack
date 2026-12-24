#include "tests/ims/client/rtp.h"

#include <arpa/inet.h>
#include <gtest/gtest.h>
#include <sys/socket.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "tests/ims/client/event_loop.h"
#include "tests/ims/client/sockets.h"

namespace gstack::ims_client {
namespace {

using std::chrono::milliseconds;
using std::chrono::nanoseconds;

constexpr uint32_t kClock_hz = 16000;
constexpr uint32_t kPacketUnits = 320;  // 20 ms

class Reception : public testing::Test {
 protected:
  // A packet with the given number arrives; its timestamp fits the number.
  void arrive(uint16_t sequence, nanoseconds time, uint32_t ssrc = 1, uint8_t payload_type = 96) {
    std::vector<uint8_t> packet;
    write_rtp_header({.payload_type = payload_type,
                      .sequence = sequence,
                      .timestamp = sequence * kPacketUnits,
                      .ssrc = ssrc},
                     packet);
    packet.resize(60);
    statistics_.on_packet(packet, kClock_hz, time);
  }

  MediaReport report(nanoseconds now) const {
    MediaReport out;
    statistics_.fill(out, now);
    return out;
  }

  // One of our own packets, sent at the time in its stamp.
  void arrive_stamped(uint16_t sequence, nanoseconds sent, nanoseconds time) {
    std::vector<uint8_t> packet;
    write_rtp_header({.payload_type = 96, .sequence = sequence}, packet);
    const auto payload = speech_payload(*find_codec("AMR-WB", 23850), sent);
    EXPECT_EQ(payload.size(), 61U);
    packet.insert(packet.end(), payload.begin(), payload.end());
    statistics_.on_packet(packet, kClock_hz, time);
  }

  RtpStatistics statistics_{milliseconds(0)};
};

TEST(Rtp, HeaderHasTheLayoutOfRfc3550) {
  std::vector<uint8_t> packet;
  write_rtp_header({.marker = true,
                    .payload_type = 97,
                    .sequence = 0x1234,
                    .timestamp = 0x01020304,
                    .ssrc = 0xAABBCCDD},
                   packet);
  EXPECT_EQ(packet,
            (std::vector<uint8_t>{0x80, 0xE1, 0x12, 0x34, 1, 2, 3, 4, 0xAA, 0xBB, 0xCC, 0xDD}));
}

TEST(Rtp, FindsThePayloadBehindContributorsAndExtension) {
  // V=2, X=1, CC=1; one CSRC; extension of one word; two payload bytes.
  const std::vector<uint8_t> packet{0x91, 0x60, 0, 1,    0,    0, 0, 2, 0, 0, 0, 3,    9,
                                    9,    9,    9, 0xBE, 0xDE, 0, 1, 8, 8, 8, 8, 0x55, 0x66};
  const auto parsed = parse_rtp(packet);
  ASSERT_TRUE(parsed);
  EXPECT_EQ(parsed->first.payload_type, 96);
  EXPECT_EQ(parsed->first.ssrc, 3U);
  EXPECT_EQ(std::vector<uint8_t>(parsed->second.begin(), parsed->second.end()),
            (std::vector<uint8_t>{0x55, 0x66}));
  EXPECT_FALSE(parse_rtp(std::span(packet).first(22)));
  EXPECT_FALSE(parse_rtp(std::span(packet).first(11)));
  EXPECT_FALSE(parse_rtp(std::vector<uint8_t>(12, 0)));  // version 0
}

TEST_F(Reception, CountsLossAcrossTheWrap) {
  arrive(65534, milliseconds(0));
  arrive(65535, milliseconds(20));
  arrive(1, milliseconds(60));  // 0 is missing
  EXPECT_EQ(report(milliseconds(60)).received, 3);
  EXPECT_EQ(report(milliseconds(60)).lost, 1);
  EXPECT_EQ(statistics_.take_report()->highest_sequence, 0x10001U);
}

// The number before the first one is -1 in the extended count.
TEST_F(Reception, ALatePacketFromBeforeTheWrapIsNoRepetition) {
  arrive(0, milliseconds(0));
  arrive(65535, milliseconds(1));
  arrive(1, milliseconds(20));
  MediaReport out = report(milliseconds(20));
  EXPECT_EQ(out.received, 3);
  EXPECT_EQ(out.duplicates, 0);
  EXPECT_EQ(out.reordered, 1);
  EXPECT_EQ(out.lost, 0);
  arrive(65535, milliseconds(21));
  out = report(milliseconds(21));
  EXPECT_EQ(out.duplicates, 1);
}

// Only what the two sides agreed on is speech.
TEST_F(Reception, CountsOtherPayloadTypesApart) {
  statistics_.accept(96, 97);
  arrive(1, milliseconds(0));
  arrive(2, milliseconds(20), 1, 97);  // telephone-event
  arrive(3, milliseconds(40), 1, 13);
  arrive(9, milliseconds(41), 2, 13);  // another source does not start over with it
  arrive(3, milliseconds(42));
  const MediaReport out = report(milliseconds(42));
  EXPECT_EQ(out.received, 3);
  EXPECT_EQ(out.wrong_type, 2);
  EXPECT_EQ(out.lost, 0);
  EXPECT_EQ(out.duplicates, 0);
}

// RFC 3550, 6.4.1 and A.3: the fraction covers the time since the last report, the count all of it.
TEST_F(Reception, ReportsTheLossOfEachInterval) {
  for (const uint16_t number : std::to_array<uint16_t>({100, 101, 103, 104}))
    arrive(number, milliseconds(number));
  std::optional<ReceptionReport> out = statistics_.take_report();
  ASSERT_TRUE(out);
  EXPECT_EQ(out->fraction_lost, 51);  // 1 of 5: 256 / 5 = 51.2
  EXPECT_EQ(out->lost, 1U);
  for (const uint16_t number : std::to_array<uint16_t>({106, 108}))
    arrive(number, milliseconds(number));
  out = statistics_.take_report();
  EXPECT_EQ(out->fraction_lost, 128);  // 2 of 4
  EXPECT_EQ(out->lost, 3U);
  arrive(102, milliseconds(109));  // late: more received than expected
  out = statistics_.take_report();
  EXPECT_EQ(out->fraction_lost, 0);
  EXPECT_EQ(out->lost, 2U);
  EXPECT_EQ(statistics_.take_report()->fraction_lost, 0);  // nothing expected
  arrive(5000, milliseconds(110), 2);                      // a new source has its own count
  arrive(5003, milliseconds(111), 2);
  out = statistics_.take_report();
  EXPECT_EQ(out->ssrc, 2U);
  EXPECT_EQ(out->fraction_lost, 128);
  EXPECT_EQ(out->lost, 2U);
}

TEST_F(Reception, ReportsNothingWithoutASource) { EXPECT_FALSE(statistics_.take_report()); }

TEST_F(Reception, TellsLatePacketsFromRepeatedOnes) {
  arrive(10, milliseconds(0));
  arrive(12, milliseconds(40));
  EXPECT_EQ(report(milliseconds(40)).lost, 1);
  arrive(11, milliseconds(41));
  arrive(12, milliseconds(42));
  arrive(9, milliseconds(43));  // older than the first one
  const MediaReport out = report(milliseconds(43));
  EXPECT_EQ(out.received, 4);
  EXPECT_EQ(out.lost, 0);
  EXPECT_EQ(out.reordered, 2);
  EXPECT_EQ(out.duplicates, 1);
  arrive(14, milliseconds(80));  // 9 to 14 without 13
  EXPECT_EQ(report(milliseconds(80)).lost, 1);
}

TEST_F(Reception, StartsOverWithANewSource) {
  arrive(10, milliseconds(0));
  arrive(12, milliseconds(40));
  arrive(40000, milliseconds(60), 2);
  arrive(40001, milliseconds(80), 2);
  const MediaReport out = report(milliseconds(80));
  EXPECT_EQ(out.received, 4);
  EXPECT_EQ(out.lost, 1);
}

// RFC 3550, 6.4.1: J = J + (|D| - J) / 16. One packet 8 ms late, i.e. |D| = 8 ms twice:
// 8/16 = 0.5, then 0.5 + (8 - 0.5)/16 = 0.96875 ms.
TEST_F(Reception, JitterFollowsTheFormula) {
  arrive(1, milliseconds(100));
  arrive(2, milliseconds(128));
  EXPECT_NEAR(report(milliseconds(128)).jitter_ms, 0.5, 1e-9);
  arrive(3, milliseconds(140));
  EXPECT_NEAR(report(milliseconds(140)).jitter_ms, 0.96875, 1e-9);
  EXPECT_EQ(statistics_.take_report()->jitter, 15U);  // 0.96875 ms at 16 kHz is 15.5
}

TEST_F(Reception, AgreedPausesAreNoGap) {
  arrive(1, milliseconds(0));
  arrive(2, milliseconds(35));
  statistics_.interrupt();
  arrive(3, milliseconds(5000));
  arrive(4, milliseconds(5020));
  const MediaReport out = report(milliseconds(5050));
  EXPECT_DOUBLE_EQ(out.max_gap_ms, 35);
  EXPECT_DOUBLE_EQ(out.silence_ms, 30);
}

TEST_F(Reception, MeasuresTheDelayOfOurOwnPackets) {
  arrive_stamped(1, milliseconds(100), milliseconds(103));
  arrive_stamped(2, milliseconds(120), milliseconds(129));
  const MediaReport out = report(milliseconds(129));
  EXPECT_EQ(out.delay_samples, 2);
  EXPECT_DOUBLE_EQ(out.delay_min_ms, 3);
  EXPECT_DOUBLE_EQ(out.delay_mean_ms, 6);
  EXPECT_DOUBLE_EQ(out.delay_max_ms, 9);
}

// A broken packet can carry any stamp; the sum of two such delays overflowed once.
TEST_F(Reception, IgnoresStampsThatAreNoDelay) {
  constexpr nanoseconds kNow = std::chrono::seconds(100);
  constexpr nanoseconds kOldest = std::chrono::seconds(40);  // 60 s before
  uint16_t sequence = 0;
  for (const nanoseconds sent :
       {nanoseconds::min(), nanoseconds::min() + kNow, nanoseconds::min() / 2, nanoseconds(-1),
        kOldest - nanoseconds(1), kNow + nanoseconds(1), nanoseconds::max()}) {
    arrive_stamped(++sequence, sent, kNow);
  }
  EXPECT_EQ(report(kNow).received, 7);
  EXPECT_EQ(report(kNow).delay_samples, 0);
  arrive_stamped(++sequence, kOldest, kNow);
  arrive_stamped(++sequence, kNow, kNow);
  const MediaReport out = report(kNow);
  EXPECT_EQ(out.delay_samples, 2);
  EXPECT_DOUBLE_EQ(out.delay_min_ms, 0);
  EXPECT_DOUBLE_EQ(out.delay_mean_ms, 30'000);
  EXPECT_DOUBLE_EQ(out.delay_max_ms, 60'000);
}

// RFC 4867, 4.3: CMR 15, F 0, FT, Q 1; TS 26.445, A.2.2.1.2: CMR octet, then the ToC of Table A.4.
TEST(Speech, PayloadStartsWithTheCodecsHeader) {
  const auto first_bits = [](std::string_view name, uint32_t bitrate) {
    const auto payload = speech_payload(*find_codec(name, bitrate), milliseconds(1));
    return payload[0] << 8 | payload[1];
  };
  const auto amr = [](int frame_type) { return 15 << 12 | frame_type << 7 | 1 << 6; };
  EXPECT_EQ(first_bits("AMR", 12200), amr(7));
  EXPECT_EQ(first_bits("AMR-WB", 12650), amr(2));
  EXPECT_EQ(first_bits("AMR-WB", 23850), amr(8));
  EXPECT_EQ(first_bits("EVS", 13200), 0xFF << 8 | 4);
  EXPECT_EQ(first_bits("EVS", 24400), 0xFF << 8 | 6);
}

// RFC 3550, 6.4.1, Figure 2: 10 Nov 1995 11:33:25.125 UTC is 0xb44db705.20000000.
TEST(Rtcp, NtpTimeOfTheExampleInRfc3550) {
  using Clock = std::chrono::system_clock;
  const auto day = std::chrono::sys_days(std::chrono::year(1995) / std::chrono::November / 10);
  const auto moment = day + std::chrono::hours(11) + std::chrono::minutes(33) + milliseconds(25125);
  EXPECT_EQ(ntp_time(Clock::time_point(moment).time_since_epoch()), 0xB44DB70520000000U);
}

// Written out from the figures in RFC 3550, 6.4.1, 6.4.2 and 6.5.
TEST(Rtcp, PacketsHaveTheLayoutOfRfc3550) {
  const ReceptionReport report{.ssrc = 0x11121314,
                               .fraction_lost = 0x80,
                               .lost = 0x010203,
                               .highest_sequence = 0x21222324,
                               .jitter = 0x31323334,
                               .last_sr = 0xB7052000,
                               .delay_since_sr = 0x00054000};
  const std::vector<uint8_t> block{0x11, 0x12, 0x13, 0x14, 0x80, 0x01, 0x02, 0x03,
                                   0x21, 0x22, 0x23, 0x24, 0x31, 0x32, 0x33, 0x34,
                                   0xB7, 0x05, 0x20, 0x00, 0x00, 0x05, 0x40, 0x00};
  // V=2 SC=1, PT 202, length 3; SSRC; CNAME, 5 octets, "a@b.c"; one zero octet ends the list.
  const std::vector<uint8_t> description{0x81, 202, 0,   3,   1,   2,   3,   4,
                                         1,    5,   'a', '@', 'b', '.', 'c', 0};
  const auto joined = [](std::vector<uint8_t> a, const std::vector<uint8_t>& b,
                         const std::vector<uint8_t>& c = {}) {
    a.insert(a.end(), b.begin(), b.end());
    a.insert(a.end(), c.begin(), c.end());
    return a;
  };
  constexpr uint32_t kSsrc = 0x01020304;
  // RR: length is the number of 32-bit words minus one.
  EXPECT_EQ(build_rtcp(kSsrc, {}, {}, "a@b.c"), joined({0x80, 201, 0, 1, 1, 2, 3, 4}, description));
  EXPECT_EQ(build_rtcp(kSsrc, {}, report, "a@b.c"),
            joined({0x81, 201, 0, 7, 1, 2, 3, 4}, block, description));
  const SenderInfo sender{.ntp_time = 0xB44DB70520000000,
                          .rtp_time = 0x41424344,
                          .packets = 0x51525354,
                          .octets = 0x61626364};
  const std::vector<uint8_t> info{0x01, 0x02, 0x03, 0x04, 0xB4, 0x4D, 0xB7, 0x05,
                                  0x20, 0x00, 0x00, 0x00, 0x41, 0x42, 0x43, 0x44,
                                  0x51, 0x52, 0x53, 0x54, 0x61, 0x62, 0x63, 0x64};
  EXPECT_EQ(build_rtcp(kSsrc, sender, {}, "a@b.c"), joined({0x80, 200, 0, 6}, info, description));
  const std::vector<uint8_t> full = build_rtcp(kSsrc, sender, report, "a@b.c");
  EXPECT_EQ(full, joined(joined({0x81, 200, 0, 12}, info), block, description));

  // Figure 2 again: lsr = 0xb705:2000 for the SR above.
  ASSERT_TRUE(parse_rtcp(full));
  EXPECT_EQ(parse_rtcp(full)->sr_time, 0xB7052000U);
  const auto rr = parse_rtcp(build_rtcp(kSsrc, {}, report, "a@b.c"));
  ASSERT_TRUE(rr);
  EXPECT_FALSE(rr->sr_time);
  EXPECT_FALSE(parse_rtcp(description));
  EXPECT_FALSE(parse_rtcp(std::span(full).first(7)));
  EXPECT_FALSE(parse_rtcp(std::vector<uint8_t>(28, 0)));  // version 0
}

// A session against a plain socket. Its timers are moved by hand, so the times are exact.
class SessionTest : public testing::Test {
 protected:
  struct Packet {
    RtpHeader header;
    size_t size = 0;
  };

  void SetUp() override {
    ASSERT_TRUE(loop_.open());
    Result<std::unique_ptr<Media>> opened = RtpSession::open(loop_, kLocal, 40000);
    ASSERT_TRUE(opened);
    session_ = std::move(opened).value();
    rtp_ = open_peer("127.0.0.1", peer_port_);
    rtcp_ = open_peer("127.0.0.1", peer_rtcp_port_);
  }

  static FileDescriptor open_peer(const std::string& address, uint16_t& port) {
    Result<FileDescriptor> fd = bound_socket(SOCK_DGRAM, {.address = address, .interface = {}}, 0);
    EXPECT_TRUE(fd);
    sockaddr_in bound{};
    socklen_t size = sizeof(bound);
    EXPECT_EQ(getsockname(fd.value().get(), reinterpret_cast<sockaddr*>(&bound), &size), 0);
    port = ntohs(bound.sin_port);
    return std::move(fd).value();
  }

  void start(bool send) {
    const ChosenCodec codec{find_codec("AMR-WB", 23850),
                            {.number = 96, .encoding = {}, .fmtp = {}}};
    session_->start({.address = "127.0.0.1",
                     .rtp_port = peer_port_,
                     .rtcp_port = peer_rtcp_port_,
                     .codec = codec,
                     .send = send});
  }

  void advance(milliseconds time) { loop_.timers().advance_to(loop_.timers().now() + time); }

  std::vector<Packet> packets() {
    std::vector<Packet> out;
    std::array<uint8_t, 2048> buffer{};
    ssize_t size = 0;
    while ((size = recv(rtp_.get(), buffer.data(), buffer.size(), 0)) > 0) {
      const auto parsed = parse_rtp(std::span(buffer).first(static_cast<size_t>(size)));
      EXPECT_TRUE(parsed);
      if (parsed) out.push_back({parsed->first, parsed->second.size()});
    }
    return out;
  }

  std::vector<uint8_t> rtcp() {
    std::vector<uint8_t> buffer(2048);
    const ssize_t size = recv(rtcp_.get(), buffer.data(), buffer.size(), 0);
    buffer.resize(size > 0 ? static_cast<size_t>(size) : 0);
    return buffer;
  }

  static uint32_t word(const std::vector<uint8_t>& packet, size_t index) {
    uint32_t value = 0;
    for (size_t i = 0; i < 4; ++i) value = value << 8 | packet.at(index * 4 + i);
    return value;
  }

  void send_to_session(const FileDescriptor& from, std::span<const uint8_t> packet,
                       uint16_t port_offset = 0) {
    const sockaddr_in to =
        socket_address("127.0.0.1", static_cast<uint16_t>(session_->port() + port_offset));
    EXPECT_EQ(sendto(from.get(), packet.data(), packet.size(), 0,
                     reinterpret_cast<const sockaddr*>(&to), sizeof(to)),
              static_cast<ssize_t>(packet.size()));
    loop_.run_once(milliseconds(0));
  }

  static inline const LocalAddress kLocal{.address = "127.0.0.1", .interface = {}};
  EventLoop loop_;
  std::unique_ptr<Media> session_;
  uint16_t peer_port_ = 0;
  uint16_t peer_rtcp_port_ = 0;
  FileDescriptor rtp_;
  FileDescriptor rtcp_;
};

// RFC 3550, 5.1: the timestamp grows by the samples of a packet, 20 ms of 16 kHz, and it follows
// the time during a pause, so that the receiver measures no jitter after a hold.
TEST_F(SessionTest, TheTimestampFollowsTheClock) {
  start(true);
  advance(milliseconds(90));
  const std::vector<Packet> before = packets();
  ASSERT_EQ(before.size(), 5U);  // 0, 20, 40, 60, 80 ms
  EXPECT_TRUE(before[0].header.marker);
  for (size_t i = 1; i < before.size(); ++i) {
    EXPECT_EQ(before[i].header.timestamp - before[i - 1].header.timestamp, kPacketUnits);
    EXPECT_FALSE(before[i].header.marker);
  }
  start(false);  // on hold after 90 ms
  advance(milliseconds(4910));
  EXPECT_TRUE(packets().empty());
  start(true);  // after 5 s
  advance(milliseconds(25));
  std::vector<Packet> after = packets();
  ASSERT_EQ(after.size(), 2U);
  EXPECT_TRUE(after[0].header.marker);
  EXPECT_EQ(after[0].header.timestamp - before[0].header.timestamp, 5000U * 16);
  EXPECT_EQ(after[0].header.sequence, static_cast<uint16_t>(before[4].header.sequence + 1));

  // A pause shorter than a packet changes nothing.
  start(false);
  start(true);
  advance(milliseconds(25));
  const std::vector<Packet> next = packets();
  ASSERT_EQ(next.size(), 1U);
  EXPECT_EQ(next[0].header.timestamp - after[1].header.timestamp, kPacketUnits);
}

// RFC 3550, 6.4.1: the two times of an SR name the same moment; without packets since the last
// report it is an RR.
TEST_F(SessionTest, ReportsAsASenderAndAsAReceiver) {
  start(true);
  advance(milliseconds(5000));
  const std::vector<Packet> sent = packets();
  const std::vector<uint8_t> first = rtcp();
  ASSERT_GE(first.size(), 28U);
  EXPECT_EQ(first[1], 200);
  EXPECT_EQ(word(first, 1), sent[0].header.ssrc);
  EXPECT_EQ(word(first, 4) - sent[0].header.timestamp, 5000U * 16);
  EXPECT_EQ(word(first, 5), 250U);       // packets until just before 5000 ms
  EXPECT_EQ(word(first, 6), 250U * 61);  // AMR-WB 23.85: 61 octets (RFC 4867, 4.3)
  advance(milliseconds(5000));
  packets();
  const std::vector<uint8_t> second = rtcp();
  EXPECT_EQ(word(second, 4) - word(first, 4), 5000U * 16);
  const auto ntp = [](const std::vector<uint8_t>& p) {
    return static_cast<double>(word(p, 2)) + static_cast<double>(word(p, 3)) / 4294967296.0;
  };
  EXPECT_NEAR(ntp(second) - ntp(first), 5.0, 0.001);

  start(false);
  advance(milliseconds(5000));
  EXPECT_EQ(rtcp().at(1), 200);  // one packet went out at 10 s
  advance(milliseconds(5000));
  EXPECT_EQ(rtcp().at(1), 201);
}

// The report names the last SR and the loss of the interval. Strangers count for nothing.
TEST_F(SessionTest, ReportsWhatItReceived) {
  start(false);
  uint16_t stranger_port = 0;
  const FileDescriptor stranger = open_peer("127.0.0.2", stranger_port);
  for (const uint16_t sequence : std::to_array<uint16_t>({10, 11, 13})) {
    std::vector<uint8_t> packet;
    write_rtp_header({.payload_type = 96, .sequence = sequence, .ssrc = 9}, packet);
    send_to_session(rtp_, packet);
    write_rtp_header({.payload_type = 96, .sequence = 500, .ssrc = 77}, packet);
    send_to_session(stranger, std::span(packet).subspan(12));
  }
  const SenderInfo info{.ntp_time = 0xB44DB70520000000, .rtp_time = 0, .packets = 0, .octets = 0};
  send_to_session(rtcp_, build_rtcp(9, info, {}, "x"), 1);
  send_to_session(rtcp_, std::vector<uint8_t>{1, 2, 3}, 1);
  const MediaReport report = session_->report();
  EXPECT_EQ(report.received, 3);
  EXPECT_EQ(report.rtcp_received, 1);
  advance(milliseconds(5000));
  const std::vector<uint8_t> packet = rtcp();
  ASSERT_GE(packet.size(), 32U);
  EXPECT_EQ(packet[0], 0x81);
  EXPECT_EQ(packet[1], 201);
  EXPECT_EQ(word(packet, 2), 9U);
  EXPECT_EQ(word(packet, 3), 64U << 24 | 1U);  // 1 of 4
  EXPECT_EQ(word(packet, 4), 13U);
  EXPECT_EQ(word(packet, 6), 0xB7052000U);
  EXPECT_LT(word(packet, 7), 65536U * 5);  // measured with the real clock
}

}  // namespace
}  // namespace gstack::ims_client
