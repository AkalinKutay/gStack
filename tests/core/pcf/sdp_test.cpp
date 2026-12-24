// Lines of RFC 4566, 3556 (b=RS, b=RR), 3605 (a=rtcp), 3890 (b=TIAS, a=maxprate) and 5761
// (a=rtcp-mux); the expected values are written by hand.

#include "core/pcf/sdp.h"

#include <gtest/gtest.h>

#include <initializer_list>
#include <string>
#include <string_view>

#include "tests/core/pcf/support.h"

namespace gstack::core::pcf::test {
namespace {

const std::string kMedia = "m=audio 49152 RTP/AVP 96\r\n";

SdpMedia parsed(const std::string& text) {
  const Result<SdpMedia> media = parse_sdp_media(text);
  EXPECT_TRUE(media) << text << (media ? "" : media.error().message);
  return media ? media.value() : SdpMedia{};
}
// kMedia with `lines`; a line may come in parts.
SdpMedia parsed_with(std::initializer_list<std::string_view> lines) {
  std::string text = kMedia;
  for (const std::string_view line : lines) {
    text.append(line);
  }
  return parsed(text);
}
bool refused(const std::string& text) {
  const Result<SdpMedia> media = parse_sdp_media(text);
  return !media && media.error().code == Errc::parse_error;
}

TEST(PcfSdp, MeasuredCodecData) {
  const SdpMedia media = parsed(kSdpA);
  EXPECT_EQ(media.port, 49152);
  EXPECT_EQ(media.rtcp_port, 49153);
  EXPECT_FALSE(media.rtcp_mux);
  EXPECT_EQ(media.direction, std::nullopt);
  EXPECT_EQ(media.rate_bps, 42'000U);
  EXPECT_EQ(media.rs_bps, 600U);
  EXPECT_EQ(media.rr_bps, 2000U);
}

TEST(PcfSdp, OnlyTheMediaLineIsMandatory) {
  for (const std::string text : {"m=audio 49152 RTP/AVP 96", "m=audio 49152 RTP/AVP 96\n",
                                 "m=audio 49152/1 RTP/AVP 96 97\r\n\r\n"}) {
    const SdpMedia media = parsed(text);
    EXPECT_EQ(media.port, 49152);
    EXPECT_EQ(media.rate_bps, std::nullopt);
    EXPECT_EQ(media.rs_bps, std::nullopt);
    EXPECT_EQ(media.rr_bps, std::nullopt);
  }
  EXPECT_EQ(parsed("m=audio 0 RTP/AVP 96").port, 0);
  // Port 65535 has no next port for RTCP.
  EXPECT_EQ(parsed("m=audio 65535 RTP/AVP 96").rtcp_port, 0);
}

TEST(PcfSdp, MalformedMediaLine) {
  for (const std::string text : {"",
                                 "\r\n",
                                 "m=",
                                 "m=audio",
                                 "m=audio ",
                                 "m= 49152 RTP/AVP 96",
                                 "m=audio 49152",
                                 "m=audio 49152 ",
                                 "m=audio x RTP/AVP 96",
                                 "m=audio -1 RTP/AVP 96",
                                 "m=audio +1 RTP/AVP 96",
                                 "m=audio 65536 RTP/AVP 96",
                                 "m=audio 18446744073709600768 RTP/AVP 96",
                                 "m=audio 49152x RTP/AVP 96",
                                 "m=audio  49152 RTP/AVP 96",
                                 "m=audio 49152/2 RTP/AVP 96",
                                 "m=audio 49152/0 RTP/AVP 96",
                                 "m=audio 49152/ RTP/AVP 96",
                                 "b=AS:42\r\n",
                                 "b=AS:42\r\nm=audio 49152 RTP/AVP 96",
                                 " m=audio 49152 RTP/AVP 96",
                                 "v=0\r\nm=audio 49152 RTP/AVP 96"}) {
    EXPECT_TRUE(refused(text)) << text;
  }
  EXPECT_TRUE(refused(kMedia + "m=audio 49154 RTP/AVP 96\r\n"));
}

TEST(PcfSdp, UnknownLinesAreSkipped) {
  // TS 29.214 5.3.7 NOTE 2; bwtype and attribute names are case-significant (RFC 4566 5).
  const SdpMedia media = parsed(
      kMedia +
      "i=title\r\nc=IN IP4 10.46.0.10\r\nk=prompt\r\nb=CT:1\r\nb=X-AS:7\r\nb=as:7\r\nb=AS\r\nb=\r\n"
      "a=\r\na=ptime:20\r\na=Sendonly\r\na=sendonly:1\r\na=rtcp-mux-only\r\na=rtcp-fb:96 nack\r\n"
      "a=curr:qos local none\r\nnonsense\r\n=\r\n");
  EXPECT_EQ(media.rate_bps, std::nullopt);
  EXPECT_EQ(media.direction, std::nullopt);
  EXPECT_FALSE(media.rtcp_mux);
  EXPECT_EQ(media.rtcp_port, 49153);
}

TEST(PcfSdp, Directions) {
  EXPECT_EQ(parsed(kMedia + "a=sendrecv\r\n").direction, SdpDirection::sendrecv);
  EXPECT_EQ(parsed(kMedia + "a=sendonly\r\n").direction, SdpDirection::sendonly);
  EXPECT_EQ(parsed(kMedia + "a=recvonly\n").direction, SdpDirection::recvonly);
  EXPECT_EQ(parsed(kMedia + "a=inactive").direction, SdpDirection::inactive);
}

TEST(PcfSdp, RtcpAttributes) {
  // The two examples of RFC 3605 2.1 with an IPv4 address or none
  EXPECT_EQ(parsed("m=audio 49170 RTP/AVP 0\r\na=rtcp:53020\r\n").rtcp_port, 53020);
  EXPECT_EQ(parsed("m=audio 49170 RTP/AVP 0\r\na=rtcp:53020 IN IP4 126.16.64.4\r\n").rtcp_port,
            53020);
  EXPECT_EQ(parsed("m=audio 65535 RTP/AVP 0\r\na=rtcp:65534\r\n").rtcp_port, 65534);
  EXPECT_TRUE(parsed(kMedia + "a=rtcp-mux\r\n").rtcp_mux);
  // Malformed: as without the line
  for (const std::string line : {"a=rtcp:", "a=rtcp:0", "a=rtcp:65536", "a=rtcp:x", "a=rtcp:-1",
                                 "a=rtcp:53020x", "a=rtcp: 53020"}) {
    EXPECT_EQ(parsed(kMedia + line).rtcp_port, 49153) << line;
  }
}

TEST(PcfSdp, Bandwidth) {
  // b=AS in kbit/s, everything else in bit/s
  EXPECT_EQ(parsed(kMedia + "b=AS:30\r\n").rate_bps, 30'000U);
  EXPECT_EQ(parsed(kMedia + "b=AS:0\r\n").rate_bps, 0U);
  // RFC 3890 6.7, audio stream: 8480 + 10.0 * 8 * (20 + 8 + 12) = 11 680; b=AS:12 is ignored.
  EXPECT_EQ(parsed(kMedia + "b=AS:12\r\nb=TIAS:8480\r\na=maxprate:10.0\r\n").rate_bps, 11'680U);
  EXPECT_EQ(parsed(kMedia + "a=maxprate:10.0\r\nb=TIAS:8480\r\n").rate_bps, 11'680U);
  // One of the two alone gives no rate (ims.md 3.3).
  EXPECT_EQ(parsed(kMedia + "b=AS:12\r\nb=TIAS:8480\r\n").rate_bps, 12'000U);
  EXPECT_EQ(parsed(kMedia + "b=AS:12\r\na=maxprate:10.0\r\n").rate_bps, 12'000U);
  EXPECT_EQ(parsed(kMedia + "b=TIAS:8480\r\n").rate_bps, std::nullopt);
}

TEST(PcfSdp, FractionalPacketRateIsRoundedUp) {
  const auto rate = [](const std::string& maxprate) {
    return parsed(kMedia + "b=TIAS:1000\r\na=maxprate:" + maxprate + "\r\n").rate_bps;
  };
  EXPECT_EQ(rate("50"), 17'000U);          // 320 * 50 = 16 000
  EXPECT_EQ(rate("50.1"), 17'032U);        // 16 032, exactly
  EXPECT_EQ(rate("33.3334"), 11'667U);     // 10 666.688
  EXPECT_EQ(rate("0.000000001"), 1001U);   // 3.2e-7
  EXPECT_EQ(rate("0.0000000001"), 1001U);  // below the places that are kept
  EXPECT_EQ(rate("50.0000000000"), 17'000U);
  EXPECT_EQ(rate("0"), 1000U);
}

// A call must not fail for a b= or a= line: the line counts as absent.
TEST(PcfSdp, MalformedNumbersCountAsAbsent) {
  for (const char* value :
       {"", "x", "-1", "+42", " 42", "42.5", "0x2A", "1e4", "2000bps", "4294967296",
        "18446744073709551658", "99999999999999999999999999999999999999"}) {
    for (const char* name : {"b=AS:", "b=TIAS:", "b=RS:", "b=RR:"}) {
      const SdpMedia media = parsed_with({name, value, "\r\na=maxprate:50\r\n"});
      EXPECT_EQ(media.rate_bps, std::nullopt) << name << value;
      EXPECT_EQ(media.rs_bps, std::nullopt) << name << value;
      EXPECT_EQ(media.rr_bps, std::nullopt) << name << value;
    }
    // The other lines keep their meaning, also a correct one with the same name.
    const SdpMedia media = parsed_with({"b=AS:", value, "\r\nb=AS:42\r\nb=RS:600\r\n"});
    EXPECT_EQ(media.rate_bps, 42'000U) << value;
    EXPECT_EQ(media.rs_bps, 600U) << value;
  }
  // Without the packet rate b=AS counts.
  for (const char* value :
       {"", ".5", "50.", "50,0", "-50", "50.0.0", "nan", "4294967296", "50 x"}) {
    EXPECT_EQ(parsed_with({"b=AS:42\r\nb=TIAS:24400\r\na=maxprate:", value}).rate_bps, 42'000U)
        << value;
  }
}

TEST(PcfSdp, RatesStayBelow32Bits) {
  // TS 29.214 5.3.16: 2^32 - 1 = 4 294 967 295 bit/s
  EXPECT_EQ(parsed(kMedia + "b=AS:4294967").rate_bps, 4'294'967'000U);
  EXPECT_EQ(parsed(kMedia + "b=AS:4294968").rate_bps, std::nullopt);
  EXPECT_EQ(parsed(kMedia + "b=RS:4294967295").rs_bps, 4'294'967'295U);
  // 4 294 967 295 - 320 * 1
  EXPECT_EQ(parsed(kMedia + "b=TIAS:4294966975\r\na=maxprate:1").rate_bps, 4'294'967'295U);
  EXPECT_EQ(parsed(kMedia + "b=TIAS:4294966976\r\na=maxprate:1").rate_bps, std::nullopt);
  EXPECT_EQ(parsed(kMedia + "b=AS:42\r\nb=TIAS:1\r\na=maxprate:4294967295").rate_bps, 42'000U);
}

TEST(PcfSdp, ContradictionsCountAsAbsent) {
  EXPECT_EQ(parsed(kMedia + "b=AS:42\r\nb=AS:42\r\n").rate_bps, 42'000U);
  EXPECT_EQ(parsed(kMedia + "a=sendonly\r\na=sendonly\r\n").direction, SdpDirection::sendonly);
  EXPECT_EQ(parsed(kMedia + "b=AS:42\r\nb=AS:41").rate_bps, std::nullopt);
  EXPECT_EQ(parsed(kMedia + "b=AS:42\r\nb=AS:41\r\nb=AS:42").rate_bps, std::nullopt);
  EXPECT_EQ(parsed(kMedia + "b=AS:42\r\nb=TIAS:1\r\nb=TIAS:2\r\na=maxprate:50").rate_bps, 42'000U);
  EXPECT_EQ(parsed(kMedia + "b=AS:42\r\nb=TIAS:1\r\na=maxprate:50\r\na=maxprate:25").rate_bps,
            42'000U);
  EXPECT_EQ(parsed(kMedia + "b=RS:1\r\nb=RS:2").rs_bps, std::nullopt);
  EXPECT_EQ(parsed(kMedia + "b=RR:1\r\nb=RR:2").rr_bps, std::nullopt);
  EXPECT_EQ(parsed(kMedia + "a=sendonly\r\na=inactive").direction, std::nullopt);
  EXPECT_EQ(parsed(kMedia + "a=rtcp:5000\r\na=rtcp:5001").rtcp_port, 49153);
}

TEST(PcfSdp, BlanksAtTheEndOfALine) {
  const SdpMedia media =
      parsed("m=audio 49152 RTP/AVP 96 \r\nb=AS:42 \r\nb=RR:2000  \na=sendonly \r\n");
  EXPECT_EQ(media.port, 49152);
  EXPECT_EQ(media.rate_bps, 42'000U);
  EXPECT_EQ(media.rr_bps, 2000U);
  EXPECT_EQ(media.direction, SdpDirection::sendonly);
}

TEST(PcfSdp, ZeroOctets) {
  EXPECT_EQ(parsed(kMedia + "b=AS:42\r\n\0\0"s).rate_bps, 42'000U);
  // In a line they make it malformed.
  EXPECT_EQ(parsed(kMedia + "b=AS:42\0\r\n"s).rate_bps, std::nullopt);
  EXPECT_EQ(parsed(kMedia + "\0b=AS:42\r\nb=RS:600\r\n"s).rate_bps, std::nullopt);
  EXPECT_TRUE(refused("m=audio 49152 RTP/AVP\0 96\r\n"s));
  EXPECT_TRUE(refused("\0m=audio 49152 RTP/AVP 96\r\n"s));
  EXPECT_TRUE(refused("\0\0"s));
}

TEST(PcfSdp, HugeText) {
  // One octet more than a SIP message over UDP can have
  std::string text = kMedia + "b=AS:42\r\n";
  text.append(65'535 - text.size(), '\n');
  EXPECT_EQ(parsed(text).rate_bps, 42'000U);
  text.push_back('\n');
  EXPECT_TRUE(refused(text));
  EXPECT_TRUE(refused(kMedia + "a=" + std::string(8'000'000, 'x')));
}

}  // namespace
}  // namespace gstack::core::pcf::test
