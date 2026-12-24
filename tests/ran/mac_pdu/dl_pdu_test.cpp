#include "ran/mac/pdu/dl_pdu.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <memory>
#include <random>
#include <vector>

#include "common/rt/guard.h"
#include "tests/ran/mac_pdu/reference.h"

// Clauses and tables without a document are of TS 38.321 V17.15.0.
namespace gstack::ran {
namespace {

using reference::bits;
using reference::Octets;

// A TB of exactly this size that still holds something from before.
struct Tb {
  explicit Tb(size_t n) : data(std::make_unique<uint8_t[]>(n)), size(n) {
    std::fill_n(data.get(), n, uint8_t{0xEE});
  }
  std::span<uint8_t> bytes() const { return {data.get(), size}; }
  Octets octets() const { return {data.get(), data.get() + size}; }
  std::unique_ptr<uint8_t[]> data;
  size_t size;
};

constexpr std::array<uint8_t, 6> kIdentity = {0x1E, 0x23, 0x45, 0x67, 0x89, 0xA6};

TEST(DlPdu, CesSdusAndPadding) {
  Tb tb(24);
  {
    const rt::RtScope real_time;
    DlPduWriter writer(tb.bytes());
    EXPECT_TRUE(writer.add_timing_advance(0, 31));
    EXPECT_TRUE(writer.add_contention_resolution(kIdentity));
    const std::span<uint8_t> space = writer.sdu_space();
    space[0] = 0x80;
    space[1] = 0x01;
    space[2] = 0x02;
    writer.commit_sdu(4, 3);
    constexpr std::array<uint8_t, 2> kCcch = {0x20, 0x40};
    EXPECT_TRUE(writer.add_sdu(kDlLcidCcch, kCcch));
    EXPECT_EQ(writer.bytes_used(), 18U);
    writer.finish();
  }
  // Figure 6.1.2-4: CEs, SDUs, padding; TAG ID 0 and T_A 31 (figure 6.1.3.4-1)
  EXPECT_EQ(tb.octets(), bits("00 111101 / 00 011111 /"
                              "00 111110 / 00011110 00100011 01000101 01100111 10001001 10100110 /"
                              "0 0 000100 / 00000011 / 10000000 00000001 00000010 /"
                              "0 0 000000 / 00000010 / 00100000 01000000 /"
                              "00 111111 / 00000000 00000000 00000000 00000000 00000000"));
}

TEST(DlPdu, TimingAdvanceFields) {
  Tb tb(2);
  DlPduWriter writer(tb.bytes());
  EXPECT_TRUE(writer.add_timing_advance(3, 1));
  writer.finish();  // nothing is left to fill
  EXPECT_EQ(tb.octets(), bits("00 111101 / 11 000001"));
}

TEST(DlPdu, FormatFieldFollowsTheSizeOfTheSdu) {
  // 6.2.1: F = 0 below 256 octets, also where the PDU had room for more.
  for (const size_t n : {1U, 2U, 254U, 255U, 256U, 257U, 13000U}) {
    Tb tb(14084);
    DlPduWriter writer(tb.bytes());
    Octets sdu(n);
    for (size_t i = 0; i < n; ++i) {
      sdu[i] = static_cast<uint8_t>(i * 31 + 7);
    }
    {
      const rt::RtScope real_time;
      const std::span<uint8_t> space = writer.sdu_space();
      EXPECT_EQ(space.size(), 14084U - 3);
      std::copy(sdu.begin(), sdu.end(), space.begin());
      writer.commit_sdu(32, n);
      writer.finish();
    }
    const reference::Pdu pdu = reference::split(tb.bytes(), reference::downlink());
    ASSERT_EQ(pdu.subs.size(), 1U);
    EXPECT_EQ(pdu.subs[0].lcid, 32);
    EXPECT_EQ(pdu.subs[0].long_format, n >= 256);
    EXPECT_EQ(pdu.subs[0].payload, sdu);
    EXPECT_EQ(pdu.end, "padding");
    EXPECT_EQ(pdu.end_offset, n + (n < 256 ? 2 : 3));
    EXPECT_EQ(writer.bytes_used(), pdu.end_offset);
  }
}

TEST(DlPdu, AnSduTakesAllTheRoomThereIs) {
  for (size_t size = 0; size <= 600; ++size) {
    Tb tb(size);
    DlPduWriter writer(tb.bytes());
    const size_t space = writer.sdu_space().size();
    // Two octets of subheader up to an SDU of 255, then three. With 258 octets neither an SDU of
    // 256 fits nor does one of 255 fill them.
    EXPECT_EQ(space, size < 3 ? 0 : size <= 257 ? size - 2 : size == 258 ? 255 : size - 3) << size;
    if (space == 0) {
      EXPECT_FALSE(writer.add_sdu(1, Octets{1}));
      writer.finish();
      continue;
    }
    const Octets too_long(space + 1);
    EXPECT_FALSE(writer.add_sdu(1, too_long));
    EXPECT_EQ(writer.bytes_used(), 0U);
    const Octets sdu(space, 0xC3);
    EXPECT_TRUE(writer.add_sdu(1, sdu));
    writer.finish();
    const reference::Pdu pdu = reference::split(tb.bytes(), reference::downlink());
    ASSERT_EQ(pdu.subs.size(), 1U) << size;
    EXPECT_EQ(pdu.subs[0].payload, sdu) << size;
    EXPECT_EQ(pdu.end, size == 258 ? "padding" : "end of PDU") << size;
  }
}

TEST(DlPdu, WithoutRoomNothingIsWritten) {
  Tb tb(8);
  DlPduWriter writer(tb.bytes());
  EXPECT_TRUE(writer.add_timing_advance(0, 0));
  EXPECT_FALSE(writer.add_contention_resolution(kIdentity));  // 7 octets, 6 are left
  EXPECT_EQ(writer.bytes_used(), 2U);
  EXPECT_TRUE(writer.add_sdu(2, Octets(4, 0x11)));
  EXPECT_EQ(writer.sdu_space().size(), 0U);
  EXPECT_FALSE(writer.add_sdu(2, Octets(1)));
  writer.finish();
  EXPECT_EQ(tb.octets(), bits("00 111101 / 00 000000 /"
                              "0 0 000010 / 00000100 / 00010001 00010001 00010001 00010001"));
  Tb one(1);
  DlPduWriter small(one.bytes());
  EXPECT_FALSE(small.add_timing_advance(0, 0));
  small.finish();
  EXPECT_EQ(one.octets(), bits("00 111111"));
}

TEST(DlPdu, AnEmptySduAddsNothing) {
  Tb tb(4);
  DlPduWriter writer(tb.bytes());
  writer.commit_sdu(1, 0);
  EXPECT_TRUE(writer.add_timing_advance(0, 1)) << "still before the first SDU";
  writer.finish();
  EXPECT_EQ(tb.octets(), bits("00 111101 / 00 000001 / 00 111111 / 00000000"));
}

TEST(DlPdu, RandomPdus) {
  std::mt19937 random(3);
  for (int round = 0; round < 2000 && !testing::Test::HasFailure(); ++round) {
    Tb tb(random() % 1200);
    DlPduWriter writer(tb.bytes());
    std::vector<reference::SubPdu> expected;
    if (random() % 2 == 0) {
      const auto t_a = static_cast<uint8_t>(random() % 64);
      if (writer.add_timing_advance(0, t_a)) {
        expected.push_back({61, writer.bytes_used() - 1, {t_a}, false});
      }
    }
    for (int i = 0; i < 6; ++i) {
      const std::span<uint8_t> space = writer.sdu_space();
      const size_t n = space.empty() ? 0 : random() % (space.size() + 1);
      Octets sdu(n);
      std::generate(sdu.begin(), sdu.end(), [&] { return static_cast<uint8_t>(random()); });
      const auto lcid = static_cast<Lcid>(random() % 33);
      std::copy(sdu.begin(), sdu.end(), space.begin());
      const rt::RtScope real_time;
      writer.commit_sdu(lcid, n);
      if (n != 0) {
        const rt::RtExemption test_code;
        expected.push_back({lcid, writer.bytes_used() - n, sdu, n >= 256});
      }
    }
    writer.finish();
    const reference::Pdu pdu = reference::split(tb.bytes(), reference::downlink());
    EXPECT_EQ(pdu.subs, expected);
    EXPECT_EQ(pdu.end, writer.bytes_used() == tb.size ? "end of PDU" : "padding");
    EXPECT_EQ(pdu.end_offset, writer.bytes_used());
    const Octets octets = tb.octets();
    for (size_t i = writer.bytes_used() + 1; i < octets.size(); ++i) {
      ASSERT_EQ(octets[i], 0) << "old content in the padding";
    }
  }
}

TEST(DlPduDeathTest, WrongUseAborts) {
  Tb tb(20);
  DlPduWriter writer(tb.bytes());
  EXPECT_DEATH((void)writer.add_timing_advance(4, 0), "tag < 4");
  EXPECT_DEATH((void)writer.add_timing_advance(0, 64), "t_a < 64");
  EXPECT_DEATH(writer.commit_sdu(33, 1), "kMaxChannelLcid");
  EXPECT_DEATH(writer.commit_sdu(1, 19), "space.size");
  writer.commit_sdu(1, 1);
  // 6.1.2: MAC CEs come before the SDUs in DL.
  EXPECT_DEATH((void)writer.add_timing_advance(0, 0), "has_sdu_");
  EXPECT_DEATH((void)writer.add_contention_resolution(kIdentity), "has_sdu_");
}

// --- Random access response ---------------------------------------------------------------------

constexpr RandomAccessResponse kFirst{.preamble = 33,
                                      .t_a = 677,
                                      .grant = {.freq_hopping = false,
                                                .freq_alloc = 102,
                                                .time_alloc = 1,
                                                .mcs = 0,
                                                .tpc = 3,
                                                .csi_request = false},
                                      .tc_rnti = 0x4601};
constexpr RandomAccessResponse kSecond{.preamble = 0,
                                       .t_a = 3846,
                                       .grant = {.freq_hopping = true,
                                                 .freq_alloc = 0x2AAB,
                                                 .time_alloc = 7,
                                                 .mcs = 9,
                                                 .tpc = 5,
                                                 .csi_request = true},
                                       .tc_rnti = 0xFFEF};

// Figures 6.1.5-1, 6.1.5-2 and 6.2.3-1; the UL grant from TS 38.213 V17.14.0 Table 8.2-1:
// hopping 1, frequency 14, time 4, MCS 4, TPC 3, CSI request 1
constexpr const char* kFirstBits =
    "0 001010100101  0 00000001100110 0001 0000 011 0  0100011000000001";
constexpr const char* kSecondBits =
    "0 111100000110  1 10101010101011 0111 1001 101 1  1111111111101111";

TEST(Rar, BackoffAndResponses) {
  Tb tb(20);
  const std::array<RandomAccessResponse, 2> responses = {kFirst, kSecond};
  {
    const rt::RtScope real_time;
    EXPECT_TRUE(write_rar_pdu(tb.bytes(), uint8_t{4}, responses));
  }
  Octets expected = bits("1 0 00 0100 / 1 1 100001");
  for (const Octets& part :
       {bits(kFirstBits), bits("0 1 000000"), bits(kSecondBits), Octets{0, 0, 0}}) {
    expected.insert(expected.end(), part.begin(), part.end());
  }
  EXPECT_EQ(tb.octets(), expected);
}

TEST(Rar, ResponsesOnly) {
  Tb tb(kRarBytes);
  EXPECT_TRUE(write_rar_pdu(tb.bytes(), std::nullopt, {&kFirst, 1}));
  Octets expected = bits("0 1 100001");
  const Octets body = bits(kFirstBits);
  expected.insert(expected.end(), body.begin(), body.end());
  EXPECT_EQ(tb.octets(), expected);
}

TEST(Rar, BackoffOnly) {
  Tb tb(3);
  EXPECT_TRUE(write_rar_pdu(tb.bytes(), uint8_t{13}, {}));
  EXPECT_EQ(tb.octets(), bits("0 0 00 1101 / 00000000 00000000"));
}

TEST(Rar, WithoutRoomNothingIsWritten) {
  Tb tb(kBackoffBytes + kRarBytes - 1);
  EXPECT_FALSE(write_rar_pdu(tb.bytes(), uint8_t{0}, {&kFirst, 1}));
  EXPECT_EQ(tb.octets(), Octets(tb.size, 0xEE));
  Tb none(0);
  EXPECT_FALSE(write_rar_pdu(none.bytes(), uint8_t{0}, {}));
}

TEST(RarDeathTest, ValuesThatDoNotFitTheirFieldAbort) {
  Tb tb(9);
  const auto write = [&](auto change) {
    RandomAccessResponse rar = kFirst;
    change(rar);
    (void)write_rar_pdu(tb.bytes(), std::nullopt, {&rar, 1});
  };
  EXPECT_DEATH(write([](auto& r) { r.preamble = 64; }), "preamble < 64");
  EXPECT_DEATH(write([](auto& r) { r.t_a = 4096; }), "t_a < 4096");
  EXPECT_DEATH(write([](auto& r) { r.grant.freq_alloc = 1U << 14; }), "freq_alloc < ");
  EXPECT_DEATH(write([](auto& r) { r.grant.time_alloc = 16; }), "time_alloc < 16");
  EXPECT_DEATH(write([](auto& r) { r.grant.mcs = 16; }), "mcs < 16");
  EXPECT_DEATH(write([](auto& r) { r.grant.tpc = 8; }), "tpc < 8");
  EXPECT_DEATH((void)write_rar_pdu(tb.bytes(), uint8_t{16}, {}), "backoff_index < 16");
  EXPECT_DEATH((void)write_rar_pdu(tb.bytes(), std::nullopt, {}), "responses.empty");
}

}  // namespace
}  // namespace gstack::ran
