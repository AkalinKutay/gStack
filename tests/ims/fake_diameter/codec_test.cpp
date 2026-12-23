#include "tests/ims/fake_diameter/codec.h"

#include <gtest/gtest.h>

#include <initializer_list>

#include "tests/ims/fake_diameter/dictionary.h"
#include "tests/ims/fake_diameter/wire.h"

namespace gstack::fake_diameter {
namespace {

// Code, M bit and Vendor-ID of every AVP the node sends or reads, typed from the tables:
// RFC 6733 4.5, TS 29.214 V17.6.0 Table 5.3.0.1 and 5.4.0.1, TS 29.229 V17.3.0 Table 6.3.0.1.
TEST(Dictionary, MatchesTheTables) {
  struct Row {
    std::string_view name;
    uint32_t code;
    uint32_t vendor;
    bool mandatory;
  };
  constexpr Row kRows[] = {
      {"User-Name", 1, 0, true},
      {"Framed-IP-Address", 8, 0, true},
      {"Session-Timeout", 27, 0, true},
      {"Host-IP-Address", 257, 0, true},
      {"Auth-Application-Id", 258, 0, true},
      {"Vendor-Specific-Application-Id", 260, 0, true},
      {"Session-Id", 263, 0, true},
      {"Origin-Host", 264, 0, true},
      {"Supported-Vendor-Id", 265, 0, true},
      {"Vendor-Id", 266, 0, true},
      {"Result-Code", 268, 0, true},
      {"Product-Name", 269, 0, false},
      {"Disconnect-Cause", 273, 0, true},
      {"Auth-Grace-Period", 276, 0, true},
      {"Auth-Session-State", 277, 0, true},
      {"Failed-AVP", 279, 0, true},
      {"Destination-Realm", 283, 0, true},
      {"Authorization-Lifetime", 291, 0, true},
      {"Destination-Host", 293, 0, true},
      {"Termination-Cause", 295, 0, true},
      {"Origin-Realm", 296, 0, true},
      {"Experimental-Result", 297, 0, true},
      {"Experimental-Result-Code", 298, 0, true},
      {"Subscription-Id", 443, 0, true},
      {"Subscription-Id-Data", 444, 0, true},
      {"Subscription-Id-Type", 450, 0, true},
      {"Abort-Cause", 500, 10415, true},
      {"AF-Application-Identifier", 504, 10415, true},
      {"Flow-Description", 507, 10415, true},
      {"Flow-Number", 509, 10415, true},
      {"Flow-Status", 511, 10415, true},
      {"Flow-Usage", 512, 10415, true},
      {"Specific-Action", 513, 10415, true},
      {"Max-Requested-Bandwidth-DL", 515, 10415, true},
      {"Max-Requested-Bandwidth-UL", 516, 10415, true},
      {"Media-Component-Description", 517, 10415, true},
      {"Media-Component-Number", 518, 10415, true},
      {"Media-Sub-Component", 519, 10415, true},
      {"Media-Type", 520, 10415, true},
      {"RR-Bandwidth", 521, 10415, true},
      {"RS-Bandwidth", 522, 10415, true},
      {"Codec-Data", 524, 10415, true},
      {"Service-Info-Status", 527, 10415, true},
      {"Min-Requested-Bandwidth-DL", 534, 10415, false},
      {"Min-Requested-Bandwidth-UL", 535, 10415, false},
      {"Visited-Network-Identifier", 600, 10415, true},
      {"Public-Identity", 601, 10415, true},
      {"Server-Name", 602, 10415, true},
      {"User-Data", 606, 10415, true},
      {"SIP-Number-Auth-Items", 607, 10415, true},
      {"SIP-Authentication-Scheme", 608, 10415, true},
      {"SIP-Authenticate", 609, 10415, true},
      {"SIP-Authorization", 610, 10415, true},
      {"SIP-Auth-Data-Item", 612, 10415, true},
      {"SIP-Item-Number", 613, 10415, true},
      {"Server-Assignment-Type", 614, 10415, true},
      {"Deregistration-Reason", 615, 10415, true},
      {"Reason-Code", 616, 10415, true},
      {"Reason-Info", 617, 10415, true},
      {"User-Authorization-Type", 623, 10415, true},
      {"User-Data-Already-Available", 624, 10415, true},
      {"Confidentiality-Key", 625, 10415, true},
      {"Integrity-Key", 626, 10415, true},
  };
  for (const Row& row : kRows) {
    const AvpDef* def = find_avp(row.code, row.vendor);
    ASSERT_NE(def, nullptr) << row.name;
    EXPECT_EQ(def->name, row.name);
    EXPECT_EQ(def->mandatory, row.mandatory) << row.name;
  }
  EXPECT_EQ(find_avp(458, 13019)->name, "Reservation-Priority");
  EXPECT_FALSE(find_avp(458, 13019)->mandatory);
  EXPECT_EQ(find_avp(601, 0), nullptr);
  EXPECT_EQ(find_avp(263, kVendor3gpp), nullptr);
}

// docs/ims.md 6.5: the tables are known as a whole. The gaps are codes that they do not define.
TEST(Dictionary, KnowsTheWholeTables) {
  for (const uint32_t code : std::initializer_list<uint32_t>{
           1,   25,  27,  33,  44,  50,  55,  85,  257, 258, 259, 260, 261, 262, 263, 264, 265,
           266, 267, 268, 269, 270, 271, 272, 273, 274, 276, 277, 278, 279, 280, 281, 282, 283,
           284, 285, 287, 291, 292, 293, 294, 295, 296, 297, 298, 299, 480, 483, 485}) {
    EXPECT_NE(find_avp(code, 0), nullptr) << code;
  }
  for (uint32_t code = 500; code <= 582; ++code) {
    const bool gap = code == 506 || code == 508 || code == 514;
    EXPECT_EQ(find_avp(code, kVendor3gpp) == nullptr, gap) << code;
  }
  for (uint32_t code = 600; code <= 666; ++code) {
    const bool gap = code == 627 || code == 636;
    EXPECT_EQ(find_avp(code, kVendor3gpp) == nullptr, gap) << code;
  }
  for (const uint32_t code : {104U, 110U, 111U, 121U, 301U, 621U, 623U}) {
    EXPECT_NE(find_avp(code, 0), nullptr) << code;
  }
}

TEST(Codec, WritesFlagsVendorAndPadding) {
  AvpList group;
  group.add(avp::kSipItemNumber, 1).add(avp::kSipAuthenticationScheme, "Digest-AKAv1-MD5");
  AvpList avps;
  avps.add(avp::kSessionId, "abcde")              // M, 3 octets of padding
      .add(avp::kProductName, "gstack-ims")       // neither M nor V
      .add(avp::kMinRequestedBandwidthUl, 42000)  // V only
      .add(avp::kSipAuthDataItem, group);
  EXPECT_EQ(to_hex(encode(avps)), to_hex(wire("00000107 40 00000d 'abcde' 000000"
                                              "0000010d 00 000012 'gstack-ims' 0000"
                                              "00000217 80 000010 000028af 0000a410"
                                              "00000264 c0 000038 000028af"
                                              "  00000265 c0 000010 000028af 00000001"
                                              "  00000260 c0 00001c 000028af 'Digest-AKAv1-MD5'")));
}

TEST(Codec, ReadsWhatItFinds) {
  const Result<AvpList> avps = decode_avps(
      wire("00000259 c0 00001d 000028af 'tel:+447700900123' 000000"
           "00000259 c0 000010 000028af 'sip:'"
           "00000259 40 00000c 'none'"  // code 601 without Vendor-ID is another AVP
           "0000010c 40 00000c 000007d1"
           "00000129 40 000020 0000010a 40 00000c 000028af 0000012a 40 00000c 000013c7"));
  ASSERT_TRUE(avps);
  EXPECT_EQ(avps.value().size(), 5U);
  EXPECT_EQ(avps.value().text(avp::kPublicIdentity), "tel:+447700900123");
  EXPECT_EQ(avps.value().find_all(avp::kPublicIdentity).size(), 2U);
  EXPECT_EQ(avps.value().u32(avp::kResultCode), 2001U);
  const auto result = avps.value().group(avp::kExperimentalResult);
  ASSERT_TRUE(result);
  EXPECT_EQ(result->u32(avp::kVendorId), 10415U);
  EXPECT_EQ(result->u32(avp::kExperimentalResultCode), 5063U);
  EXPECT_EQ(avps.value().u32(avp::kPublicIdentity), std::nullopt);
  EXPECT_EQ(avps.value().find(avp::kSessionId), nullptr);
}

TEST(Codec, RejectsInvalidAvpLengths) {
  for (const std::string_view bytes : {
           "0000010c 40 00000c 0000",      // cut off
           "0000010c 40 0000",             // no complete header
           "0000010c 40 000007 000007d1",  // shorter than the header
           "0000010c c0 00000b 000028af",  // shorter than the header with Vendor-ID
           "0000010c 40 ffffff 000007d1",  // beyond the end
           "00000107 40 00000d 'abcde'",   // padding missing
       }) {
    EXPECT_FALSE(decode_avps(wire(bytes))) << bytes;
  }
}

TEST(Codec, HeaderFields) {
  Message message;
  message.flags = kFlagRequest | kFlagProxiable;
  message.command = 303;
  message.application = kCxApplication;
  message.hop_by_hop = 0x01020304;
  message.end_to_end = 0xa0b0c0d0;
  message.avps.add(avp::kAuthSessionState, 1);
  const Bytes bytes =
      wire("01 000020 c0 00012f 01000000 01020304 a0b0c0d0  00000115 40 00000c 00000001");
  EXPECT_EQ(to_hex(encode(message)), to_hex(bytes));

  const Result<Message> decoded = decode(bytes);
  ASSERT_TRUE(decoded);
  EXPECT_TRUE(decoded.value().is_request());
  EXPECT_TRUE(decoded.value().is(Command::multimedia_auth));
  EXPECT_EQ(decoded.value().application, 16777216U);
  EXPECT_EQ(decoded.value().hop_by_hop, 0x01020304U);
  EXPECT_EQ(decoded.value().end_to_end, 0xa0b0c0d0U);
  EXPECT_EQ(decoded.value().avps, message.avps);
}

TEST(Codec, RejectsInvalidHeaders) {
  EXPECT_FALSE(decode(wire("02 000014 80 000118 00000000 00000001 00000001")));  // version
  EXPECT_FALSE(decode(wire("01 000018 80 000118 00000000 00000001 00000001")));  // length
  EXPECT_FALSE(decode(wire("01 000010 80 000118 00000000 00000001")));           // no header
}

TEST(FrameReader, CutsTheStreamIntoMessages) {
  const Bytes first = wire("01 000014 80 000118 00000000 00000001 00000001");
  const Bytes second =
      wire("01 000020 80 000118 00000000 00000002 00000002 00000116400000 0c 00000005");
  Bytes stream = first;
  stream.insert(stream.end(), second.begin(), second.end());
  for (size_t chunk = 1; chunk <= stream.size(); ++chunk) {
    FrameReader reader;
    std::vector<Bytes> frames;
    for (size_t at = 0; at < stream.size(); at += chunk) {
      reader.append(ByteView(stream).subspan(at, std::min(chunk, stream.size() - at)));
      while (true) {
        const auto frame = reader.next();
        ASSERT_TRUE(frame);
        if (!frame.value()) break;
        frames.push_back(*frame.value());
      }
    }
    EXPECT_EQ(frames, (std::vector<Bytes>{first, second})) << chunk;
  }
}

TEST(FrameReader, RejectsABrokenStream) {
  for (const std::string_view bytes : {"02000014", "01000010", "01000015", "01010014"}) {
    FrameReader reader;
    reader.append(wire(bytes));
    EXPECT_FALSE(reader.next()) << bytes;
  }
}

TEST(Codec, Ipv4Addresses) {
  EXPECT_EQ(address_from_ipv4("127.0.0.1"), wire("0001 7f000001"));  // RFC 6733 4.3.1
  EXPECT_EQ(octets_from_ipv4("10.46.0.10"), wire("0a2e000a"));
  EXPECT_EQ(octets_from_ipv4("10.46.0"), std::nullopt);
  EXPECT_EQ(ipv4_from_octets(wire("0a2e000a")), "10.46.0.10");
  EXPECT_EQ(ipv4_from_octets(wire("0a2e00")), std::nullopt);
}

}  // namespace
}  // namespace gstack::fake_diameter
