// Error handling of TS 24.501 V17.18.1 clause 7 and TS 24.007 V17.5.0 clause 11.2, with messages
// written by hand from the tables of clause 8.

#include <gtest/gtest.h>

#include "tests/core/nas/support.h"

namespace gstack::core::nas::test {
namespace {

using enum DecodeErrc;
using enum IgnoreReason;

// REGISTRATION REQUEST with the SUCI 001 01, routing indicator 0, null scheme, MSIN 1
const std::string kRegistration = "7e004179 0009 01 00f110 f0ff 00 00 f1";
const std::string kTransport = "7e0067 01 0001 aa";

DecodeError uplink_error(Decoder decoder, const std::string& hex) {
  const Outcome outcome = decode(decoder, from_hex(hex));
  EXPECT_FALSE(outcome.decoded) << hex;
  return outcome.error;
}
DecodeErrc mm_error(const std::string& hex) { return uplink_error(Decoder::uplink_mm, hex).code; }
DecodeErrc sm_error(const std::string& hex) { return uplink_error(Decoder::uplink_sm, hex).code; }
std::vector<IgnoredIe> ignored(const std::string& hex) {
  const Outcome outcome = decode(Decoder::uplink_mm, from_hex(hex));
  EXPECT_TRUE(outcome.decoded) << hex;
  return outcome.ignored;
}
RegistrationRequest registration(const Bytes& pdu) {
  const Decoded<UplinkMm> decoded = decode_uplink_mm(pdu);
  EXPECT_TRUE(decoded);
  return std::get<RegistrationRequest>(decoded.message.value());
}

TEST(NasErrors, TooShortForTheMessageType) {  // 7.2.1
  for (const char* hex : {"", "7e", "7e00", "2e"}) {
    EXPECT_EQ(mm_error(hex), too_short) << hex;
  }
  for (const char* hex : {"", "2e", "2e01", "2e0101"}) {
    EXPECT_EQ(sm_error(hex), too_short) << hex;
  }
}

TEST(NasErrors, OtherProtocolsAndProtectedMessages) {
  EXPECT_EQ(mm_error("2e0101c1"), unknown_protocol);
  EXPECT_EQ(mm_error("070041"), unknown_protocol);
  EXPECT_EQ(sm_error("7e004100"), unknown_protocol);
  for (const char* hex : {"7e01000000000700", "7e02000000000700", "7e0f41"}) {
    EXPECT_EQ(mm_error(hex), security_protected) << hex;
  }
  // The other half of the octet is spare.
  EXPECT_TRUE(decode(Decoder::uplink_mm, from_hex("7ef055")).decoded);
}

TEST(NasErrors, Pti) {  // 7.3.1, network
  EXPECT_EQ(sm_error("2e01ffc1ffff"), pti_reserved);
  EXPECT_EQ(sm_error("2e01ff00"), pti_reserved);  // before the message type
  EXPECT_EQ(sm_error("2e0100c1ffff"), pti_unassigned);
  EXPECT_EQ(sm_error("2e0100c9"), pti_unassigned);
  EXPECT_EQ(sm_error("2e0100d1"), pti_unassigned);
  // A procedure that the network started without a request uses PTI 0.
  for (const char* hex : {"2e0100cc", "2e0100cd1a", "2e0100d4", "2e0100d62f"}) {
    EXPECT_TRUE(decode(Decoder::uplink_sm, from_hex(hex)).decoded) << hex;
  }
  EXPECT_TRUE(answers_pti(SmType::modification_complete));
  EXPECT_TRUE(answers_pti(SmType::modification_command_reject));
  EXPECT_TRUE(answers_pti(SmType::release_complete));
  EXPECT_FALSE(answers_pti(SmType::sm_status));
  EXPECT_FALSE(answers_pti(SmType::establishment_request));
}

TEST(NasErrors, PtiInTheUe) {  // 7.3.1, UE: e, f
  const auto error = [](const char* hex) { return uplink_error(Decoder::downlink_sm, hex).code; };
  for (const char* hex : {"2e0100c21101", "2e0100c31a", "2e0100ca1a", "2e0100d21a"}) {
    EXPECT_EQ(error(hex), pti_unassigned) << hex;
  }
  EXPECT_EQ(error("2e01ffd31a"), pti_reserved);
  EXPECT_TRUE(decode(Decoder::downlink_sm, from_hex("2e0100cb")).decoded);
  EXPECT_TRUE(decode(Decoder::downlink_sm, from_hex("2e0100d324")).decoded);
}

TEST(NasErrors, PduSessionIdentityOfTheHeader) {  // 7.3.2
  for (const char* hex : {"2e0001c9", "2e1001c9", "2eff01d1", "2e0001c1ffff", "2e4001d4"}) {
    EXPECT_EQ(sm_error(hex), invalid_pdu_session_id) << hex;
  }
  EXPECT_EQ(sm_error("2e0000c9"), pti_unassigned);  // 7.3.1 comes first
  EXPECT_TRUE(decode(Decoder::uplink_sm, from_hex("2e0f01c9")).decoded);
  const DecodeError error = uplink_error(Decoder::uplink_sm, "2e1007c9");
  EXPECT_EQ(error.header, (SmHeader{0x10, 7}));
  EXPECT_EQ(error.message_type, 0xC9);
}

TEST(NasErrors, MessageTypes) {  // 7.4
  EXPECT_EQ(mm_error("7e0000"), unknown_message_type);
  EXPECT_EQ(mm_error("7e0042"), unknown_message_type);  // the other direction
  EXPECT_EQ(mm_error("7e0066"), unknown_message_type);  // not implemented
  EXPECT_EQ(sm_error("2e010141"), unknown_message_type);
  EXPECT_EQ(sm_error("2e0101c2"), unknown_message_type);
  EXPECT_EQ(sm_error("2e0101c6"), unknown_message_type);
  for (int type = 0; type < 256; ++type) {
    const auto octet = static_cast<uint8_t>(type);
    const bool uplink = decode_uplink_mm(Bytes{0x7E, 0, octet}).error.code != unknown_message_type;
    const bool downlink =
        decode_downlink_mm(Bytes{0x7E, 0, octet}).error.code != unknown_message_type;
    EXPECT_EQ(uplink && downlink, type == 0x64) << type;
  }
}

TEST(NasErrors, ImperativePart) {  // 7.5.1 a, TS 24.007 11.2.3.3
  // Every message that ends inside the imperative part
  const Bytes whole = from_hex(kRegistration);
  for (size_t size = 3; size < whole.size(); ++size) {
    const Decoded<UplinkMm> decoded = decode_uplink_mm(BytesView(whole).first(size));
    ASSERT_FALSE(decoded) << size;
    EXPECT_EQ(decoded.error.code, mandatory_ie_error);
    EXPECT_EQ(decoded.error.message_type, 0x41);
    EXPECT_STREQ(decoded.error.ie, size == 3 ? "5GS registration type" : "5GS mobile identity");
  }
  // Reserved values
  EXPECT_EQ(mm_error("7e004c c0 0007 f4 0000 00000000"), mandatory_ie_error);  // service type 12
  EXPECT_EQ(mm_error("7e0067 00 0001 aa"), mandatory_ie_error);  // payload container type 0
  EXPECT_EQ(mm_error("7e0045 00 0001 00"), mandatory_ie_error);  // access type 0
  // The type of identity does not fit the element.
  EXPECT_EQ(mm_error("7e004c 00 000b f2 00f110 80 0040 00000000"), mandatory_ie_error);
}

TEST(NasErrors, UnknownElementsAreSkippedByTheirIdentifier) {  // 7.6.1, TS 24.007 11.2.4
  // Bit 8 set: one octet. Bits 7 to 5 set: two octets of length. Others: one octet of length.
  for (const auto& [iei, element] :
       std::initializer_list<std::pair<int, std::string>>{{0xD5, "d5"},
                                                          {0xFF, "ff"},
                                                          {0x6F, "6f 03 010203"},
                                                          {0x5F, "5f 00"},
                                                          {0x11, "11 01 50"},
                                                          {0x7D, "7d 0002 5002"},
                                                          {0x79, "79 0000"},
                                                          {0x73, "73 0001 00"}}) {
    const Bytes pdu = from_hex(kRegistration + element + "5002 0200");
    const Decoded<UplinkMm> decoded = decode_uplink_mm(pdu);
    ASSERT_TRUE(decoded) << element;
    ASSERT_EQ(decoded.ignored.size(), 1U) << element;
    EXPECT_EQ(decoded.ignored[0], (IgnoredIe{static_cast<uint8_t>(iei), unknown_optional_ie}));
    const auto& message = std::get<RegistrationRequest>(*decoded.message);
    EXPECT_EQ(message.pdu_session_status, PduSessionSet{1 << 1}) << element;
  }
  // The length reaches beyond the message: nothing can follow.
  EXPECT_EQ(ignored(kRegistration + "6f 05 5002 0200"),
            (std::vector<IgnoredIe>{{0x6F, unknown_optional_ie}}));
  EXPECT_EQ(ignored(kRegistration + "7d 00"),
            (std::vector<IgnoredIe>{{0x7D, unknown_optional_ie}}));
  EXPECT_EQ(ignored(kRegistration + "6f"), (std::vector<IgnoredIe>{{0x6F, unknown_optional_ie}}));
}

TEST(NasErrors, ComprehensionRequired) {  // 7.5.1 b, TS 24.007 11.2.5
  for (int iei = 0; iei < 0x80; ++iei) {
    Bytes pdu = {0x7E, 0, 0x55, static_cast<uint8_t>(iei), 0};  // an empty element
    if (iei >= 0x70) {
      pdu.push_back(0);
    }
    const Outcome outcome = decode(Decoder::uplink_mm, pdu);
    const bool required = iei <= 0x0F || iei == 0x7E || iei == 0x7F;
    EXPECT_EQ(outcome.decoded, !required) << iei;
    if (required) {
      EXPECT_EQ(outcome.error.code, comprehension_required);
      EXPECT_EQ(outcome.error.iei, iei);
    }
  }
  // Also when its end is missing, and wherever it stands
  EXPECT_EQ(mm_error("7e005501"), comprehension_required);
  EXPECT_EQ(mm_error("7e00557e0005"), comprehension_required);
  EXPECT_EQ(mm_error(kRegistration + "5002 0200 0100"), comprehension_required);
}

TEST(NasErrors, OutOfSequence) {  // 7.6.2, TS 24.007 11.2.4
  // The table has 2E, 50, 18: 50 and 2E after 18 are out of sequence. They are skipped by their own
  // format; 52 has no length.
  const Bytes pdu =
      from_hex(kRegistration + "18 01 01 5002 0200 52 00f110 000001 2e02 e0e0 51 01 02");
  const RegistrationRequest message = registration(pdu);
  EXPECT_EQ(message.usage_setting, UsageSetting::data_centric);
  EXPECT_FALSE(message.pdu_session_status);
  EXPECT_FALSE(message.last_visited_tai);
  EXPECT_FALSE(message.ue_security_capability);
  EXPECT_EQ(message.requested_drx, DrxCycle::t64);
  EXPECT_EQ(ignored(to_hex(pdu)),
            (std::vector<IgnoredIe>{
                {0x50, out_of_sequence}, {0x52, out_of_sequence}, {0x2E, out_of_sequence}}));
}

TEST(NasErrors, TheFirstOfRepeatedElementsCounts) {  // 7.6.3
  const Bytes pdu =
      from_hex(kRegistration + "5002 0200 5002 0400 91 18 01 01 92 5002 0800 18 01 00");
  const RegistrationRequest message = registration(pdu);
  EXPECT_EQ(message.pdu_session_status, PduSessionSet{1 << 1});
  EXPECT_EQ(message.network_slicing_indication, Nibble{1});
  EXPECT_EQ(ignored(to_hex(pdu)),
            (std::vector<IgnoredIe>{{0x50, repeated_ie},
                                    {0x18, out_of_sequence},  // stands before 9- in the table
                                    {0x90, repeated_ie},
                                    {0x50, repeated_ie},
                                    {0x18, out_of_sequence}}));
}

TEST(NasErrors, TheFirstOfRepeatedElementsCountsAlsoIfItIsIncorrect) {  // 7.6.3, 7.7.1
  const Bytes pdu = from_hex(kRegistration + "5001 02 5002 0200");
  EXPECT_FALSE(registration(pdu).pdu_session_status);
  EXPECT_EQ(ignored(to_hex(pdu)),
            (std::vector<IgnoredIe>{{0x50, optional_ie_syntax_error}, {0x50, repeated_ie}}));
}

TEST(NasErrors, IncorrectOptionalElementsAreNotPresent) {  // 7.7.1
  // Requested NSSAI with a reserved length of 3, then a correct element
  const Bytes pdu = from_hex(kRegistration + "2f04 03010203 5002 0200");
  const RegistrationRequest message = registration(pdu);
  EXPECT_FALSE(message.requested_nssai);
  EXPECT_TRUE(message.pdu_session_status);
  EXPECT_EQ(ignored(to_hex(pdu)), (std::vector<IgnoredIe>{{0x2F, optional_ie_syntax_error}}));
}

TEST(NasErrors, ConditionalElements) {  // 7.7.2, 8.2.10.2, 8.2.11.2
  EXPECT_TRUE(decode(Decoder::uplink_mm, from_hex(kTransport + "12 05")).decoded);
  const DecodeError error = uplink_error(Decoder::uplink_mm, kTransport);
  EXPECT_EQ(error.code, conditional_ie_error);
  EXPECT_EQ(error.iei, 0x12);
  EXPECT_STREQ(error.ie, "PDU session ID");
  EXPECT_EQ(mm_error(kTransport + "12"), conditional_ie_error);
  EXPECT_EQ(mm_error("7e0067 08 0001 aa"), conditional_ie_error);  // CIoT user data
  EXPECT_TRUE(decode(Decoder::uplink_mm, from_hex("7e0067 02 0001 aa")).decoded);
  EXPECT_EQ(decode(Decoder::downlink_mm, from_hex("7e0068 01 0001 aa")).error.code,
            conditional_ie_error);
  // The value has its own reaction (7.3.2 c) and is handed on.
  const Bytes reserved = from_hex(kTransport + "12 f0");
  const Decoded<UplinkMm> decoded = decode_uplink_mm(reserved);
  ASSERT_TRUE(decoded);
  EXPECT_EQ(std::get<UlNasTransport>(*decoded.message).pdu_session_id, 0xF0);
}

TEST(NasErrors, ElementsOfEarlierVersions) {  // notes below tables 8.3.7.1.1, 8.3.9.1.1, 8.3.10.1.1
  // 59 is TV here; as an unknown element it would take the next octet for a length.
  const Bytes complete = from_hex("2e0101cc 7b0001 80 59 1a");
  const Decoded<UplinkSm> decoded = decode_uplink_sm(complete);
  ASSERT_TRUE(decoded);
  EXPECT_TRUE(decoded.ignored.empty());
  EXPECT_TRUE(std::get<ModificationComplete>(*decoded.message).pco);
  // 7F would need comprehension.
  EXPECT_TRUE(decode(Decoder::uplink_sm, from_hex("2e0101c9 7f0004 01020304")).decoded);
  EXPECT_TRUE(decode(Decoder::downlink_sm, from_hex("2e0101cb 7f0004 01020304")).decoded);
  EXPECT_EQ(sm_error("2e0101c1 ffff 7f0004 01020304"), comprehension_required);
  // 7.5.1 c: known, but out of sequence behind 7B. No other element of ours has such an identifier.
  EXPECT_EQ(sm_error("2e0101c9 7b0001 80 7f0004 01020304"), comprehension_required);
}

TEST(NasErrors, OnlyTheFirstIgnoredElementsAreKept) {
  const Outcome outcome = decode(Decoder::uplink_mm, Bytes(0x10000, 0xD1));
  EXPECT_FALSE(outcome.decoded);
  Bytes pdu = from_hex("7e0055");
  pdu.resize(0x10000, 0xD1);
  EXPECT_EQ(decode(Decoder::uplink_mm, pdu).ignored,
            std::vector<IgnoredIe>(8, {0xD1, unknown_optional_ie}));
}

// core-network.md 2.2, clause 7
TEST(NasReaction, FollowsClause7) {
  const auto reaction = [](Decoder decoder, const std::string& hex) {
    return network_reaction(uplink_error(decoder, hex));
  };
  const auto mm = [&](const std::string& hex) { return reaction(Decoder::uplink_mm, hex); };
  const auto sm = [&](const std::string& hex) { return reaction(Decoder::uplink_sm, hex); };
  const auto status = [](uint8_t cause) { return NetworkReaction{Reaction::status, cause}; };
  const auto reject = [](uint8_t cause) { return NetworkReaction{Reaction::reject, cause}; };
  const NetworkReaction ignore;

  EXPECT_EQ(mm("7e"), ignore);
  EXPECT_EQ(mm("100041"), ignore);
  EXPECT_EQ(mm("7e0141"), ignore);
  EXPECT_EQ(mm("7e0000"), status(97));
  EXPECT_EQ(mm("7e0041"), status(96));
  EXPECT_EQ(mm("7e005501"), status(96));
  EXPECT_EQ(mm(kTransport), status(100));

  EXPECT_EQ(sm("2e01"), ignore);
  EXPECT_EQ(sm("2e01ffc1ffff"), ignore);
  EXPECT_EQ(sm("2e0100c1ffff"), status(81));
  EXPECT_EQ(sm("2e0001c9"), reject(43));
  EXPECT_EQ(sm("2e1001d1"), reject(43));
  EXPECT_EQ(sm("2e1001c1ffff"), ignore);
  EXPECT_EQ(sm("2e1001d4"), ignore);
  EXPECT_EQ(sm("2e0101c6"), status(97));
  EXPECT_EQ(sm("2e0101c1ff"), reject(96));
  EXPECT_EQ(sm("2e0101c1ffff0100"), reject(96));
  EXPECT_EQ(sm("2e0101c90100"), reject(96));
  EXPECT_EQ(sm("2e0101d10100"), reject(96));
  EXPECT_EQ(sm("2e0101cd"), status(96));
  EXPECT_EQ(sm("2e0101cc0100"), status(96));

  EXPECT_EQ(network_reaction({.code = pti_mismatch, .message_type = 0xCC}), status(47));
  EXPECT_EQ(network_reaction({.code = semantic_error, .message_type = 0x41}), ignore);
}

}  // namespace
}  // namespace gstack::core::nas::test
