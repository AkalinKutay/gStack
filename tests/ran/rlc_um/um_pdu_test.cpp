#include "ran/rlc/um_pdu.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <optional>
#include <vector>

// The octets are worked out by hand from the figures of TS 38.322 V17.4.0 6.2.2.3.
namespace gstack::ran::rlc {
namespace {

using Bytes = std::vector<uint8_t>;

struct Case {
  uint8_t sn_bits;
  UmdHeader header;
  Bytes octets;
};
const std::vector<Case> kCases = {
    // Figure 6.2.2.3-1: SI = 00, no SN
    {6, {.sn = 0, .first = true, .last = true, .so = 0, .size_bytes = 1}, {0x00}},
    {12, {.sn = 0, .first = true, .last = true, .so = 0, .size_bytes = 1}, {0x00}},
    // -2 and -3: SI = 01, no SO
    {6, {.sn = 0x2A, .first = true, .last = false, .so = 0, .size_bytes = 1}, {0x6A}},
    {12, {.sn = 0xABC, .first = true, .last = false, .so = 0, .size_bytes = 2}, {0x4A, 0xBC}},
    // -4 and -5: SI = 10 and 11
    {6, {.sn = 63, .first = false, .last = true, .so = 0x0102, .size_bytes = 3}, {0xBF, 1, 2}},
    {6,
     {.sn = 1, .first = false, .last = false, .so = 0xFFFE, .size_bytes = 3},
     {0xC1, 0xFF, 0xFE}},
    {12, {.sn = 4095, .first = false, .last = true, .so = 1, .size_bytes = 4}, {0x8F, 0xFF, 0, 1}},
    {12,
     {.sn = 256, .first = false, .last = false, .so = 9000, .size_bytes = 4},
     {0xC1, 0x00, 0x23, 0x28}},
};

TEST(UmdPdu, HeadersOfAllForms) {
  for (const Case& form : kCases) {
    SCOPED_TRACE(testing::PrintToString(form.octets));
    const UmdHeader& expected = form.header;
    EXPECT_EQ(umd_header_bytes(form.sn_bits, expected.first, expected.last), form.octets.size());
    Bytes out(form.octets.size());
    write_umd_header(out, form.sn_bits, expected);
    EXPECT_EQ(out, form.octets);

    EXPECT_FALSE(read_umd_header(form.octets, form.sn_bits)) << "no data behind the header";
    Bytes pdu = form.octets;
    pdu.push_back(0x55);
    const std::optional<UmdHeader> header = read_umd_header(pdu, form.sn_bits);
    ASSERT_TRUE(header);
    EXPECT_EQ(header->sn, expected.sn);
    EXPECT_EQ(header->first, expected.first);
    EXPECT_EQ(header->last, expected.last);
    EXPECT_EQ(header->so, expected.so);
    EXPECT_EQ(header->size_bytes, expected.size_bytes);
  }
}

TEST(UmdPdu, ReservedBitsAreIgnored) {  // 6.2.3.8
  EXPECT_TRUE(read_umd_header(Bytes{0x3F, 1}, 6));
  const auto header = read_umd_header(Bytes{0x7A, 0xBC, 1}, 12);
  ASSERT_TRUE(header);
  EXPECT_EQ(header->sn, 0xABCU);
}

TEST(UmdPdu, InvalidPdus) {
  EXPECT_FALSE(read_umd_header(Bytes{}, 6));
  EXPECT_FALSE(read_umd_header(Bytes{}, 12));
  EXPECT_FALSE(read_umd_header(Bytes{0x41}, 12)) << "cut within the SN";
  EXPECT_FALSE(read_umd_header(Bytes{0x81, 0}, 6)) << "cut within the SO";
  EXPECT_FALSE(read_umd_header(Bytes{0x80, 1, 0}, 12));
  EXPECT_FALSE(read_umd_header(Bytes{0x81, 0, 0, 7}, 6)) << "SO = 0 is a first segment";
  EXPECT_FALSE(read_umd_header(Bytes{0xC0, 1, 0, 0, 7}, 12));
  EXPECT_TRUE(read_umd_header(Bytes{0x81, 0xFF, 0xFE, 7}, 6)) << "the last byte an SO reaches";
  EXPECT_FALSE(read_umd_header(Bytes{0x81, 0xFF, 0xFE, 7, 8}, 6));
}

}  // namespace
}  // namespace gstack::ran::rlc
