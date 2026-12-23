// Values of single elements, written by hand from TS 24.501 V17.18.1 9.11 and TS 24.008 V17.9.0
// 10.5. What pycrate_vectors.txt covers is not repeated here.

#include "core/nas/ie.h"

#include <gtest/gtest.h>

#include "core/nas/bit_rate.h"
#include "tests/core/nas/support.h"

namespace gstack::core::nas::test {
namespace {

using std::chrono::hours;
using std::chrono::minutes;
using std::chrono::seconds;

template <class Message>
std::optional<Message> uplink(const std::string& hex) {
  static Bytes pdu;  // the message views it
  pdu = from_hex(hex);
  if constexpr (requires { std::declval<Message>().header; }) {
    const auto decoded = decode_uplink_sm(pdu);
    return decoded && decoded.ignored.empty() ? std::optional(std::get<Message>(*decoded.message))
                                              : std::nullopt;
  } else {
    const auto decoded = decode_uplink_mm(pdu);
    return decoded && decoded.ignored.empty() ? std::optional(std::get<Message>(*decoded.message))
                                              : std::nullopt;
  }
}
template <class Message>
std::optional<Message> downlink(const std::string& hex) {
  static Bytes pdu;
  pdu = from_hex(hex);
  if constexpr (requires { std::declval<Message>().header; }) {
    const auto decoded = decode_downlink_sm(pdu);
    return decoded && decoded.ignored.empty() ? std::optional(std::get<Message>(*decoded.message))
                                              : std::nullopt;
  } else {
    const auto decoded = decode_downlink_mm(pdu);
    return decoded && decoded.ignored.empty() ? std::optional(std::get<Message>(*decoded.message))
                                              : std::nullopt;
  }
}
std::optional<MobileIdentity> identity(const std::string& value) {
  Bytes pdu = from_hex("7e005c 0000" + value);
  pdu[4] = static_cast<uint8_t>(pdu.size() - 5);
  const auto message = uplink<IdentityResponse>(to_hex(pdu));
  return message ? std::optional(message->mobile_identity) : std::nullopt;
}

TEST(NasPlmn, DigitsAndCoding) {
  EXPECT_EQ(Plmn::from({"001", "01"})->bcd, (std::array<uint8_t, 3>{0x00, 0xF1, 0x10}));
  EXPECT_EQ(Plmn::from({"310", "410"})->bcd, (std::array<uint8_t, 3>{0x13, 0x00, 0x14}));
  for (const PlmnId& id : {PlmnId{"999", "70"}, PlmnId{"123", "456"}, PlmnId{"001", "001"}}) {
    EXPECT_EQ(Plmn::from(id)->id(), id);
  }
  for (const PlmnId& id : {PlmnId{"01", "01"}, PlmnId{"001", "1"}, PlmnId{"001", "0001"},
                           PlmnId{"00a", "01"}, PlmnId{"001", "0 "}, PlmnId{}}) {
    EXPECT_FALSE(Plmn::from(id)) << id.mcc << " " << id.mnc;
  }
  EXPECT_FALSE((Plmn{{0x0A, 0xF1, 0x10}}.id()));
  EXPECT_FALSE((Plmn{{0x00, 0xA1, 0x10}}.id()));
  EXPECT_FALSE((Plmn{{0x00, 0xF1, 0xF0}}.id()));
}

TEST(NasTai, DeletedTais) {  // 9.11.3.8
  const Plmn plmn = *Plmn::from({"001", "01"});
  EXPECT_FALSE((Tai{plmn, 1}.deleted()));
  EXPECT_FALSE((Tai{plmn, 0xFFFFFF}.deleted()));
  EXPECT_TRUE((Tai{plmn, 0xFFFFFE}.deleted()));
  EXPECT_TRUE((Tai{plmn, 0}.deleted()));
  EXPECT_TRUE((Tai{{{0xFF, 0xFF, 0xFF}}, 1}.deleted()));
}

TEST(NasIdentity, SuciToTheCommonType) {
  const auto decoded = identity("01 13f014 56ff 01 1b aabbcc");
  ASSERT_TRUE(decoded);
  const Suci suci = std::get<SuciIdentity>(*decoded).copy();
  EXPECT_EQ(suci.home, (PlmnId{"310", "41"}));
  EXPECT_EQ(suci.routing_indicator, "65");
  EXPECT_EQ(suci.scheme, 1);
  EXPECT_EQ(suci.key_id, 27);
  EXPECT_EQ(suci.output, from_hex("aabbcc"));
}

TEST(NasIdentity, SuciRules) {  // 9.11.3.4, TS 23.003 2.2B
  EXPECT_TRUE(identity("01 00f110 f0ff 00 00 1032547698"));
  EXPECT_TRUE(identity("01 00f110 0000 0c 01 ff"));  // operator specific scheme
  EXPECT_TRUE(identity("51 00f110 f0ff 00 00 f1"));  // SUPI formats 4 to 7 count as IMSI
  EXPECT_TRUE(identity("89 00f110 f0ff f0 00 f1"));  // spare bits
  for (const char* suci : {
           "01 00f110 f0ff 00 00",               // no scheme output
           "01 00f110 f0ff 00",                  // ends before the key
           "01 0af110 f0ff 00 00 f1",            // MCC digit A
           "01 00f110 ffff 00 00 f1",            // no routing indicator
           "01 00f110 0ff0 00 00 f1",            // a digit after the filler
           "01 00f110 a0ff 00 00 f1",            // digit A
           "01 00f110 f0ff 03 01 f1",            // reserved schemes
           "01 00f110 f0ff 0b 01 f1",            //
           "01 00f110 f0ff 01 ff f1",            // reserved key identifier
           "01 00f110 f0ff 00 00 ff",            // no MSIN digit
           "01 00f110 f0ff 00 00 1f32",          // filler in the middle
           "01 00f110 f0ff 00 00 10ff",          // an octet of fillers
           "01 00f110 f0ff 00 00 1a",            // digit A
           "01 00f110 f0ff 00 00 103254769810",  // an IMSI of 17 digits
           "01 001010 f0ff 00 00 1032547698",    // of 16 digits
       }) {
    EXPECT_FALSE(identity(suci)) << suci;
  }
}

TEST(NasIdentity, OtherTypes) {
  const auto nai = identity("11 7573657240686f6d65");
  ASSERT_TRUE(nai);
  EXPECT_EQ(std::get<NaiIdentity>(*nai).supi_format, 1);
  EXPECT_EQ(to_hex(std::get<NaiIdentity>(*nai).nai), "7573657240686f6d65");
  EXPECT_FALSE(identity("11"));
  EXPECT_TRUE(std::holds_alternative<NoIdentity>(*identity("f8")));
  EXPECT_FALSE(identity("00 00"));
  // Found by fuzzing: "no identity" made as long as this message wants it
  EXPECT_FALSE(uplink<RegistrationRequest>("7e004179 0004 00010203"));
  EXPECT_FALSE(identity("f2 00f110 80 0040 000000"));  // too short for its type
  EXPECT_FALSE(identity("f4 0040 000000"));
  EXPECT_FALSE(identity("06 0102030405"));
  EXPECT_FALSE(identity("07 01020304050607"));
  EXPECT_FALSE(identity("a3 21"));                    // digit A
  EXPECT_FALSE(identity("13 21"));                    // even number without the end mark
  EXPECT_FALSE(identity("1b f1"));                    // odd number with it
  EXPECT_FALSE(identity("15 111111111111111111f1"));  // more than 16 digits
  EXPECT_FALSE(identity("23 00 f1 ff"));              // octets after the end mark
  EXPECT_EQ(std::get<Imei>(*identity("1b 32")).digits.view(), "123");
  // The digits of a GUTI need not be ours: it is compared, not rejected.
  EXPECT_TRUE(identity("f2 ffffff 80 0040 00000001"));
}

TEST(NasDnn, Coding) {  // 9.11.2.1B, TS 23.003 9.1
  const auto dnn = [](const std::string& value) {
    Bytes pdu = from_hex("7e0067 02 0001 aa 25 00" + value);
    pdu[8] = static_cast<uint8_t>(pdu.size() - 9);
    const auto message = uplink<UlNasTransport>(to_hex(pdu));
    return message ? std::string(message->dnn->name.view()) : std::string("error");
  };
  EXPECT_EQ(dnn("03 494d53"), "ims");  // the case is not significant
  EXPECT_EQ(dnn("01 61 01 62"), "a.b");
  EXPECT_EQ(dnn("03 612d39"), "a-9");
  for (const char* value : {"00", "03 6162", "04 616263", "03 612e62", "03 61005f", "02 2d61",
                            "02 612d", "01 61 00", "00 01 61", "02 61c3"}) {
    EXPECT_EQ(dnn(value), "error") << value;
  }
  const std::string label(63, 'a');
  EXPECT_TRUE(Dnn::from(label));
  EXPECT_FALSE(Dnn::from(label + "a"));
  EXPECT_TRUE(Dnn::from(label + "." + std::string(35, 'b')));  // 100 octets when coded
  EXPECT_FALSE(Dnn::from(label + "." + std::string(36, 'b')));
  for (const char* name : {"", ".", "a.", ".a", "a..b", "a_b", "-a", "a-", "a-.b", "a.-b", "a b"}) {
    EXPECT_FALSE(Dnn::from(name)) << name;
  }
}

TEST(NasTimers, GprsTimer) {  // TS 24.008 table 10.5.172
  EXPECT_EQ(GprsTimer{0x05}.duration(), seconds{10});
  EXPECT_EQ(GprsTimer{0x3F}.duration(), minutes{31});
  EXPECT_EQ(GprsTimer{0x43}.duration(), minutes{18});
  EXPECT_EQ(GprsTimer{0x83}.duration(), minutes{3});  // other units count as a minute
  EXPECT_EQ(GprsTimer{0xE1}.duration(), std::nullopt);
  EXPECT_EQ(GprsTimer::at_most(seconds{61}).duration(), seconds{60});
  EXPECT_EQ(GprsTimer::at_most(seconds{0}).duration(), seconds{0});
  EXPECT_EQ(GprsTimer::at_most(seconds{-5}).duration(), seconds{0});
  EXPECT_EQ(GprsTimer::at_most(hours{100}).duration(), minutes{186});
}

TEST(NasTimers, GprsTimer3) {  // TS 24.008 table 10.5.163a
  EXPECT_EQ(GprsTimer3{0x02}.duration(), minutes{20});
  EXPECT_EQ(GprsTimer3{0x22}.duration(), hours{2});
  EXPECT_EQ(GprsTimer3{0x42}.duration(), hours{20});
  EXPECT_EQ(GprsTimer3{0x6F}.duration(), seconds{30});
  EXPECT_EQ(GprsTimer3{0x82}.duration(), seconds{60});
  EXPECT_EQ(GprsTimer3{0xA2}.duration(), minutes{2});
  EXPECT_EQ(GprsTimer3{0xC1}.duration(), hours{320});
  EXPECT_EQ(GprsTimer3{0xE0}.duration(), std::nullopt);
  // The values of core-network.md 2.6 and 2.7
  EXPECT_EQ(GprsTimer3::at_most(seconds{30}).duration(), seconds{30});
  EXPECT_EQ(GprsTimer3::at_most(seconds{60}).duration(), seconds{60});
  EXPECT_EQ(GprsTimer3::at_most(minutes{54}).duration(), minutes{50});  // 54 has no coding
  EXPECT_EQ(GprsTimer3::at_most(hours{1000}).duration(), hours{310});
  for (int value = 2; value < 20000; value += 7) {
    const seconds wanted{value};
    const seconds coded = GprsTimer3::at_most(wanted).duration().value();
    EXPECT_LE(coded, wanted);
    EXPECT_GE(coded * 2, wanted) << value;
  }
}

TEST(NasBitRate, Coding) {  // 9.11.4.14
  const auto coded = [](uint64_t rate) {
    Bytes out(3);
    Writer writer(out);
    encode_bit_rate(writer, rate);
    return to_hex(out);
  };
  EXPECT_EQ(coded(0), "010000");
  EXPECT_EQ(coded(1), "010001");
  EXPECT_EQ(coded(65'535'000), "01ffff");
  EXPECT_EQ(coded(65'535'001), "024000");
  EXPECT_EQ(coded(16'776'960'000), "05ffff");
  EXPECT_EQ(coded(16'776'960'001), "064189");                        // 16777 Mbit/s
  EXPECT_EQ(coded(std::numeric_limits<uint64_t>::max()), "15480f");  // 18447 Pbit/s
  const auto decoded = [](const char* hex) {
    const Bytes in = from_hex(hex);
    Reader reader(in);
    return decode_bit_rate(reader);
  };
  EXPECT_EQ(decoded("000005"), 5'000U);
  EXPECT_EQ(decoded("0b0001"), 1'000'000'000U);
  EXPECT_EQ(decoded("190001"), 256'000'000'000'000'000U);
  EXPECT_EQ(decoded("1a0001"), 256'000'000'000'000'000U);
  EXPECT_EQ(decoded("ffffff"), std::numeric_limits<uint64_t>::max());
  for (uint64_t rate = 1; rate < 1'000'000'000'000'000'000U; rate = rate * 3 + 1) {
    const uint64_t again = decoded(coded(rate).c_str());
    EXPECT_GE(again, rate);
    EXPECT_LE(again - rate, std::max<uint64_t>(999, rate >> 14)) << rate;
  }
}

TEST(NasValues, InterpretedByTheReceiver) {
  const std::string suci = "0009 01 00f110 f0ff 00 00 f1";
  EXPECT_EQ(uplink<RegistrationRequest>("7e0041 70" + suci)->registration_type.kind,
            RegistrationKind::initial);
  EXPECT_EQ(uplink<RegistrationRequest>("7e0041 7f" + suci)->registration_type,
            (RegistrationType{RegistrationKind::disaster_roaming_initial, true}));
  const auto drx = [&](const char* value) {
    return uplink<RegistrationRequest>("7e004179" + suci + "5101" + value)->requested_drx;
  };
  EXPECT_EQ(drx("04"), DrxCycle::t256);
  EXPECT_EQ(drx("05"), DrxCycle::not_specified);
  EXPECT_EQ(drx("f1"), DrxCycle::t32);

  const auto service = [](const char* half) {
    const auto message =
        uplink<ServiceRequest>("7e004c " + std::string(half) + "0 0007 f4 0040 00000001");
    return message ? static_cast<int>(message->service_type) : -1;
  };
  const std::array<int, 16> expected = {0, 1, 2, 3, 4, 5, 6, 0, 0, 1, 1, 1, -1, -1, -1, -1};
  for (size_t i = 0; i < expected.size(); ++i) {
    EXPECT_EQ(service(to_hex(Bytes{static_cast<uint8_t>(i)}).substr(1).c_str()), expected[i]) << i;
  }

  const auto request = [](const char* half) {
    const auto message = uplink<UlNasTransport>("7e0067 01 0001 aa 1205 8" + std::string(half));
    return message ? static_cast<int>(*message->request_type) : -1;
  };
  EXPECT_EQ(request("0"), 1);
  EXPECT_EQ(request("5"), 5);
  EXPECT_EQ(request("6"), 1);  // no MA PDU sessions here
  EXPECT_EQ(request("7"), -1);
  EXPECT_EQ(request("a"), 2);  // bit 4 is spare

  EXPECT_EQ(downlink<IdentityRequest>("7e005b00")->identity_type, IdentityType::suci);
  EXPECT_EQ(downlink<IdentityRequest>("7e005bf5")->identity_type, IdentityType::imeisv);
}

TEST(NasValues, CausesWithoutAMeaning) {
  // Tables 9.11.3.2.1 and 9.11.4.2.1
  constexpr std::array<uint8_t, 47> kMm = {3,  5,  6,  7,  9,  10, 11, 12, 13,  15,  20, 21,
                                           22, 23, 24, 26, 27, 28, 31, 36, 43,  62,  65, 67,
                                           69, 71, 72, 73, 74, 75, 76, 77, 78,  79,  80, 90,
                                           91, 92, 93, 95, 96, 97, 98, 99, 100, 101, 111};
  constexpr std::array<uint8_t, 45> kSm = {
      8,  26, 27, 28, 29, 31, 32, 33, 35, 36, 37, 38, 39, 41, 42, 43, 44, 45, 46, 47,  50,  51, 54,
      57, 58, 59, 61, 67, 68, 69, 70, 81, 82, 83, 84, 85, 86, 95, 96, 97, 98, 99, 100, 101, 111};
  const auto interpreted = [](const auto& defined, int value, int other) {
    return std::find(defined.begin(), defined.end(), value) != defined.end() ? value : other;
  };
  const auto number = [](auto cause) { return static_cast<int>(cause); };
  for (int value = 0; value < 256; ++value) {
    const std::string octet = to_hex(Bytes{static_cast<uint8_t>(value)});
    const int mm = interpreted(kMm, value, 111);
    EXPECT_EQ(number(uplink<MmStatus>("7e0064" + octet)->cause), mm);
    EXPECT_EQ(number(downlink<MmStatus>("7e0064" + octet)->cause), mm);
    const auto accept =
        downlink<RegistrationAccept>("7e0042 0101 72 0002 05" + octet);  // 9.11.3.43
    EXPECT_EQ(number((*accept->reactivation_errors)[0].cause), mm);
    // The network and the UE read an unknown 5GSM cause differently.
    EXPECT_EQ(number(uplink<SmStatus>("2e0100d6" + octet)->cause), interpreted(kSm, value, 111));
    EXPECT_EQ(number(downlink<SmStatus>("2e0100d6" + octet)->cause), interpreted(kSm, value, 31));
  }
}

TEST(NasValues, SessionTypeAndSscMode) {  // 9.11.4.11, 9.11.4.16
  const auto request = [](const char* elements) {
    return uplink<EstablishmentRequest>("2e0101c1 ffff" + std::string(elements));
  };
  EXPECT_EQ(request("90")->session_type, PduSessionType::ipv4v6);
  EXPECT_EQ(request("96")->session_type, PduSessionType::ipv4v6);
  EXPECT_EQ(request("95")->session_type, PduSessionType::ethernet);
  EXPECT_FALSE(request("97"));
  EXPECT_EQ(request("a4")->ssc_mode, SscMode::mode1);
  EXPECT_EQ(request("a6")->ssc_mode, SscMode::mode3);
  EXPECT_FALSE(request("a0"));
  EXPECT_FALSE(request("a7"));
  // In the UE 4 to 6 have no interpretation.
  const std::string rest = " 0004 01000120 06 010001010001";
  EXPECT_TRUE(downlink<EstablishmentAccept>("2e0101c2 31" + rest));
  EXPECT_FALSE(downlink<EstablishmentAccept>("2e0101c2 41" + rest));

  // 9.11.4.10: the UE suggests an interface identifier, not an IPv4 address.
  EXPECT_TRUE(request("29 09 02 0102030405060708")->suggested_interface_id);
  EXPECT_FALSE(request("29 09 01 0a000001 00000000"));
  EXPECT_FALSE(request("29 09 04 0102030405060708"));

  EXPECT_EQ(uplink<EstablishmentRequest>("2e0101c1 0201")->integrity_rates,
            (UpIntegrityRates{UpIntegrityRate::kbps_64, UpIntegrityRate::none}));
  EXPECT_FALSE(request("55 0200"));  // 16 packet filters
  EXPECT_EQ(request("55 0220")->max_packet_filters->count, 17);
  EXPECT_EQ(request("55 801f")->max_packet_filters->count, 1024);
  EXPECT_FALSE(request("55 8020"));
}

TEST(NasValues, SecurityElements) {
  // No key is available: only from the UE
  EXPECT_FALSE(downlink<AuthenticationRequest>("7e0056 07 02 0000"));
  EXPECT_EQ(downlink<AuthenticationRequest>("7e0056 0e 02 0000")->ngksi, (KeySetId{6, true}));
  const auto command = [](const char* algorithms, const char* rest) {
    return downlink<SecurityModeCommand>("7e005d" + std::string(algorithms) + "00 " + rest);
  };
  EXPECT_EQ(command("21", "02 f0f0")->algorithms, (SecurityAlgorithms{2, 1}));
  EXPECT_FALSE(command("81", "02 f0f0"));
  EXPECT_FALSE(command("18", "02 f0f0"));
  EXPECT_EQ(command("21", "02 f0f0 e1")->imeisv_request, ImeisvRequest::requested);
  EXPECT_EQ(command("21", "02 f0f0 e2")->imeisv_request, ImeisvRequest::not_requested);
  // 9.11.3.54: pairs of octets, kept as received
  EXPECT_FALSE(command("21", "03 f0f0f0"));
  const auto six = command("21", "06 f0e0d0c0b0a0");
  ASSERT_TRUE(six);
  EXPECT_EQ(six->replayed_ue_security_capability.size, 6);
  EXPECT_EQ(six->replayed_ue_security_capability.nr_integrity(), 0xE0);
  EXPECT_EQ(six->replayed_ue_security_capability.eutra_integrity(), 0xC0);
  EXPECT_EQ(command("21", "02 f0e0")->replayed_ue_security_capability.eutra_ciphering(), 0);
}

TEST(NasValues, TaiListForms) {  // 9.11.3.9
  const auto accept = [](const std::string& value) {
    Bytes pdu = from_hex("7e0042 01 01 54 00" + value);
    pdu[6] = static_cast<uint8_t>(pdu.size() - 7);
    const auto message = downlink<RegistrationAccept>(to_hex(pdu));
    return message ? std::optional(*message->tai_list) : std::nullopt;
  };
  const auto consecutive = accept("22 00f110 0000ff 40 130014 000001");
  ASSERT_TRUE(consecutive);
  ASSERT_EQ(consecutive->size(), 4U);
  EXPECT_EQ((*consecutive)[2].tac, 0x101U);
  EXPECT_EQ((*consecutive)[3], (Tai{*Plmn::from({"310", "410"}), 1}));
  // More than 16: the rest is ignored. A number above 15 counts as 16.
  EXPECT_EQ(accept("2e 00f110 000001 2e 00f110 000100")->size(), 16U);
  EXPECT_EQ(accept("3f 00f110 000001")->size(), 16U);
  EXPECT_FALSE(accept("60 00f110 000001"));          // reserved type
  EXPECT_FALSE(accept("01 00f110 000001"));          // the second TAC is missing
  EXPECT_FALSE(accept("21 00f110 ffffff"));          // TAC 0x1000000
  EXPECT_FALSE(accept("00 00f110 000001 00 00f1"));  // incomplete second list
}

TEST(NasValues, ListsAndBitmaps) {
  const auto registration = [](const std::string& element) {
    return uplink<RegistrationRequest>("7e004179 0009 01 00f110 f0ff 00 00 f1" + element);
  };
  EXPECT_EQ(registration("50 03 ff80ff")->pdu_session_status, PduSessionSet{0x80FE});
  EXPECT_FALSE(PduSessionSet{0xFFFE}.contains(0));
  EXPECT_FALSE(PduSessionSet{0xFFFE}.contains(16));
  EXPECT_TRUE(PduSessionSet{0x8000}.contains(15));
  // SD "no SD value" is no SD (9.11.2.8).
  const auto nssai = registration("2f 07 0101 04 02ffffff");
  ASSERT_TRUE(nssai);
  EXPECT_EQ((*nssai->requested_nssai)[1], (SliceId{{2, SNssai::kNoSd}, {}}));
  EXPECT_FALSE(registration("2f 04 0101 0202"));  // the second one is cut
  EXPECT_FALSE(registration("2f 03 0101 00"));
  EXPECT_FALSE(registration("53 01 0c"));  // reserved CIoT behaviour

  const auto reject = [](const std::string& element) {
    return downlink<RegistrationReject>("7e0044 16" + element);
  };
  EXPECT_FALSE(reject("69 02 1301"));    // reserved cause
  EXPECT_FALSE(reject("69 03 200101"));  // SD of one octet
  EXPECT_FALSE(reject("69 04 40010203"));
}

TEST(NasEncoder, RefusesValuesWithoutACoding) {
  const auto refused = [](const auto& message) {
    const Result<size_t> size = encoded_size(message);
    return size ? std::string("coded") : size.error().message;
  };
  RegistrationAccept accept;
  accept.guti = Guti{.s_tmsi = {.amf_set_id = 1024}};
  EXPECT_EQ(refused(accept), "5G-GUTI");
  accept.guti = Guti{.s_tmsi = {.amf_pointer = 64}};
  EXPECT_EQ(refused(accept), "5G-GUTI");
  accept.guti.reset();
  accept.tai_list.emplace();
  EXPECT_EQ(refused(accept), "TAI list");
  accept.tai_list->push_back({{}, 0x1000000});
  EXPECT_EQ(refused(accept), "TAI list");
  accept.tai_list.reset();
  accept.allowed_nssai.emplace();
  EXPECT_EQ(refused(accept), "Allowed NSSAI");
  accept.allowed_nssai->push_back({{1, 0x1000000}, {}});
  EXPECT_EQ(refused(accept), "Allowed NSSAI");
  accept.allowed_nssai.reset();
  accept.pdu_session_status = PduSessionSet{1};
  EXPECT_EQ(refused(accept), "PDU session status");

  EXPECT_EQ(refused(AuthenticationRequest{.ngksi = {7, false}}), "ngKSI");
  EXPECT_EQ(refused(AuthenticationRequest{.ngksi = {0, false}}), "ABBA");  // empty
  EXPECT_EQ(refused(IdentityResponse{SuciIdentity{}}), "Mobile identity");
  EXPECT_EQ(refused(IdentityResponse{Imei{}}), "Mobile identity");
  EXPECT_EQ(refused(IdentityResponse{Imeisv{*Text<16>::from("12a")}}), "Mobile identity");
  EXPECT_EQ(
      refused(UeDeregistrationRequest{.deregistration_type = {.re_registration_required = true}}),
      "De-registration type");
  EXPECT_EQ(refused(UeDeregistrationRequest{}), "5GS mobile identity");  // too short: no identity
  EXPECT_EQ(refused(SecurityModeCommand{.algorithms = {8, 0}}), "Selected NAS security algorithms");
  DlNasTransport transport;
  transport.payload = filler(1, 1);
  EXPECT_EQ(refused(transport), "PDU session ID");
  transport.pdu_session_id = 1;
  EXPECT_EQ(refused(transport), "coded");
  transport.additional_information = filler(0, 256);
  EXPECT_EQ(refused(transport), "Additional information");

  Bytes small(3);
  const Result<size_t> written = encode(MmStatus{}, small);
  ASSERT_FALSE(written);
  EXPECT_EQ(written.error().code, Errc::no_resource);
  Bytes with_headroom(7, 0xEE);
  ASSERT_TRUE(append(MmStatus{MmCause::congestion}, with_headroom));
  EXPECT_EQ(to_hex(with_headroom), "eeeeeeeeeeeeee7e006416");
}

}  // namespace
}  // namespace gstack::core::nas::test
