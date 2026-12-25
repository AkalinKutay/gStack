// The place of header compression in PDCP (ran-protocols.md 4.6), with a toy compressor. librohc
// itself is tested in tests/ran/rohc.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <span>
#include <vector>

#include "tests/ran/pdcp/support.h"

namespace gstack::ran::test {
namespace {

// Replaces the header, eight octets of 0x60, by 0xC0 and the number of packets since reset(); the
// other end wants the numbers without a gap. Every tenth packet causes feedback.
class ToyCompressor final : public IHeaderCompressor {
 public:
  static constexpr size_t kHeader = 8;

  size_t compress(std::span<const uint8_t> ip, std::span<uint8_t> out) noexcept override {
    const rt::RtExemption exempt;
    calls.push_back('c');
    if (fails || out.size() < ip.size() - kHeader + 2) {
      return 0;
    }
    out[0] = 0xC0;
    out[1] = compressed_++;
    std::copy(ip.begin() + kHeader, ip.end(), out.begin() + 2);
    return ip.size() - kHeader + 2;
  }
  size_t decompress(std::span<const uint8_t> in, std::span<uint8_t> ip,
                    IFeedbackSink& sink) noexcept override {
    const rt::RtExemption exempt;
    calls.push_back('d');
    if (fails || in.size() < 2 || in[0] != 0xC0 || in[1] != decompressed_) {
      return 0;
    }
    ++decompressed_;
    if (decompressed_ % 10 == 0) {
      const uint8_t feedback[] = {0xF1, decompressed_};
      const rt::RtScope scope;
      sink.send_feedback(feedback);
    }
    std::fill_n(ip.begin(), kHeader, uint8_t{0x60});
    std::copy(in.begin() + 2, in.end(), ip.begin() + kHeader);
    return in.size() - 2 + kHeader;
  }
  void on_feedback(std::span<const uint8_t> feedback) noexcept override {
    const rt::RtExemption exempt;
    feedbacks.emplace_back(feedback.begin(), feedback.end());
  }
  void reset() noexcept override {
    const rt::RtExemption exempt;
    calls.push_back('r');
    compressed_ = decompressed_ = 0;
  }

  bool fails = false;
  std::vector<char> calls;
  std::vector<Bytes> feedbacks;

 private:
  uint8_t compressed_ = 0, decompressed_ = 0;
};

Bytes packet(uint32_t number, bool sdap = false) {
  Bytes bytes(sdap ? 1 : 0, 0x41);
  bytes.insert(bytes.end(), ToyCompressor::kHeader, 0x60);
  const Bytes data = bytes_of(number, 12);
  bytes.insert(bytes.end(), data.begin(), data.end());
  return bytes;
}

struct Pair {
  explicit Pair(bool sdap = false, const SecurityConfig& security = SecurityConfig{})
      : gnb(setup(PdcpSide::Gnb, sdap, security, gnb_rohc)),
        ue(setup(PdcpSide::Ue, sdap, security, ue_rohc)) {}
  static End::Setup setup(PdcpSide side, bool sdap, const SecurityConfig& security,
                          ToyCompressor& compressor) {
    End::Setup setup;
    setup.side = side;
    setup.config = um_config();
    setup.config.rohc_max_cid = 1;
    setup.config.rohc_rtp = true;
    setup.config.sdap_dl_header = setup.config.sdap_ul_header = sdap;
    setup.security = security;
    setup.compressor = &compressor;
    return setup;
  }

  ToyCompressor gnb_rohc, ue_rohc;
  End gnb, ue;
};

// Compressed after the SDAP header (TS 38.323 V17.5.0 5.7.4), before anything else.
TEST(PdcpRohc, OnlyThePacketIsCompressed) {
  Pair pair(true);
  pair.gnb.send(packet(7, true));
  EXPECT_EQ(pair.gnb.pump(), 2U + 1 + 2 + 12);
  const std::vector<Pdu> pdus = pair.gnb.take();
  Bytes expected = {0x80, 0x00, 0x41, 0xC0, 0x00};
  const Bytes data = bytes_of(7, 12);
  expected.insert(expected.end(), data.begin(), data.end());
  ASSERT_EQ(pdus.size(), 1U);
  EXPECT_EQ(pdus[0].bytes, expected);
  pair.ue.receive(expected);
  ASSERT_EQ(pair.ue.sink.sdus.size(), 1U);
  EXPECT_EQ(pair.ue.sink.sdus[0].sdu, packet(7, true));
  // An end marker of SDAP has no packet.
  pair.ue.receive(Bytes{0x80, 0x01, 0x07});
  ASSERT_EQ(pair.ue.sink.sdus.size(), 2U);
  EXPECT_EQ(pair.ue.sink.sdus[1].sdu, Bytes{0x07});
}

TEST(PdcpRohc, IntegrityAndCipherCoverTheCompressedPacket) {
  const SecurityConfig keys = security(NeaId::Nea2, NiaId::Nia2, true, 1);
  Pair pair(true, keys);
  for (uint32_t i = 0; i < 9; ++i) {
    pair.gnb.send(packet(i, true));
  }
  const std::vector<Pdu> pdus = pair.gnb.take_all();
  for (const size_t i : {1U, 0U, 2U, 5U, 4U, 3U, 8U, 7U, 6U}) {  // decompressed in order
    pair.ue.receive(pdus[i].bytes);
  }
  ASSERT_EQ(pair.ue.sink.sdus.size(), 9U);
  for (uint32_t i = 0; i < 9; ++i) {
    EXPECT_EQ(pair.ue.sink.sdus[i].sdu, packet(i, true));
  }
}

// TS 38.323 5.7.6 and figure 6.2.3.2-1: a Control PDU, neither ciphered nor numbered.
TEST(PdcpRohc, FeedbackTravelsInControlPdus) {
  Pair pair(false, security(NeaId::Nea2, NiaId::Nia2, true, 1));
  pair.ue.send(packet(100));
  pair.ue.pump();
  for (uint32_t i = 0; i < 10; ++i) {
    pair.gnb.send(packet(i));
  }
  for (const Pdu& pdu : pair.gnb.take_all()) {
    pair.ue.receive(pdu.bytes);
  }
  const std::vector<Pdu> pdus = pair.ue.take();
  ASSERT_EQ(pdus.size(), 2U);
  EXPECT_EQ(pdus[1].bytes, (Bytes{0x10, 0xF1, 10}));
  EXPECT_EQ(pdus[1].sn, 0U);  // that of the Data PDU before it
  pair.gnb.receive(pdus[1].bytes);
  EXPECT_EQ(pair.gnb_rohc.feedbacks, (std::vector<Bytes>{{0xF1, 10}}));
  pair.gnb.receive(Bytes{0x10});  // nothing in it
  EXPECT_EQ(pair.gnb_rohc.feedbacks.size(), 1U);
}

TEST(PdcpRohc, APacketThatCannotBeCompressedTakesNoCount) {
  Pair pair;
  pair.gnb.send(packet(0));
  pair.gnb_rohc.fails = true;
  EXPECT_EQ(pair.gnb.pump(), 0U);
  pair.gnb_rohc.fails = false;
  pair.gnb.send(packet(1));
  const std::vector<Pdu> pdus = pair.gnb.take_all();
  ASSERT_EQ(pdus.size(), 1U);
  EXPECT_EQ(pdus[0].sn, 0U);
}

TEST(PdcpRohc, APacketThatCannotBeDecompressedIsAGap) {
  Pair pair;
  for (uint32_t i = 0; i < 3; ++i) {
    pair.gnb.send(packet(i));
  }
  const std::vector<Pdu> pdus = pair.gnb.take_all();
  pair.ue.receive(pdus[0].bytes);
  pair.ue_rohc.fails = true;
  pair.ue.receive(pdus[1].bytes);
  pair.ue_rohc.fails = false;
  Bytes third = pdus[2].bytes;
  third.at(3) = 1;  // the toy counts what it has seen
  pair.ue.receive(third);
  ASSERT_EQ(pair.ue.sink.sdus.size(), 2U);
  EXPECT_EQ(pair.ue.sink.sdus[0].count, 0U);
  EXPECT_EQ(pair.ue.sink.sdus[1].count, 2U);
}

// ran-protocols.md 4.5: what waits is decompressed with the old context, then both ends start anew.
// The context is one object for both directions, so it is reset once and the sender waits for that.
TEST(PdcpRohc, AReestablishmentResetsTheContextOnce) {
  for (const bool tx_first : {true, false}) {
    Pair pair;
    for (uint32_t i = 0; i < 4; ++i) {
      pair.ue.send(packet(i));
    }
    std::vector<Pdu> pdus = pair.ue.take_all();
    pair.gnb.receive(pdus[0].bytes);
    Bytes late = pdus[2].bytes;
    late.at(3) = 1;  // the toy has seen one packet
    pair.gnb.receive(late);
    pair.gnb.send(packet(50));
    pair.gnb.reestablish(2, SecurityConfig{});
    if (tx_first) {
      pair.gnb.tx_barrier(2);
      EXPECT_EQ(pair.gnb.pump(), 0U);
      pair.gnb.rx_barrier(2);
    } else {
      pair.gnb.rx_barrier(2);
      EXPECT_EQ(pair.gnb.pump(), 0U);
      pair.gnb.tx_barrier(2);
    }
    ASSERT_EQ(pair.gnb.sink.sdus.size(), 2U);
    EXPECT_EQ(pair.gnb.sink.sdus[1].sdu, packet(2));
    EXPECT_NE(pair.gnb.pump(), 0U);
    EXPECT_EQ(pair.gnb_rohc.calls, (std::vector<char>{'d', 'd', 'r', 'c'}));
  }
}

// Feedback on an old context is of no use to the other end.
TEST(PdcpRohc, FeedbackDoesNotLeaveDuringAReestablishment) {
  Pair pair;
  for (uint32_t i = 0; i < 10; ++i) {
    pair.ue.send(packet(i));
  }
  const std::vector<Pdu> pdus = pair.ue.take_all();
  for (size_t i = 0; i < 9; ++i) {
    pair.gnb.receive(pdus[i].bytes);
  }
  pair.gnb.reestablish(2, SecurityConfig{});
  pair.gnb.receive(pdus[9].bytes);
  EXPECT_EQ(pair.gnb.sink.sdus.size(), 10U);
  EXPECT_TRUE(pair.gnb.take().empty());
}

// The sender is in the new epoch, but the receiver, which has seen no barrier yet, is not.
TEST(PdcpRohc, FeedbackWaitsForBothBarriers) {
  Pair pair;
  for (uint32_t i = 0; i < 10; ++i) {
    pair.ue.send(packet(i));
  }
  const std::vector<Pdu> pdus = pair.ue.take_all();
  for (size_t i = 0; i < 9; ++i) {
    pair.gnb.receive(pdus[i].bytes);
  }
  pair.gnb.reestablish(2, SecurityConfig{});
  pair.gnb.tx_barrier(2);
  pair.gnb.receive(pdus[9].bytes);
  EXPECT_EQ(pair.gnb.sink.sdus.size(), 10U);
  EXPECT_TRUE(pair.gnb.take().empty());
  EXPECT_EQ(pair.gnb.stale(), 0U);
}

TEST(PdcpRohc, WithoutABufferThePacketIsLost) {
  Pair pair;
  pair.gnb.send(packet(0));
  const std::vector<Pdu> pdus = pair.gnb.take_all();
  {
    const std::vector<BufferPtr> small = pair.ue.small.drain(), large = pair.ue.large.drain();
    pair.ue.receive(pdus[0].bytes);
  }
  EXPECT_TRUE(pair.ue.sink.sdus.empty());
}

TEST(PdcpRohcDeathTest, AmHasNoCompression) {
  ToyCompressor compressor;
  End::Setup setup;
  setup.compressor = &compressor;
  EXPECT_DEATH(End end(setup), "UM only");
}

}  // namespace
}  // namespace gstack::ran::test
