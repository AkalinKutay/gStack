#include "ran/rlc/am_pdu.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "common/rt/guard.h"

// All octets here are built by hand from the figures of TS 38.322 V17.4.0 6.2.2.4 and 6.2.2.5.
namespace gstack::ran::rlc {
namespace {

using Bytes = std::vector<uint8_t>;

std::optional<AmdHeader> read(const Bytes& pdu, uint8_t sn_bits) {
  const rt::RtScope scope;
  return read_amd_header(pdu, sn_bits);
}

Bytes write(uint8_t sn_bits, const AmdHeader& header) {
  Bytes out(amd_header_bytes(sn_bits, header.first));
  const rt::RtScope scope;
  write_amd_header(out, sn_bits, header);
  return out;
}

struct AmdExample {
  uint8_t sn_bits;
  Bytes header;
  AmdHeader fields;
};

const AmdExample kAmdExamples[] = {
    // D/C 1, P 1, SI 00, SN 1010 1011 1100
    {12, {0xCA, 0xBC}, {0xABC, true, true, true, 0, 2}},
    {12, {0x9A, 0xBC}, {0xABC, false, true, false, 0, 2}},
    {12, {0xAA, 0xBC, 0x01, 0x02}, {0xABC, false, false, true, 0x0102, 4}},
    {12, {0xFF, 0xFF, 0xFF, 0xF0}, {0xFFF, true, false, false, 0xFFF0, 4}},
    // SN 10 1010 1011 1100 1101 behind two R bits
    {18, {0x82, 0xAB, 0xCD}, {0x2ABCD, false, true, true, 0, 3}},
    {18, {0xD1, 0x00, 0x01}, {0x10001, true, true, false, 0, 3}},
    {18, {0xA2, 0xAB, 0xCD, 0x01, 0x02}, {0x2ABCD, false, false, true, 0x0102, 5}},
    {18, {0xF3, 0xFF, 0xFF, 0x00, 0x01}, {0x3FFFF, true, false, false, 1, 5}},
};

TEST(AmdPdu, HeadersOfAllForms) {
  for (const AmdExample& example : kAmdExamples) {
    const AmdHeader& fields = example.fields;
    EXPECT_EQ(write(example.sn_bits, fields), example.header);
    Bytes pdu = example.header;
    pdu.push_back(0x55);
    const auto header = read(pdu, example.sn_bits);
    ASSERT_TRUE(header);
    EXPECT_EQ(header->sn, fields.sn);
    EXPECT_EQ(header->poll, fields.poll);
    EXPECT_EQ(header->first, fields.first);
    EXPECT_EQ(header->last, fields.last);
    EXPECT_EQ(header->so, fields.so);
    EXPECT_EQ(header->size_bytes, fields.size_bytes);
    EXPECT_EQ(amd_header_bytes(example.sn_bits, fields.first), fields.size_bytes);
    // Any shorter one has no data.
    for (size_t size = 1; size < pdu.size(); ++size) {
      EXPECT_FALSE(read(Bytes(pdu.begin(), pdu.begin() + static_cast<std::ptrdiff_t>(size)),
                        example.sn_bits));
    }
  }
}

TEST(AmdPdu, ReservedBitsAreIgnored) {  // 6.2.3.8
  const auto header = read({0x8E, 0xAB, 0xCD, 0}, 18);
  ASSERT_TRUE(header);
  EXPECT_EQ(header->sn, 0x2ABCDU);
}

TEST(AmdPdu, InvalidOffsets) {
  EXPECT_FALSE(read({0xAA, 0xBC, 0, 0, 1}, 12)) << "a segment that is not the first one, at 0";
  EXPECT_TRUE(read({0xAA, 0xBC, 0xFF, 0xFE, 1}, 12));
  EXPECT_FALSE(read({0xAA, 0xBC, 0xFF, 0xFE, 1, 2}, 12)) << "SO cannot address the next byte";
}

struct StatusExample {
  uint8_t sn_bits;
  uint32_t ack_sn;
  std::vector<Nack> nacks;
  Bytes pdu;
};

const StatusExample kStatusExamples[] = {
    {12, 0xABC, {}, {0x0A, 0xBC, 0x00}},
    {12,
     0x123,
     {{0x045, 1, false, 0, 0xFFFF},
      {0x046, 1, true, 0x0010, 0x0020},
      {0x050, 7, false, 0, 0xFFFF},
      {0x060, 3, true, 1, 0xFFFF}},
     {0x01, 0x23, 0x80,                            // E1
      0x04, 0x58,                                  // NACK_SN, E1
      0x04, 0x6C, 0x00, 0x10, 0x00, 0x20,          // E1, E2
      0x05, 0x0A, 0x07,                            // E1, E3
      0x06, 0x06, 0x00, 0x01, 0xFF, 0xFF, 0x03}},  // E2, E3
    {18, 0x2ABCD, {}, {0x0A, 0xAF, 0x34}},
    {18,
     0x2ABCD,
     {{0x2ABCD, 1, false, 0, 0xFFFF},
      {0x00001, 1, true, 0x0102, 0x0304},
      {0x3FFFE, 255, false, 0, 0xFFFF},
      {0x3FFFF, 2, true, 0, 0}},
     {0x0A, 0xAF, 0x36,                                  // E1
      0xAA, 0xF3, 0x60,                                  // E1
      0x00, 0x00, 0x70, 0x01, 0x02, 0x03, 0x04,          // E1, E2
      0xFF, 0xFF, 0xA8, 0xFF,                            // E1, E3
      0xFF, 0xFF, 0xD8, 0x00, 0x00, 0x00, 0x00, 0x02}},  // E2, E3
};

TEST(StatusPdu, Written) {
  for (const StatusExample& example : kStatusExamples) {
    Bytes out(example.pdu.size(), 0xEE);
    size_t size = 0;
    {
      const rt::RtScope scope;
      StatusWriter writer(out, example.sn_bits);
      uint32_t bytes = StatusWriter::kHeaderBytes;
      for (const Nack& nack : example.nacks) {
        EXPECT_TRUE(writer.add(nack));
        bytes += StatusWriter::bytes(example.sn_bits, nack);
      }
      EXPECT_EQ(bytes, example.pdu.size());
      EXPECT_FALSE(writer.add({0, 1, false, 0, 0})) << "no room is left";
      size = writer.finish(example.ack_sn);
    }
    EXPECT_EQ(size, example.pdu.size());
    EXPECT_EQ(out, example.pdu);
  }
}

TEST(StatusPdu, Read) {
  for (const StatusExample& example : kStatusExamples) {
    StatusReader reader(example.pdu, example.sn_bits);
    ASSERT_TRUE(reader.ok());
    EXPECT_EQ(reader.ack_sn(), example.ack_sn);
    Nack nack{};
    for (const Nack& expected : example.nacks) {
      {
        const rt::RtScope scope;
        ASSERT_TRUE(reader.next(nack));
      }
      EXPECT_EQ(nack.sn, expected.sn);
      EXPECT_EQ(nack.range, expected.range);
      EXPECT_EQ(nack.partial, expected.partial);
      EXPECT_EQ(nack.so_start, expected.so_start);
      EXPECT_EQ(nack.so_end, expected.so_end);
    }
    EXPECT_FALSE(reader.next(nack));
    EXPECT_TRUE(reader.ok());
    // Cut off anywhere it is not valid.
    for (size_t size = 0; size < example.pdu.size(); ++size) {
      const Bytes cut(example.pdu.begin(), example.pdu.begin() + static_cast<std::ptrdiff_t>(size));
      StatusReader short_reader(cut, example.sn_bits);
      while (short_reader.next(nack)) {
      }
      EXPECT_FALSE(short_reader.ok()) << size;
    }
  }
}

TEST(StatusPdu, InvalidValues) {
  EXPECT_FALSE(StatusReader(Bytes{0x1A, 0xBC, 0x00}, 12).ok()) << "CPT 001";
  EXPECT_FALSE(StatusReader(Bytes{0x7A, 0xBC, 0x00}, 12).ok()) << "CPT 111";
  EXPECT_FALSE(StatusReader(Bytes{0x8A, 0xBC, 0x00}, 12).ok()) << "a data PDU";
  const Bytes no_range = {0x01, 0x23, 0x80, 0x05, 0x02, 0x00};
  StatusReader reader(no_range, 12);
  Nack nack{};
  EXPECT_FALSE(reader.next(nack)) << "a NACK range of 0";
  EXPECT_FALSE(reader.ok());
}

}  // namespace
}  // namespace gstack::ran::rlc
