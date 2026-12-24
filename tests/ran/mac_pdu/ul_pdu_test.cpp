#include "ran/mac/pdu/ul_pdu.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <initializer_list>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "common/rt/guard.h"
#include "ran/mac/tables/bsr.h"
#include "tests/common/rt_guard/require.h"
#include "tests/ran/mac_pdu/reference.h"

// Clauses and tables without a document are of TS 38.321 V17.15.0.
namespace gstack::ran {
namespace {

GSTACK_REQUIRE_RT_GUARD();

using reference::bits;
using reference::Octets;

Octets join(std::initializer_list<Octets> parts) {
  Octets out;
  for (const Octets& part : parts) {
    out.insert(out.end(), part.begin(), part.end());
  }
  return out;
}

// A block of exactly this size, so that ASan sees every read behind it.
struct Block {
  explicit Block(const Octets& octets)
      : data(std::make_unique<uint8_t[]>(octets.size())), size(octets.size()) {
    std::copy(octets.begin(), octets.end(), data.get());
  }
  std::span<const uint8_t> bytes() const { return {data.get(), size}; }
  std::unique_ptr<uint8_t[]> data;
  size_t size;
};

UlControl control_of(const Octets& octets) {
  const Block block(octets);
  const rt::RtScope real_time;
  return read_ul_control(block.bytes());
}

struct Reading {
  std::vector<UlSubPdu> subs;
  UlPduEnd end = UlPduEnd::Complete;
};
Reading read_all(const Octets& octets) {
  const Block block(octets);
  Reading reading;
  reading.subs.reserve(octets.size() + 1);
  const rt::RtScope real_time;
  UlPduReader reader(block.bytes());
  for (UlSubPdu sub{}; reader.next(sub);) {
    reading.subs.push_back(sub);
  }
  UlSubPdu sub{};
  EXPECT_FALSE(reader.next(sub)) << "the end is final";
  reading.end = reader.end();
  return reading;
}

UlPduEnd end_of(const std::string& name) {
  return name == "reserved"      ? UlPduEnd::ReservedLcid
         : name == "unsupported" ? UlPduEnd::UnsupportedLcid
         : name == "length"      ? UlPduEnd::BadLength
         : name == "too many"    ? UlPduEnd::TooManySubPdus
                                 : UlPduEnd::Complete;
}

void expect_like_reference(const Octets& pdu) {
  const Reading reading = read_all(pdu);
  const reference::Pdu expected = reference::split(pdu, reference::uplink());
  EXPECT_EQ(reading.end, end_of(expected.end));
  ASSERT_EQ(reading.subs.size(), expected.subs.size());
  for (size_t i = 0; i < expected.subs.size(); ++i) {
    EXPECT_EQ(reading.subs[i].lcid, expected.subs[i].lcid);
    EXPECT_EQ(reading.subs[i].offset, expected.subs[i].offset);
    EXPECT_EQ(reading.subs[i].len, expected.subs[i].payload.size());
  }
}

// --- Examples built by hand from the figures ----------------------------------------------------

TEST(UlPdu, Msg3WithCcch) {
  // Figure 6.1.2-3: R R LCID = 52, then 48 bits. It fills the grant of 7 octets (2.6).
  const Octets pdu = join({bits("00 110100"), {0x1E, 0x23, 0x45, 0x67, 0x89, 0xA6}});
  const UlControl control = control_of(pdu);
  ASSERT_TRUE(control.ccch);
  EXPECT_EQ(control.ccch->lcid, kUlLcidCcch);
  EXPECT_EQ(control.ccch->offset, 1U);
  EXPECT_EQ(control.ccch->len, 6U);
  EXPECT_FALSE(control.c_rnti);
  EXPECT_FALSE(control.bsr);
  EXPECT_FALSE(control.phr);
  EXPECT_EQ(control.end, UlPduEnd::Complete);
  expect_like_reference(pdu);
}

TEST(UlPdu, EveryKindOfCcch) {
  const struct {
    const char* subheader;
    Lcid lcid;
    uint32_t len;
  } kinds[] = {{"00 000000", kUlLcidCcch1, 8},
               {"00 100011", kUlLcidRedCapCcch, 6},
               {"00 100100", kUlLcidRedCapCcch1, 8},
               {"00 110100", kUlLcidCcch, 6}};
  for (const auto& kind : kinds) {
    const Octets pdu = join({bits(kind.subheader), Octets(kind.len, 0xA5), bits("00 111111"), {0}});
    const UlControl control = control_of(pdu);
    ASSERT_TRUE(control.ccch);
    EXPECT_EQ(control.ccch->lcid, kind.lcid);
    EXPECT_EQ(control.ccch->offset, 1U);
    EXPECT_EQ(control.ccch->len, kind.len);
    EXPECT_EQ(control.end, UlPduEnd::Complete);

    // One octet less than the fixed size.
    const UlControl cut = control_of(Octets(pdu.begin(), pdu.begin() + kind.len));
    EXPECT_FALSE(cut.ccch);
    EXPECT_EQ(cut.end, UlPduEnd::BadLength);
  }
}

TEST(UlPdu, Msg3WithCRnti) {
  // C-RNTI 0x4601, Short BSR for LCG 2 with index 5, one octet of padding subheader
  const Octets pdu = bits(
      "00 111010 / 01000110 00000001 /"
      "00 111101 / 010 00101 /"
      "00 111111");
  const UlControl control = control_of(pdu);
  EXPECT_EQ(control.c_rnti, Rnti{0x4601});
  ASSERT_TRUE(control.bsr);
  EXPECT_EQ(control.bsr->format, BsrReport::Format::Short);
  EXPECT_EQ(control.bsr->lcg_mask, 0b100);
  EXPECT_EQ(control.bsr->n_sizes, 1);
  EXPECT_EQ(control.bsr->sizes[0], 5);
  EXPECT_FALSE(control.ccch);
  EXPECT_EQ(control.end, UlPduEnd::Complete);
}

TEST(UlPdu, SdusCesAndPadding) {
  // Figure 6.1.2-5: SDU with 8-bit length, SDU with 16-bit length, PHR, Long BSR, padding
  const Octets pdu = join({bits("0 0 000100 / 00000011"),
                           {0xAA, 0xBB, 0xCC},  //
                           bits("0 1 000101 / 00000001 00000000"),
                           Octets(256, 0x5A),                                             //
                           bits("00 111001 / 1 0 101000 / 00 110100"),                    //
                           bits("0 0 111110 / 00000011 / 00010001 / 00000111 01000000"),  //
                           bits("00 111111"),
                           Octets(9, 0xFF)});
  const Reading reading = read_all(pdu);
  ASSERT_EQ(reading.subs.size(), 4U);
  EXPECT_EQ(reading.subs[0].lcid, 4);
  EXPECT_EQ(reading.subs[0].offset, 2U);
  EXPECT_EQ(reading.subs[0].len, 3U);
  EXPECT_EQ(reading.subs[1].lcid, 5);
  EXPECT_EQ(reading.subs[1].offset, 8U);
  EXPECT_EQ(reading.subs[1].len, 256U);
  EXPECT_EQ(reading.subs[2].lcid, kUlLcidSinglePhr);
  EXPECT_EQ(reading.subs[3].lcid, kUlLcidLongBsr);
  EXPECT_EQ(reading.end, UlPduEnd::Complete);

  const UlControl control = control_of(pdu);
  ASSERT_TRUE(control.phr);
  EXPECT_EQ(control.phr->ph_db, 7);         // POWER_HEADROOM_40: 7 <= PH < 8
  EXPECT_EQ(control.phr->p_cmax_dbm, 22);   // PCMAX_C_52: 22 <= P_CMAX < 23
  EXPECT_TRUE(control.phr->power_backoff);  // P
  ASSERT_TRUE(control.bsr);
  EXPECT_EQ(control.bsr->format, BsrReport::Format::Long);
  EXPECT_EQ(control.bsr->lcg_mask, 0b10001);
  EXPECT_EQ(control.bsr->n_sizes, 2);
  EXPECT_EQ(control.bsr->sizes[0], 7);
  EXPECT_EQ(control.bsr->sizes[1], 64);
  EXPECT_EQ(control.n_bad_ces, 0);
  expect_like_reference(pdu);
}

TEST(UlPdu, ReservedBitsAreIgnored) {
  // Both bits before the LCID of a CE and the R bits of the PHR (6.1.1)
  const Octets pdu = bits(
      "11 111010 / 01000110 00000001 /"
      "11 111001 / 0 1 000001 / 11 000001 /"
      "11 111111");
  const UlControl control = control_of(pdu);
  EXPECT_EQ(control.c_rnti, Rnti{0x4601});
  ASSERT_TRUE(control.phr);
  EXPECT_EQ(control.phr->ph_db, -32);
  EXPECT_EQ(control.phr->p_cmax_dbm, -29);
  EXPECT_FALSE(control.phr->power_backoff);
  EXPECT_EQ(control.end, UlPduEnd::Complete);

  // The one in front of a length as well.
  EXPECT_EQ(read_all(bits("1 0 000001 / 00000001 / 11111111")).subs.size(), 1U);
}

TEST(UlPdu, LongFormatOfAShortSduIsRead) {
  // The UE must send F = 0 below 256 octets (6.2.1); the length is clear nevertheless.
  const Octets pdu = join({bits("0 1 000001 / 00000000 00000010"), {1, 2}});
  const Reading reading = read_all(pdu);
  ASSERT_EQ(reading.subs.size(), 1U);
  EXPECT_EQ(reading.subs[0].offset, 3U);
  EXPECT_EQ(reading.subs[0].len, 2U);
}

TEST(UlPdu, EmptyPduAndEmptySdu) {
  EXPECT_EQ(read_all({}).subs.size(), 0U);
  EXPECT_EQ(read_all({}).end, UlPduEnd::Complete);
  const Reading reading = read_all(bits("0 0 000011 / 00000000 / 0 1 000011 / 00000000 00000000"));
  ASSERT_EQ(reading.subs.size(), 2U);
  EXPECT_EQ(reading.subs[0].len, 0U);
  EXPECT_EQ(reading.subs[0].offset, 2U);
  EXPECT_EQ(reading.subs[1].offset, 5U);
  EXPECT_EQ(reading.end, UlPduEnd::Complete);
}

// --- Errors (5.13, ran-protocols.md 2.7) --------------------------------------------------------

TEST(UlPdu, EveryLcidAfterAGoodSubPdu) {
  for (int lcid = 0; lcid < 64; ++lcid) {
    // An SDU, the subPDU under test with lots of data behind it, a C-RNTI CE that must not be found
    // where the rest is lost.
    Octets pdu = join({bits("0 0 000001 / 00000001"), {0x77}});
    pdu.push_back(static_cast<uint8_t>(lcid));
    pdu.push_back(1);  // length, or first octet of a CE
    pdu.insert(pdu.end(), 40, 0x3F);
    const Reading reading = read_all(pdu);
    ASSERT_GE(reading.subs.size(), 1U);
    EXPECT_EQ(reading.subs[0].lcid, 1);
    const bool reserved = (lcid >= 37 && lcid <= 42) || lcid == 47;
    const bool unsupported = lcid == 33 || lcid == 34 || (lcid >= 43 && lcid <= 46) ||
                             (lcid >= 48 && lcid <= 51) || (lcid >= 53 && lcid <= 56);
    EXPECT_EQ(reading.end, reserved      ? UlPduEnd::ReservedLcid
                           : unsupported ? UlPduEnd::UnsupportedLcid
                                         : UlPduEnd::Complete)
        << lcid;
    EXPECT_EQ(reading.subs.size(), reserved || unsupported || lcid == 63 ? 1U : 2U) << lcid;
    expect_like_reference(pdu);
  }
}

TEST(UlPdu, LengthBeyondThePdu) {
  const struct {
    const char* what;
    Octets pdu;
  } cases[] = {
      {"no length", bits("0 0 000001")},
      {"half a length", bits("0 1 000001 / 00000000")},
      {"no 16-bit length", bits("0 1 000001")},
      {"one octet short", bits("0 0 000001 / 00000010 / 11111111")},
      {"largest length", bits("0 1 000001 / 11111111 11111111 / 11111111")},
      {"C-RNTI cut", bits("00 111010 / 01000110")},
      {"C-RNTI without content", bits("00 111010")},
      {"PHR cut", bits("00 111001 / 00000000")},
      {"Short BSR cut", bits("00 111101")},
      {"Long BSR cut", bits("0 0 111110 / 00000011 / 00000011 / 00000001")},
  };
  for (const auto& test : cases) {
    // Alone and behind a good C-RNTI CE, which stays valid.
    EXPECT_EQ(read_all(test.pdu).subs.size(), 0U) << test.what;
    EXPECT_EQ(read_all(test.pdu).end, UlPduEnd::BadLength) << test.what;
    const UlControl control = control_of(join({bits("00 111010 / 11110000 00000001"), test.pdu}));
    EXPECT_EQ(control.c_rnti, Rnti{0xF001}) << test.what;
    EXPECT_EQ(control.end, UlPduEnd::BadLength) << test.what;
    EXPECT_FALSE(control.bsr) << test.what;
    EXPECT_FALSE(control.phr) << test.what;
  }
}

TEST(UlPdu, NothingIsReadBehindPadding) {
  const Octets pdu = join({bits("00 111111"), bits("00 111010 / 01000110 00000001")});
  const UlControl control = control_of(pdu);
  EXPECT_FALSE(control.c_rnti);
  EXPECT_EQ(control.end, UlPduEnd::Complete);
}

TEST(UlPdu, TheLastOfTwoEqualCesCounts) {
  const UlControl control =
      control_of(bits("00 111010 / 01000110 00000001 / 00 111010 / 01000110 00000010"));
  EXPECT_EQ(control.c_rnti, Rnti{0x4602});
}

// --- Limit of the subPDUs (ran-protocols.md 2.7) -------------------------------------------------

Octets repeat(const Octets& sub_pdu, size_t n) {
  Octets out;
  for (; n > 0; --n) {
    out.insert(out.end(), sub_pdu.begin(), sub_pdu.end());
  }
  return out;
}

TEST(UlPdu, LimitIsExact) {
  // 40 empty SDUs, 80 octets: 32 + 80 / 32 = 34 of them are read.
  const Octets flood = repeat(bits("0 0 000100 / 00000000"), 40);
  const Reading reading = read_all(flood);
  EXPECT_EQ(reading.subs.size(), 34U);
  EXPECT_EQ(reading.end, UlPduEnd::TooManySubPdus);
  expect_like_reference(flood);

  // Just as many as allowed: nothing is wrong, neither at the end of the PDU nor with padding.
  const Octets full = repeat(bits("0 0 000100 / 00000000"), 34);  // 68 octets, 34 subPDUs
  EXPECT_EQ(read_all(full).subs.size(), 34U);
  EXPECT_EQ(read_all(full).end, UlPduEnd::Complete);
  const Octets padded = join({full, bits("00 111111"), Octets(20, 0)});
  EXPECT_EQ(read_all(padded).subs.size(), 34U);
  EXPECT_EQ(read_all(padded).end, UlPduEnd::Complete);

  // An error behind the last allowed one keeps its name.
  EXPECT_EQ(read_all(join({full, bits("00 100101")})).end, UlPduEnd::ReservedLcid);
  EXPECT_EQ(read_all(join({full, bits("0 0 000100 / 00000001")})).end, UlPduEnd::BadLength);
  EXPECT_EQ(read_all(join({full, bits("0 0 000100 / 00000000")})).end, UlPduEnd::TooManySubPdus);
}

TEST(UlPdu, FloodsOfEveryKindEndAtTheLimit) {
  constexpr size_t kLargestTb = 14081;                               // 40 MHz, 256QAM (phy.md 1.5)
  const Octets kinds[] = {bits("0 0 000100 / 00000000"),             // empty SDU
                          bits("0 1 000100 / 00000000 00000000"),    // with a 16-bit length
                          bits("0 0 011111 / 00000001 / 10101010"),  // channel that is not there
                          bits("00 111101 / 000 00001"),             // Short BSR
                          bits("0 0 111110 / 00000000"),             // bad Long BSR
                          bits("00 111010 / 01000110 00000001")};    // C-RNTI
  for (const Octets& kind : kinds) {
    Octets flood = repeat(kind, kLargestTb / kind.size());
    flood.resize(kLargestTb, 0x3F);
    const Reading reading = read_all(flood);
    EXPECT_EQ(reading.subs.size(), 472U);  // 32 + 14081 / 32
    EXPECT_EQ(reading.end, UlPduEnd::TooManySubPdus);
    expect_like_reference(flood);
    EXPECT_EQ(control_of(flood).end, UlPduEnd::TooManySubPdus);
  }
  EXPECT_EQ(control_of(repeat(kinds[4], kLargestTb / 2)).n_bad_ces, 472);

  // Eight PUSCHs that share the slot (phy::kMaxPusch): 8 * 32 + 14081 / 32
  size_t total = 0;
  for (size_t i = 0; i < 8; ++i) {
    total += read_all(repeat(kinds[0], kLargestTb / 8 / 2)).subs.size();
  }
  EXPECT_LE(total, 696U);
}

TEST(UlPdu, BothReadingsStopAtTheSameSubPdu) {
  // The CEs of a PDU are its last subPDUs: here a C-RNTI CE as the last one allowed and one behind.
  const Octets sdus = repeat(bits("0 0 000100 / 00000000"), 33);
  const Octets c_rnti = bits("00 111010 / 01000110 00000001");
  const Octets later = bits("00 111010 / 01000110 00000010");
  const Octets pdu = join({sdus, c_rnti, later});  // 72 octets, limit 34
  EXPECT_EQ(read_all(pdu).subs.back().lcid, kUlLcidCRnti);
  const UlControl control = control_of(pdu);
  EXPECT_EQ(control.c_rnti, Rnti{0x4601});
  EXPECT_EQ(control.end, UlPduEnd::TooManySubPdus);
}

TEST(UlPdu, TrafficStaysBelowTheLimit) {
  // The smallest UDP packet, 28 octets, behind the headers of MAC, RLC, PDCP and SDAP:
  //   RLC AM and PDCP with SNs of 18 bits   2 + 3 + 3 + 1 = 9
  //   RLC UM, PDCP of 12 bits, no SDAP      2 + 1 + 2     = 5
  // In front of them a STATUS PDU of 3 octets for each of the 18 channels, behind them every CE.
  const Octets status = join({bits("0 0 000101 / 00000011"), Octets(3, 0)});
  const Octets ces = bits(
      "00 111001 / 00000000 00000000 / 0 0 111110 / 00000010 / 00000001 00000001 /"
      "00 111010 / 01000110 00000001");
  for (const uint8_t sdu_bytes : std::array<uint8_t, 2>{35, 31}) {
    const Octets packet = join({{4, sdu_bytes}, Octets(sdu_bytes, 0x5A)});
    for (const size_t tb : {128U, 1000U, 5122U, 14081U}) {
      Octets pdu = repeat(status, 18);
      const size_t n = (tb - pdu.size() - ces.size()) / packet.size();
      pdu = join({pdu, repeat(packet, n), ces});
      const Reading reading = read_all(pdu);
      EXPECT_EQ(reading.end, UlPduEnd::Complete) << tb;
      EXPECT_EQ(reading.subs.size(), 18 + n + 3) << tb;
      EXPECT_TRUE(control_of(pdu).c_rnti) << tb;
    }
  }
}

// --- Buffer status ------------------------------------------------------------------------------

constexpr std::array<uint8_t, kMaxLcg> kPriorities = {1, 3, 4, 6, 9, 0xFF, 0xFF, 0xFF};

BufferStatus status_of(const Octets& ce, const std::array<uint8_t, kMaxLcg>& lcg_priority) {
  const UlControl control = control_of(ce);
  EXPECT_TRUE(control.bsr);
  const rt::RtScope real_time;
  return buffer_status(control.bsr.value_or(BsrReport{}), lcg_priority);
}

TEST(Bsr, ShortFormats) {
  // LCG 3, index 20: at most 5446 octets
  const BufferStatus all = status_of(bits("00 111101 / 011 10100"), kPriorities);
  EXPECT_EQ(all.bytes, (std::array<uint32_t, 8>{0, 0, 0, 5446, 0, 0, 0, 0}));
  EXPECT_EQ(all.known, 0xFF) << "nothing else has data (5.4.5)";

  const BufferStatus one = status_of(bits("00 111011 / 011 10100"), kPriorities);
  EXPECT_EQ(one.bytes[3], 5446U);
  EXPECT_EQ(one.known, 0b1000) << "truncated: others have data as well";

  EXPECT_EQ(status_of(bits("00 111101 / 111 11111"), kPriorities).bytes[7], kInf32);
  EXPECT_EQ(status_of(bits("00 111101 / 000 00000"), kPriorities).bytes[0], 0U);
}

TEST(Bsr, LongFormat) {
  // Bits LCG7 ... LCG0; the sizes in ascending order of the LCG
  const BufferStatus status =
      status_of(bits("0 0 111110 / 00000100 / 10000101 / 11111110 00000001 11111101"), kPriorities);
  EXPECT_EQ(status.bytes, (std::array<uint32_t, 8>{kInf32, 0, 10, 0, 0, 0, 0, 81338368}));
  EXPECT_EQ(status.known, 0xFF);

  const BufferStatus none = status_of(bits("0 0 111110 / 00000001 / 00000000"), kPriorities);
  EXPECT_EQ(none.bytes, (std::array<uint32_t, 8>{}));
  EXPECT_EQ(none.known, 0xFF);

  Octets full = bits("0 0 111110 / 00001001 / 11111111");
  full.insert(full.end(), {1, 2, 3, 4, 5, 6, 7, 8});
  EXPECT_EQ(status_of(full, kPriorities).bytes,
            (std::array<uint32_t, 8>{10, 11, 12, 13, 14, 15, 16, 17}));
}

TEST(Bsr, LongTruncatedFormat) {
  // LCGs 0, 2, 4 have data, two sizes: they are of the LCGs with the highest priorities, 0 and 2.
  const Octets ce = bits("0 0 111100 / 00000011 / 00010101 / 00000001 00000010");
  const BufferStatus status = status_of(ce, kPriorities);
  EXPECT_EQ(status.known, 0b11101111);
  EXPECT_EQ(status.bytes, (std::array<uint32_t, 8>{10, 0, 11, 0, 0, 0, 0, 0}));

  // With LCG 4 first: still in ascending order of the LCG, now 0 and 4 or 2 and 4.
  const BufferStatus other = status_of(ce, {2, 3, 4, 6, 1, 0xFF, 0xFF, 0xFF});
  EXPECT_EQ(other.known, 0b11111011);
  EXPECT_EQ(other.bytes, (std::array<uint32_t, 8>{10, 0, 0, 0, 11, 0, 0, 0}));
  const BufferStatus third = status_of(ce, {5, 3, 4, 6, 1, 0xFF, 0xFF, 0xFF});
  EXPECT_EQ(third.known, 0b11111110);
  EXPECT_EQ(third.bytes, (std::array<uint32_t, 8>{0, 0, 10, 0, 11, 0, 0, 0}));

  // Equal priorities: increasing order of the LCG ID (5.4.5)
  const BufferStatus equal = status_of(ce, {7, 7, 7, 7, 7, 7, 7, 7});
  EXPECT_EQ(equal.known, 0b11101111);
  EXPECT_EQ(equal.bytes, (std::array<uint32_t, 8>{10, 0, 11, 0, 0, 0, 0, 0}));

  // No size at all (NOTE 3 of 6.1.3.1), and all of them
  const BufferStatus none = status_of(bits("0 0 111100 / 00000001 / 00010101"), kPriorities);
  EXPECT_EQ(none.known, 0b11101010);
  const BufferStatus all =
      status_of(bits("0 0 111100 / 00000011 / 10000001 / 00000001 00000010"), kPriorities);
  EXPECT_EQ(all.known, 0xFF);
  EXPECT_EQ(all.bytes, (std::array<uint32_t, 8>{10, 0, 0, 0, 0, 0, 0, 11}));
}

TEST(Bsr, BadReportsAreIgnored) {
  const char* const cases[] = {
      "0 0 111110 / 00000000",                                 // no bitmap
      "0 0 111100 / 00000000",                                 //
      "0 0 111110 / 00000010 / 00000011 / 00000001",           // one size too few
      "0 0 111110 / 00000011 / 00000001 / 00000001 00000001",  // one too many
      "0 0 111100 / 00000011 / 00000001 / 00000001 00000001",  //
      "0 0 111110 / 00000011 / 00000011 / 00000001 11111111",  // reserved index (2.8)
      "0 0 111100 / 00000010 / 00000011 / 11111111",           //
  };
  for (const char* const text : cases) {
    // What stands around the report is read.
    const UlControl control = control_of(
        join({bits("00 111101 / 001 00001"), bits(text), bits("00 111010 / 01000110 00000001")}));
    EXPECT_EQ(control.n_bad_ces, 1) << text;
    ASSERT_TRUE(control.bsr) << text;
    EXPECT_EQ(control.bsr->format, BsrReport::Format::Short) << text;
    EXPECT_EQ(control.c_rnti, Rnti{0x4601}) << text;
    EXPECT_EQ(control.end, UlPduEnd::Complete) << text;
  }
}

// --- Power headroom -----------------------------------------------------------------------------

// TS 38.133 V17.23.0 Tables 10.1.17.1.1-1 and 10.1.18.1-1
TEST(Phr, EveryValue) {
  const auto phr_of = [](int ph, int p_cmax) {
    const UlControl control =
        control_of({0x39, static_cast<uint8_t>(ph), static_cast<uint8_t>(p_cmax)});
    return control.phr.value_or(PowerHeadroom{});
  };
  EXPECT_LT(phr_of(0, 0).ph_db, -32);
  EXPECT_LT(phr_of(0, 0).p_cmax_dbm, -29);
  const struct {
    int index, db;
  } limits[] = {{1, -32}, {2, -31}, {3, -30}, {53, 20}, {54, 21}, {55, 22}, {56, 24},
                {57, 26}, {58, 28}, {59, 30}, {60, 32}, {61, 34}, {62, 36}, {63, 38}};
  for (const auto& limit : limits) {
    EXPECT_EQ(phr_of(limit.index, 0).ph_db, limit.db) << limit.index;
  }
  for (int i = 1; i < 64; ++i) {
    EXPECT_EQ(phr_of(i, 0).ph_db - phr_of(i - 1, 0).ph_db, i <= 55 ? 1 : 2) << i;
    EXPECT_EQ(phr_of(0, i).p_cmax_dbm - phr_of(0, i - 1).p_cmax_dbm, 1) << i;
  }
  EXPECT_EQ(phr_of(0, 1).p_cmax_dbm, -29);
  EXPECT_EQ(phr_of(0, 63).p_cmax_dbm, 33);
}

// --- Random PDUs against the second reading -----------------------------------------------------

Octets random_pdu(std::mt19937& random) {
  const auto below = [&](size_t n) {
    return std::uniform_int_distribution<size_t>(0, n - 1)(random);
  };
  Octets pdu;
  const reference::Direction uplink = reference::uplink();
  // Now and then more of them than the limit, then small ones.
  const bool flood = below(10) == 0;
  const size_t n = flood ? 30 + below(20) : below(12);
  for (size_t i = 0; i < n; ++i) {
    int lcid = static_cast<int>(below(64));
    if (below(8) != 0 && (lcid == 63 || uplink.reserved.contains(lcid))) {
      lcid = static_cast<int>(1 + below(32));
    }
    const auto fixed = uplink.fixed.find(lcid);
    size_t len = fixed != uplink.fixed.end() ? fixed->second
                 : flood                     ? below(3)
                 : below(3) == 0             ? 200 + below(120)
                                             : below(20);
    if (uplink.variable.contains(lcid)) {
      const bool long_format = len >= 256 || below(6) == 0;
      pdu.push_back(static_cast<uint8_t>(lcid | (long_format ? 0x40 : 0)));
      if (long_format) {
        pdu.push_back(static_cast<uint8_t>(len >> 8));
      }
      pdu.push_back(static_cast<uint8_t>(len));
    } else {
      pdu.push_back(static_cast<uint8_t>(lcid));
    }
    for (; len > 0; --len) {
      pdu.push_back(static_cast<uint8_t>(random()));
    }
  }
  return pdu;
}

TEST(UlPdu, RandomPdusAndTheirDamagedCopies) {
  std::mt19937 random(38321);
  for (int round = 0; round < 4000 && !testing::Test::HasFailure(); ++round) {
    Octets pdu = random_pdu(random);
    expect_like_reference(pdu);
    (void)control_of(pdu);
    if (pdu.empty()) {
      continue;
    }
    pdu.resize(random() % pdu.size());
    expect_like_reference(pdu);
    (void)control_of(pdu);
    for (int hit = 0; hit < 3 && !pdu.empty(); ++hit) {
      pdu[random() % pdu.size()] = static_cast<uint8_t>(random());
      expect_like_reference(pdu);
      (void)control_of(pdu);
    }
  }
}

}  // namespace
}  // namespace gstack::ran
