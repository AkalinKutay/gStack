#include "ran/pdcp/pdu.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

namespace gstack::ran::pdcp {
namespace {

using Header = std::vector<uint8_t>;

Header header(const SnFormat& sn, uint8_t first, uint32_t count) {
  Header bytes(sn.header_bytes(), 0xFF);
  sn.write_header(bytes, first, count);
  return bytes;
}

// TS 38.323 V17.5.0 figures 6.2.2.1-1, 6.2.2.2-1 and 6.2.2.3-1, by hand
TEST(PdcpPdu, HeadersHaveTheirBitsWhereTheFiguresHaveThem) {
  EXPECT_EQ(header(SnFormat(12), 0, 0xABC), (Header{0x0A, 0xBC}));
  EXPECT_EQ(header(SnFormat(12), kDataPdu, 0xABC), (Header{0x8A, 0xBC}));
  EXPECT_EQ(header(SnFormat(18), kDataPdu, 0x2ABCD), (Header{0x82, 0xAB, 0xCD}));
  // Only the SN part of COUNT is sent.
  EXPECT_EQ(header(SnFormat(12), kDataPdu, 0x12345001), (Header{0x80, 0x01}));
  EXPECT_EQ(header(SnFormat(18), kDataPdu, 0xFFFC0002), (Header{0x80, 0x00, 0x02}));
}

TEST(PdcpPdu, ReservedBitsAreIgnored) {
  EXPECT_EQ(SnFormat(12).read_sn(Header{0xFA, 0xBC}), 0xABCU);
  EXPECT_EQ(SnFormat(18).read_sn(Header{0xFE, 0xAB, 0xCD}), 0x2ABCDU);
}

// The three cases of 5.2.2.1 together say: the COUNT with this SN that lies less than Window_Size
// before RX_DELIV, or less than Window_Size after it. Checked here by search.
void expect_count_nearest_to(uint32_t rx_deliv, uint8_t bits, uint32_t step) {
  const SnFormat sn(bits);
  const int64_t window = int64_t{1} << (bits - 1);
  ASSERT_EQ(sn.window(), window);
  for (int64_t count = int64_t{rx_deliv} - window; count < int64_t{rx_deliv} + window;
       count += step) {
    const auto received = static_cast<uint32_t>(count & ((int64_t{1} << bits) - 1));
    const std::optional<uint32_t> expected =
        count < 0 || count >= int64_t{UINT32_MAX}
            ? std::nullopt
            : std::optional<uint32_t>(static_cast<uint32_t>(count));
    ASSERT_EQ(sn.received_count(rx_deliv, received), expected)
        << "RX_DELIV " << rx_deliv << ", COUNT " << count;
  }
}

TEST(PdcpPdu, CountIsTheOneInTheWindow) {
  for (const uint32_t rx_deliv : {0U, 1U, 2047U, 2048U, 2049U, 4095U, 4096U, 4097U, 6143U, 6144U,
                                  1'000'003U, 0xFFFFF000U, 0xFFFFF7FFU, 0xFFFFF800U, 0xFFFFFFFEU}) {
    expect_count_nearest_to(rx_deliv, 12, 1);
  }
  for (const uint32_t rx_deliv : {0U, 1U, 131'071U, 131'072U, 131'073U, 262'143U, 262'144U,
                                  262'145U, 0xFFFDFFFFU, 0xFFFE0000U, 0xFFFFFFFEU}) {
    expect_count_nearest_to(rx_deliv, 18, 1);
  }
}

// Figure 6.2.3.1-1 and table 6.3.10-1: the first bit of the bitmap is FMC + 1.
TEST(PdcpPdu, StatusReport) {
  const Header pdu = {0x00, 0x01, 0x02, 0x03, 0x04, 0b1010'0000, 0b0000'0001};
  const std::optional<StatusReport> report = read_status_report(pdu);
  ASSERT_TRUE(report);
  EXPECT_EQ(report->fmc, 0x01020304U);
  EXPECT_EQ(report->end(), 0x01020304U + 17);
  EXPECT_TRUE(report->received(0));
  EXPECT_TRUE(report->received(0x01020303));
  std::vector<uint32_t> received;
  for (uint32_t i = 0; i < 17; ++i) {
    if (report->received(0x01020304 + i)) {
      received.push_back(i);
    }
  }
  EXPECT_EQ(received, (std::vector<uint32_t>{1, 3, 16}));

  Header written(kStatusReportHeader, 0xFF);
  write_status_report_header(written, 0x01020304);
  EXPECT_EQ(written, Header(pdu.begin(), pdu.begin() + 5));

  EXPECT_FALSE(read_status_report(Header{0x00, 1, 2, 3}));
  const std::optional<StatusReport> short_one =
      read_status_report(Header{0x00, 0xFF, 0xFF, 0xFF, 0xFF});
  ASSERT_TRUE(short_one);
  EXPECT_EQ(short_one->end(), uint64_t{1} << 32);
}

}  // namespace
}  // namespace gstack::ran::pdcp
