// Expected octets are written down by hand from the figures of TS 29.281 V17.5.0 (clause and figure
// numbers below) and TS 38.415 V17.1.0 (figures 5.5.2.1-1 and 5.5.2.2-1).

#include "common/gtpu/gtpu.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <initializer_list>
#include <memory>
#include <random>
#include <span>
#include <vector>

#include "common/buffer/buffer_ptr.h"
#include "common/buffer/pool.h"
#include "common/rt/guard.h"
#include "common/types.h"

namespace gstack::gtpu {
namespace {

using Octets = std::vector<uint8_t>;

Octets octets(std::span<const uint8_t> in) { return {in.begin(), in.end()}; }

// Ends exactly where the vector's storage ends, so ASan sees every read behind the datagram.
Octets exact(Octets in) {
  in.shrink_to_fit();
  return in;
}

// Header with the length of what is really there.
Octets datagram(uint8_t flags, uint8_t type, std::initializer_list<uint8_t> body) {
  Octets out{flags,
             type,
             static_cast<uint8_t>(body.size() >> 8),
             static_cast<uint8_t>(body.size()),
             0x12,
             0x34,
             0x56,
             0x78};
  out.insert(out.end(), body);
  return exact(out);
}

void expect_error(const Octets& in, Errc code) {
  const Result<Message> result = parse(in);
  ASSERT_FALSE(result);
  EXPECT_EQ(result.error().code, code);
  EXPECT_TRUE(result.error().message.empty());
}

// --- G-PDU on N3

// Figure 5.1-1, octet 1: version 001, PT 1, spare 0, E 1, S 0, PN 0 = 0x34.
// Octets 9 to 12: sequence number 0, N-PDU number 0, next extension header 0x85.
// Figure 5.2.2.7-1: length 1 (4 octets), container, next extension header 0.
const Octets kDlGPdu{0x34, 0xFF, 0x00, 0x0B, 0x12, 0x34, 0x56, 0x78,  //
                     0x00, 0x00, 0x00, 0x85,                          //
                     0x01, 0x00, 0x09, 0x00,                          // PDU type 0; QFI 9
                     0x45, 0xAA, 0xBB};
const Octets kUlGPdu{0x34, 0xFF, 0x00, 0x0B, 0x12, 0x34, 0x56, 0x78,  //
                     0x00, 0x00, 0x00, 0x85,                          //
                     0x01, 0x10, 0x3F, 0x00,                          // PDU type 1; QFI 63
                     0x45, 0xAA, 0xBB};

TEST(GtpuGPdu, WritesTheHeaderOfBothDirections) {
  std::array<uint8_t, kGPduHeaderBytes> header{};
  header.fill(0xEE);
  write_g_pdu_header(header, 0x12345678, PduType::dl, 9, 3);
  EXPECT_EQ(octets(header), Octets(kDlGPdu.begin(), kDlGPdu.begin() + 16));
  header.fill(0xEE);
  write_g_pdu_header(header, 0x12345678, PduType::ul, 63, 3);
  EXPECT_EQ(octets(header), Octets(kUlGPdu.begin(), kUlGPdu.begin() + 16));
}

TEST(GtpuGPdu, LengthCountsEverythingBehindOctet8) {
  std::array<uint8_t, kGPduHeaderBytes> header{};
  write_g_pdu_header(header, 1, PduType::dl, 1, 1400);  // 1408 = 0x0580
  EXPECT_EQ(header[2], 0x05);
  EXPECT_EQ(header[3], 0x80);
  write_g_pdu_header(header, 1, PduType::dl, 1, kMaxTPduBytes);
  EXPECT_EQ(header[2], 0xFF);
  EXPECT_EQ(header[3], 0xFF);
}

TEST(GtpuGPdu, ReadsBothDirections) {
  const Result<Message> dl = parse(exact(kDlGPdu));
  ASSERT_TRUE(dl);
  EXPECT_EQ(dl.value().type, MessageType::g_pdu);
  EXPECT_EQ(dl.value().teid, 0x12345678U);
  EXPECT_EQ(dl.value().header_bytes, 16U);
  EXPECT_FALSE(dl.value().sequence);
  EXPECT_EQ(dl.value().unsupported_extension, 0);
  ASSERT_TRUE(dl.value().session);
  EXPECT_EQ(dl.value().session->type, PduType::dl);
  EXPECT_EQ(dl.value().session->qfi, 9);
  EXPECT_FALSE(dl.value().session->rqi);
  EXPECT_FALSE(dl.value().session->ppi);

  const Result<Message> ul = parse(exact(kUlGPdu));
  ASSERT_TRUE(ul);
  ASSERT_TRUE(ul.value().session);
  EXPECT_EQ(ul.value().session->type, PduType::ul);
  EXPECT_EQ(ul.value().session->qfi, 63);
}

TEST(GtpuGPdu, ReadsPagingPolicyAndReflectiveQos) {
  // PPP 1, RQI 1, QFI 5 = 0xC5; PPI 3 in bits 7 to 5 = 0x60; 3 octets of padding: 4n - 2 = 6.
  const Result<Message> result = parse(datagram(
      0x34, 0xFF, {0, 0, 0, 0x85, 0x02, 0x00, 0xC5, 0x60, 0x00, 0x00, 0x00, 0x00, 0x45, 0x01}));
  ASSERT_TRUE(result);
  ASSERT_TRUE(result.value().session);
  EXPECT_EQ(result.value().session->qfi, 5);
  EXPECT_TRUE(result.value().session->rqi);
  EXPECT_EQ(result.value().session->ppi, 3);
  EXPECT_EQ(result.value().header_bytes, 20U);
}

TEST(GtpuGPdu, IgnoresTheDlBitsInAnUlContainer) {
  // Octet 2: N3/N9 delay 0, New IE Flag 1 (the bit of the RQI), QFI 7; New IE Flags octet 0.
  const Result<Message> result = parse(
      datagram(0x34, 0xFF, {0, 0, 0, 0x85, 0x02, 0x10, 0x47, 0x00, 0x00, 0x00, 0x00, 0x00, 0x45}));
  ASSERT_TRUE(result);
  ASSERT_TRUE(result.value().session);
  EXPECT_EQ(result.value().session->qfi, 7);
  EXPECT_FALSE(result.value().session->rqi);
  EXPECT_FALSE(result.value().session->ppi);
}

// Container with the given two octets, zeros behind them, units * 4 octets in all.
Octets with_container(uint8_t first, uint8_t second, uint8_t units) {
  Octets out{0x34, 0xFF, 0x00, static_cast<uint8_t>(4 + units * 4), 0, 0, 0, 1, 0, 0, 0, 0x85};
  out.resize(12 + size_t{units} * 4);
  out[12] = units;
  out[13] = first;
  out[14] = second;
  return exact(out);
}

TEST(GtpuGPdu, ContainerHoldsTheFieldsItsFlagsAnnounce) {
  struct Case {
    uint8_t first, second;
    size_t octets;  // of the frame, without padding
  };
  // Figure 5.5.2.1-1: QMP 8, SNP 3, MSNP 4, PPP 1. Figure 5.5.2.2-1: QMP 3 * 8, DL delay 4,
  // UL delay 4, SNP 3, N3/N9 delay 4, New IE Flags 1.
  const Case cases[]{
      // DL; bit 0 of the first octet is spare.
      {0x00, 0x01, 2},
      {0x08, 0x01, 10},
      {0x04, 0x01, 5},
      {0x02, 0x01, 6},
      {0x01, 0x01, 2},
      {0x00, 0x81, 3},
      {0x08, 0x81, 11},
      {0x04, 0x81, 6},
      {0x02, 0x81, 7},
      {0x0E, 0x81, 18},
      // UL
      {0x10, 0x01, 2},
      {0x18, 0x01, 26},
      {0x14, 0x01, 6},
      {0x12, 0x01, 6},
      {0x11, 0x01, 5},
      {0x10, 0x81, 6},
      {0x10, 0x41, 3},
      {0x18, 0x41, 27},
      {0x14, 0x41, 7},
      {0x12, 0x41, 7},
      {0x11, 0x41, 6},
      {0x10, 0xC1, 7},
      {0x1F, 0xC1, 42},
  };
  for (const Case& c : cases) {
    SCOPED_TRACE(testing::Message() << int{c.first} << ' ' << int{c.second});
    const auto units = static_cast<uint8_t>((c.octets + 2 + 3) / 4);
    EXPECT_TRUE(parse(with_container(c.first, c.second, units)));
    // Room for later releases ("Future Extension", 5.5.1).
    EXPECT_TRUE(parse(with_container(c.first, c.second, static_cast<uint8_t>(units + 1))));
    if (units > 1) {
      expect_error(with_container(c.first, c.second, static_cast<uint8_t>(units - 1)),
                   Errc::parse_error);
    }
  }
}

TEST(GtpuGPdu, RefusesReservedPduTypes) {
  for (int type = 2; type < 16; ++type) {
    expect_error(with_container(static_cast<uint8_t>(type << 4), 0x01, 1), Errc::unsupported);
  }
}

TEST(GtpuGPdu, WithoutTPdu) {  // 5.2.2.7: allowed, e.g. for QoS monitoring
  const Octets in = datagram(0x34, 0xFF, {0, 0, 0, 0x85, 0x01, 0x00, 0x09, 0x00});
  const Result<Message> result = parse(in);
  ASSERT_TRUE(result);
  EXPECT_EQ(result.value().header_bytes, in.size());
}

TEST(GtpuGPdu, StaysInItsBuffer) {
  constexpr uint32_t kHeadroom = 128;
  AlignedVector<std::byte> memory(BufferPool::required_bytes(2304, 1));
  const auto pool = BufferPool::create("gtpu", 2304, 1, memory);
  ASSERT_TRUE(pool);
  pool.value()->bind_owner();
  BufferPtr packet = pool.value()->try_acquire();
  ASSERT_TRUE(packet);
  packet.set_window(kHeadroom, static_cast<uint32_t>(kDlGPdu.size()));
  std::copy(kDlGPdu.begin(), kDlGPdu.end(), packet.bytes().begin());
  const uint8_t* const start = packet.bytes().data();

  const Result<Message> result = parse(packet.bytes());
  ASSERT_TRUE(result);
  const uint32_t skip = result.value().header_bytes;
  packet.set_window(kHeadroom + skip, static_cast<uint32_t>(kDlGPdu.size()) - skip);
  EXPECT_EQ(packet.bytes().data(), start + 16);
  EXPECT_EQ(octets(packet.bytes()), (Octets{0x45, 0xAA, 0xBB}));
}

// --- General header

TEST(GtpuHeader, OptionalFieldsAreReadOnlyWithTheirFlag) {
  // No flag: the T-PDU starts at octet 9.
  Result<Message> result = parse(datagram(0x30, 0xFF, {0x45, 0x01}));
  ASSERT_TRUE(result);
  EXPECT_EQ(result.value().header_bytes, 8U);
  EXPECT_FALSE(result.value().sequence);
  EXPECT_FALSE(result.value().session);

  // PN only: the sequence number and the extension type have no meaning.
  result = parse(datagram(0x31, 0xFF, {0xBE, 0xEF, 0x07, 0x85, 0x45}));
  ASSERT_TRUE(result);
  EXPECT_EQ(result.value().header_bytes, 12U);
  EXPECT_FALSE(result.value().sequence);
  EXPECT_FALSE(result.value().session);

  // S only.
  result = parse(datagram(0x32, 0xFF, {0xBE, 0xEF, 0x07, 0x85, 0x45}));
  ASSERT_TRUE(result);
  EXPECT_EQ(result.value().header_bytes, 12U);
  EXPECT_EQ(result.value().sequence, 0xBEEF);
  EXPECT_FALSE(result.value().session);

  // E only, but no extension header follows.
  result = parse(datagram(0x34, 0xFF, {0xBE, 0xEF, 0x07, 0x00, 0x45}));
  ASSERT_TRUE(result);
  EXPECT_EQ(result.value().header_bytes, 12U);
  EXPECT_FALSE(result.value().sequence);
}

TEST(GtpuHeader, IgnoresTheSpareBit) {  // figure 5.1-1, note 0
  EXPECT_TRUE(parse(datagram(0x38, 0xFF, {0x45})));
}

TEST(GtpuHeader, RefusesOtherProtocols) {
  // Bits 8 to 6: version; bit 5: PT, 0 for GTP'.
  for (unsigned version_and_type = 0; version_and_type < 16; ++version_and_type) {
    SCOPED_TRACE(version_and_type);
    const Octets in = datagram(static_cast<uint8_t>(version_and_type << 4), 0xFF, {0x45});
    if (version_and_type == 0b0011) {
      EXPECT_TRUE(parse(in));
    } else {
      expect_error(in, Errc::unsupported);
    }
  }
}

TEST(GtpuHeader, LengthMustMatchTheDatagram) {
  for (const int difference : {-3, -1, 1, 256}) {
    Octets in = kDlGPdu;
    const int length = 11 + difference;
    in[2] = static_cast<uint8_t>(length >> 8);
    in[3] = static_cast<uint8_t>(length);
    expect_error(in, Errc::parse_error);
  }
}

TEST(GtpuHeader, UnknownMessageTypeIsReported) {
  const Result<Message> result = parse(datagram(0x30, 77, {}));
  ASSERT_TRUE(result);
  EXPECT_EQ(static_cast<int>(result.value().type), 77);
}

// The parser itself never reads behind the end: every prefix, once as it is and once with a length
// field that fits.
TEST(GtpuHeader, EveryTruncationIsSafe) {
  // S, E; UDP Port, Long PDCP PDU Number, container with every DL field; no T-PDU.
  Octets full{0x36, 0xFF, 0x00, 0x24, 0,    0,    0,    1,     //
              0x00, 0x01, 0x00, 0x40,                          //
              0x01, 0x08, 0x68, 0x03,                          //
              0x02, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x85,  //
              0x05, 0x0E, 0x81, 0x20, 0,    0,    0,    0,     //
              0,    0,    0,    0,    0,    0,    0,    0,     //
              0,    0,    0,    0x00};
  ASSERT_EQ(full.size(), 44U);
  EXPECT_TRUE(parse(full));
  for (size_t size = 0; size < full.size(); ++size) {
    SCOPED_TRACE(size);
    Octets in(full.begin(), full.begin() + static_cast<std::ptrdiff_t>(size));
    expect_error(exact(in), Errc::parse_error);
    if (size >= 8) {
      in[3] = static_cast<uint8_t>(size - 8);
      expect_error(exact(in), Errc::parse_error);
    }
  }
}

// --- Extension header chain

TEST(GtpuChain, SkipsWhatNeedNotBeUnderstood) {
  // Figure 5.2.1-2: bit 8 is 0. UDP Port (0x40), Long PDCP PDU Number (0x03), Service Class
  // Indicator (0x20), an unassigned type (0x7F); then the container.
  const Result<Message> result =
      parse(datagram(0x34, 0xFF, {0,    0,    0,    0x40,                          //
                                  0x01, 0x08, 0x68, 0x03,                          //
                                  0x02, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x20,  //
                                  0x01, 0x2A, 0x00, 0x7F,                          //
                                  0x01, 0xFF, 0xFF, 0x85,                          //
                                  0x01, 0x00, 0x09, 0x00,                          //
                                  0x45}));
  ASSERT_TRUE(result);
  EXPECT_EQ(result.value().header_bytes, 36U);
  ASSERT_TRUE(result.value().session);
  EXPECT_EQ(result.value().session->qfi, 9);
}

TEST(GtpuChain, FirstContainerCounts) {
  const Result<Message> result = parse(
      datagram(0x34, 0xFF, {0, 0, 0, 0x85, 0x01, 0x00, 0x09, 0x85, 0x01, 0x00, 0x0A, 0x00, 0x45}));
  ASSERT_TRUE(result);
  ASSERT_TRUE(result.value().session);
  EXPECT_EQ(result.value().session->qfi, 9);
  EXPECT_EQ(result.value().header_bytes, 20U);
}

TEST(GtpuChain, ReportsWhatMustBeUnderstood) {
  // Figure 5.2.1-3: RAN containers, the old Long PDCP PDU Number, PDCP PDU Number, control plane
  // types; unassigned types with bit 8 set.
  for (const uint8_t type : Octets{0x81, 0x82, 0x83, 0x84, 0xC0, 0xC1, 0xC2, 0x80, 0xFF}) {
    SCOPED_TRACE(int{type});
    // Behind the container, as 5.2.1 note 4 asks for.
    const auto in = [&](uint8_t flags, MessageType message) {
      return datagram(flags, static_cast<uint8_t>(message),
                      {0x00, 0x2A, 0, 0x85, 0x01, 0x00, 0x09, type, 0x01, 0, 0, 0x00});
    };
    // A G-PDU and a request get an answer; the answer to a request needs no sequence number.
    for (const MessageType message : {MessageType::g_pdu, MessageType::echo_request}) {
      const Result<Message> result = parse(in(0x36, message));
      ASSERT_TRUE(result);
      EXPECT_EQ(result.value().unsupported_extension, type);
      EXPECT_EQ(result.value().type, message);
      EXPECT_EQ(result.value().teid, 0x12345678U);
    }
    for (const MessageType message : {MessageType::echo_response, MessageType::error_indication,
                                      MessageType::supported_extension_headers_notification,
                                      MessageType::tunnel_status, MessageType::end_marker}) {
      expect_error(in(0x36, message), Errc::unsupported);
    }
  }
}

TEST(GtpuChain, RefusesBrokenHeaders) {
  // Length 0 would never leave the header.
  expect_error(datagram(0x34, 0xFF, {0, 0, 0, 0x85, 0x00, 0x00, 0x09, 0x85}), Errc::parse_error);
  expect_error(datagram(0x34, 0xFF, {0, 0, 0, 0x40, 0x00, 0x00, 0x09, 0x40}), Errc::parse_error);
  // Announced, but the datagram ends.
  expect_error(datagram(0x34, 0xFF, {0, 0, 0, 0x85}), Errc::parse_error);
  expect_error(datagram(0x34, 0xFF, {0, 0, 0, 0x40, 0x01, 0, 0, 0x40}), Errc::parse_error);
  // Longer than the datagram.
  expect_error(datagram(0x34, 0xFF, {0, 0, 0, 0x40, 0x02, 0, 0, 0x00}), Errc::parse_error);
  expect_error(datagram(0x34, 0xFF, {0, 0, 0, 0x40, 0xFF, 0, 0, 0x00}), Errc::parse_error);
  // The broken header is one that would otherwise be reported.
  expect_error(datagram(0x34, 0xFF, {0, 0, 0, 0xC0, 0x02, 0, 0, 0x00}), Errc::parse_error);
}

TEST(GtpuChain, LongestChainEnds) {
  Octets in(8 + 0xFFFC);  // the longest body that is a multiple of 4
  in[0] = 0x34;
  in[1] = 0xFF;
  in[2] = 0xFF;
  in[3] = 0xFC;
  in[11] = 0x40;
  for (size_t at = 12; at < in.size(); at += 4) {
    in[at] = 1;
    in[at + 3] = 0x40;
  }
  expect_error(in, Errc::parse_error);  // the last header announces one more
  in.back() = 0;
  const Result<Message> result = parse(in);
  ASSERT_TRUE(result);
  EXPECT_EQ(result.value().header_bytes, in.size());
}

// Random messages from a generator that places every bit itself.
TEST(GtpuChain, RandomMessages) {
  std::mt19937 rng(20261223);
  const auto below = [&](uint32_t n) { return static_cast<uint32_t>(rng() % n); };
  int with_session = 0;
  int reported = 0;
  for (int round = 0; round < 200'000; ++round) {
    Octets in(8);
    const bool e = below(4) != 0;
    const bool s = below(2) != 0;
    const bool pn = below(4) == 0;
    const uint32_t teid = static_cast<uint32_t>(rng());
    const auto sequence = static_cast<uint16_t>(rng());
    std::optional<uint8_t> qfi;
    std::optional<uint8_t> ppi;
    bool rqi = false;
    bool ul = false;
    uint8_t unsupported = 0;
    if (e || s || pn) {
      in.push_back(static_cast<uint8_t>(sequence >> 8));
      in.push_back(static_cast<uint8_t>(sequence));
      in.push_back(static_cast<uint8_t>(rng()));
      in.push_back(e ? uint8_t{0} : static_cast<uint8_t>(rng()));
    }
    for (uint32_t left = e ? below(5) : 0; left > 0; --left) {
      // Announced by the octet before.
      static constexpr uint8_t kTypes[]{0x85, 0x85, 0x85, 0x03, 0x20, 0x40, 0x7F, 0x81, 0xC0};
      const uint8_t type = kTypes[below(std::size(kTypes))];
      in.back() = type;
      const size_t units = 1 + below(12);
      const size_t start = in.size();
      in.push_back(static_cast<uint8_t>(units));
      for (size_t i = 0; i < units * 4 - 2; ++i) {
        in.push_back(static_cast<uint8_t>(rng()));
      }
      in.push_back(0);
      if (type == 0x85) {
        // Only the PPI is announced: it always fits if there are 6 octets.
        const bool is_ul = below(2) != 0;
        const bool has_ppi = !is_ul && units > 1 && below(2) != 0;
        const bool has_rqi = !is_ul && below(2) != 0;
        const auto q = static_cast<uint8_t>(below(64));
        in[start + 1] = is_ul ? 0x10 : 0x01;  // the DL frame has a spare bit
        in[start + 2] = static_cast<uint8_t>((has_ppi ? 0x80 : 0) | (has_rqi ? 0x40 : 0) | q);
        if (!qfi && unsupported == 0) {
          qfi = q;
          ul = is_ul;
          rqi = has_rqi;
          if (has_ppi) {
            ppi = static_cast<uint8_t>(in[start + 3] / 32);
          }
        }
      } else if (type >= 0x80 && unsupported == 0) {
        unsupported = type;
      }
    }
    const size_t header = in.size();
    for (uint32_t left = below(40); left > 0; --left) {
      in.push_back(static_cast<uint8_t>(rng()));
    }
    in[0] = static_cast<uint8_t>(0x30 | (below(2) << 3) | (e ? 4 : 0) | (s ? 2 : 0) | (pn ? 1 : 0));
    in[1] = 255;
    in[2] = static_cast<uint8_t>((in.size() - 8) / 256);
    in[3] = static_cast<uint8_t>((in.size() - 8) % 256);
    for (size_t i = 0; i < 4; ++i) {
      in[4 + i] = static_cast<uint8_t>(teid >> (24 - 8 * i));
    }

    const Result<Message> result = parse(exact(in));
    ASSERT_TRUE(result) << "round " << round;
    const Message& message = result.value();
    ASSERT_EQ(message.teid, teid);
    ASSERT_EQ(message.sequence, s ? std::optional(sequence) : std::nullopt);
    ASSERT_EQ(message.unsupported_extension, unsupported);
    if (unsupported != 0) {
      ++reported;
      continue;
    }
    ASSERT_EQ(message.header_bytes, header);
    ASSERT_EQ(message.session.has_value(), qfi.has_value());
    if (qfi) {
      ++with_session;
      ASSERT_EQ(message.session->qfi, *qfi);
      ASSERT_EQ(message.session->type, ul ? PduType::ul : PduType::dl);
      ASSERT_EQ(message.session->rqi, rqi);
      ASSERT_EQ(message.session->ppi, ppi);
    }
  }
  EXPECT_GT(with_session, 20'000);
  EXPECT_GT(reported, 20'000);
}

// --- Signalling messages

TEST(GtpuSignalling, WritesEchoMessages) {
  // S = 1: 0x32; TEID 0; sequence number, N-PDU number and next extension header follow (5.1).
  EXPECT_EQ(octets(make_echo_request(0xBEEF)),
            (Octets{0x32, 0x01, 0x00, 0x04, 0, 0, 0, 0, 0xBE, 0xEF, 0x00, 0x00}));
  // Figure 8.2-1: type 14, restart counter 0.
  EXPECT_EQ(octets(make_echo_response(0xBEEF)),
            (Octets{0x32, 0x02, 0x00, 0x06, 0, 0, 0, 0, 0xBE, 0xEF, 0x00, 0x00, 0x0E, 0x00}));
}

TEST(GtpuSignalling, WritesTheExtensionHeaderList) {
  // Figure 8.5-1: type 141, one octet of length.
  EXPECT_EQ(octets(make_supported_extension_headers_notification()),
            (Octets{0x32, 0x1F, 0x00, 0x07, 0, 0, 0, 0, 0, 0, 0, 0, 0x8D, 0x01, 0x85}));
}

TEST(GtpuSignalling, WritesTheEndMarker) {  // S = 0 (5.1)
  EXPECT_EQ(octets(make_end_marker(0x12345678)),
            (Octets{0x30, 0xFE, 0x00, 0x00, 0x12, 0x34, 0x56, 0x78}));
}

// Figures 8.3-1 and 8.4-1: type 16 and the TEID; type 133, two octets of length, the address.
const Octets kErrorIndicationV4{0x32, 0x1A, 0x00, 0x10, 0,    0,    0,   0,  //
                                0,    0,    0,    0,                         //
                                0x10, 0x12, 0x34, 0x56, 0x78,                //
                                0x85, 0x00, 0x04, 0x7F, 0x00, 0x00, 0x02};

TEST(GtpuSignalling, WritesTheErrorIndication) {
  const std::array<uint8_t, 4> v4{127, 0, 0, 2};
  EXPECT_EQ(octets(make_error_indication(0x12345678, v4)), kErrorIndicationV4);

  std::array<uint8_t, 16> v6{0x20, 0x01, 0x0D, 0xB8};
  v6[15] = 0x01;
  EXPECT_EQ(octets(make_error_indication(0x12345678, v6)),
            (Octets{0x32, 0x1A, 0x00, 0x1C, 0,    0,    0,    0,     //
                    0,    0,    0,    0,                             //
                    0x10, 0x12, 0x34, 0x56, 0x78,                    //
                    0x85, 0x00, 0x10, 0x20, 0x01, 0x0D, 0xB8, 0, 0,  //
                    0,    0,    0,    0,    0,    0,    0,    0, 0, 0x01}));
}

TEST(GtpuSignalling, ReadsTheErrorIndication) {
  const Octets in = exact(kErrorIndicationV4);
  const Result<Message> message = parse(in);
  ASSERT_TRUE(message);
  EXPECT_EQ(message.value().type, MessageType::error_indication);
  const Result<ErrorIndication> result =
      parse_error_indication(std::span(in).subspan(message.value().header_bytes));
  ASSERT_TRUE(result);
  EXPECT_EQ(result.value().teid, 0x12345678U);
  EXPECT_EQ(octets(result.value().peer), (Octets{127, 0, 0, 2}));
  EXPECT_EQ(result.value().peer.data(), in.data() + 20);
}

TEST(GtpuSignalling, ReadsAnErrorIndicationWithEverythingOptional) {
  // UDP Port extension header (figure 5.2.2.1-1); Recovery Time Stamp (type 231, figure 8.8-1) and
  // Private Extension (type 255, figure 8.6-1) behind the IPv6 address.
  Octets in{0x36, 0x1A, 0x00, 0x2D, 0,    0,    0,    0,           //
            0,    0,    0,    0x40,                                //
            0x01, 0x08, 0x68, 0x00,                                //
            0x10, 0x00, 0x00, 0x00, 0x2A,                          //
            0x85, 0x00, 0x10, 0x20, 0x01, 0x0D, 0xB8, 0, 0,        //
            0,    0,    0,    0,    0,    0,    0,    0, 0, 0x01,  //
            0xE7, 0x00, 0x04, 0xEC, 0xE0, 0x00, 0x00,              //
            0xFF, 0x00, 0x03, 0x28, 0xAF, 0x01};
  in = exact(in);
  const Result<Message> message = parse(in);
  ASSERT_TRUE(message);
  EXPECT_EQ(message.value().header_bytes, 16U);
  const Result<ErrorIndication> result =
      parse_error_indication(std::span(in).subspan(message.value().header_bytes));
  ASSERT_TRUE(result);
  EXPECT_EQ(result.value().teid, 0x2AU);
  EXPECT_EQ(result.value().peer.size(), 16U);
}

void expect_indication(const Octets& elements, bool valid) {
  const Octets in = exact(elements);
  const Result<ErrorIndication> result = parse_error_indication(in);
  ASSERT_EQ(static_cast<bool>(result), valid);
  if (valid) {
    EXPECT_EQ(result.value().teid, 0x2AU);
    EXPECT_EQ(octets(result.value().peer), (Octets{127, 0, 0, 2}));
  } else {
    EXPECT_EQ(result.error().code, Errc::parse_error);
  }
}

TEST(GtpuSignalling, ErrorIndicationFollowsTheElementRules) {  // TS 29.060 V17.4.0 11.1
  const Octets teid{0x10, 0, 0, 0, 0x2A};
  const Octets peer{0x85, 0, 4, 127, 0, 0, 2};
  const auto join = [](std::initializer_list<Octets> parts) {
    Octets out;
    for (const Octets& part : parts) {
      out.insert(out.end(), part.begin(), part.end());
    }
    return out;
  };
  expect_indication(join({teid, peer}), true);
  // Unexpected but known: skipped (11.1.11).
  expect_indication(join({{0x0E, 0x05}, teid, peer}), true);
  expect_indication(join({teid, peer, {0x8D, 0x02, 0x85, 0x40}, {0xE7, 0, 0}}), true);
  // Unknown TLV: skipped by its length (11.1.9).
  expect_indication(join({teid, {0x84, 0x00, 0x02, 1, 2}, peer, {0xEE, 0x00, 0x01, 9}}), true);
  // Repeated: the first one counts (11.1.12).
  expect_indication(join({teid, {0x10, 9, 9, 9, 9}, peer, {0x85, 0, 4, 9, 9, 9, 9}}), true);
  // Unknown TV: its length is unknown (11.1.9).
  expect_indication(join({{0x0F, 0x00}, teid, peer}), false);
  expect_indication(join({teid, {0x11, 0x00}, peer}), false);
  // Out of order (11.1.10).
  expect_indication(join({peer, teid}), false);
  // Missing (11.1.5).
  expect_indication(teid, false);
  expect_indication(peer, false);
  expect_indication({}, false);
  // Neither IPv4 nor IPv6 (8.4).
  for (const uint8_t length : Octets{0, 3, 5, 15, 17}) {
    Octets address{0x85, 0, length};
    address.resize(3 + size_t{length}, 1);
    expect_indication(join({teid, address}), false);
  }
  // Cut anywhere.
  const Octets whole = join({teid, peer, {0x8D, 0x01, 0x85}, {0xE7, 0, 4, 1, 2, 3, 4}});
  for (size_t size = 0; size < whole.size(); ++size) {
    SCOPED_TRACE(size);
    const bool ends_with_an_element = size == 12 || size == 15;
    expect_indication(Octets(whole.begin(), whole.begin() + static_cast<std::ptrdiff_t>(size)),
                      ends_with_an_element);
  }
}

// With rt_guard (dev, release, coverage) a heap access in the scope aborts the test.
TEST(GtpuRt, StaysOffTheHeap) {
  const std::array<uint8_t, 4> peer{127, 0, 0, 2};
  const Octets required = datagram(0x34, 0xFF, {0, 0, 0, 0xC0, 0x01, 0, 0, 0x00});
  const Octets reserved_type = datagram(0x34, 0xFF, {0, 0, 0, 0x85, 0x01, 0x20, 0x09, 0x00});
  std::array<uint8_t, kGPduHeaderBytes> header{};
  bool good = false;
  bool bad = false;
  size_t answers = 0;
  {
    const rt::RtScope scope;
    write_g_pdu_header(header, 1, PduType::ul, 9, 0);
    const auto indication = make_error_indication(7, peer);
    good = parse(header) && parse(kDlGPdu) && parse(required) && parse(indication) &&
           parse_error_indication(std::span<const uint8_t>(indication).subspan(12));
    bad = parse(std::span(header).first(9)) || parse(reserved_type) || parse_error_indication(peer);
    answers = make_echo_request(1).size() + make_echo_response(1).size() +
              make_supported_extension_headers_notification().size() + make_end_marker(1).size();
  }
  EXPECT_TRUE(good);
  EXPECT_FALSE(bad);
  EXPECT_EQ(answers, 49U);
}

}  // namespace
}  // namespace gstack::gtpu
