#include "common/asn1/ngap_envelope.h"

#include <gtest/gtest.h>
#include <ngap_InitiatingMessage.h>
#include <ngap_SuccessfulOutcome.h>

#include <array>
#include <initializer_list>
#include <utility>

#include "tests/common/asn1/vectors.h"

namespace gstack::asn1 {
namespace {

using test::Octets;
using test::vector_octets;

constexpr uint8_t kInitiating = 0x00;
constexpr uint8_t kSuccessful = 0x20;
constexpr uint8_t kUnsuccessful = 0x40;
constexpr uint8_t kReject = 0x00;
constexpr uint8_t kIgnore = 0x40;
constexpr uint8_t kNotify = 0x80;

// One IE container without IEs: extension bit and padding, number of IEs in two octets.
const Octets kNoIes = {0x00, 0x00, 0x00};

Octets pdu(uint8_t type, uint8_t procedure, uint8_t criticality, const Octets& message) {
  Octets octets = {type, procedure, criticality, static_cast<uint8_t>(message.size())};
  for (const uint8_t octet : message) octets.push_back(octet);
  return octets;
}

Errc decode_error(std::span<const uint8_t> octets) {
  UnknownValues unknown;
  const auto message = decode_aper<ngap_NGAP_PDU_t>(octets, unknown);
  EXPECT_FALSE(message);
  return message ? Errc::internal : message.error().code;
}

TEST(NgapEnvelope, MatchesTheDecodedMessage) {
  int messages = 0;
  for (const char* file : {"messages.txt", "later_release.txt"}) {
    for (const test::Vector& vector : test::read_vectors(file)) {
      if (vector.codec->type != "NGAP-PDU") continue;
      UnknownValues unknown;
      const auto message = decode_aper<ngap_NGAP_PDU_t>(vector.octets, unknown);
      if (!message) continue;
      const auto envelope = read_ngap_envelope(vector.octets);
      ASSERT_TRUE(envelope) << vector.name << ": " << envelope.error().message;
      const auto& content = message.value()->choice;
      const bool initiating = message.value()->present == ngap_NGAP_PDU_PR_initiatingMessage;
      EXPECT_EQ(envelope.value().triggering_message,
                initiating ? ngap_TriggeringMessage_initiating_message
                           : ngap_TriggeringMessage_successful_outcome);
      EXPECT_EQ(envelope.value().procedure_code, initiating
                                                     ? content.initiatingMessage->procedureCode
                                                     : content.successfulOutcome->procedureCode);
      EXPECT_EQ(envelope.value().procedure_criticality,
                initiating ? content.initiatingMessage->criticality
                           : content.successfulOutcome->criticality);
      EXPECT_FALSE(is_unknown_ngap_procedure(vector.octets)) << vector.name;
      ++messages;
    }
  }
  EXPECT_GE(messages, 10);
}

// RAN Paging Request is procedure 79 of Rel-18, sent with criticality ignore.
TEST(NgapEnvelope, DescribesAnUnknownProcedure) {
  const Octets octets = vector_octets("ran_paging_request_unknown_procedure");
  EXPECT_EQ(decode_error(octets), Errc::unsupported);
  const auto envelope = read_ngap_envelope(octets);
  ASSERT_TRUE(envelope) << envelope.error().message;
  EXPECT_EQ(envelope.value().procedure_code, 79);
  EXPECT_EQ(envelope.value().triggering_message, ngap_TriggeringMessage_initiating_message);
  EXPECT_EQ(envelope.value().procedure_criticality, ngap_Criticality_ignore);
}

TEST(NgapEnvelope, ReadsEveryTypeAndCriticality) {
  const std::array types = {kInitiating, kSuccessful, kUnsuccessful};
  const std::array criticalities = {kReject, kIgnore, kNotify};
  for (size_t type = 0; type < types.size(); ++type) {
    for (size_t criticality = 0; criticality < criticalities.size(); ++criticality) {
      const Octets octets = pdu(types.at(type), 255, criticalities.at(criticality), kNoIes);
      EXPECT_EQ(decode_error(octets), Errc::unsupported);
      const auto envelope = read_ngap_envelope(octets);
      ASSERT_TRUE(envelope) << envelope.error().message;
      EXPECT_EQ(envelope.value().procedure_code, 255);
      EXPECT_EQ(envelope.value().triggering_message, static_cast<long>(type));
      EXPECT_EQ(envelope.value().procedure_criticality, static_cast<long>(criticality));
    }
  }
}

// Paging (24) has no outcome; NG Setup (21) has all three messages (TS 38.413 V17.15.0 9.4.3).
TEST(NgapEnvelope, KnowsWhichOutcomesAProcedureHas) {
  EXPECT_FALSE(is_unknown_ngap_procedure(pdu(kInitiating, 24, kIgnore, kNoIes)));
  EXPECT_TRUE(is_unknown_ngap_procedure(pdu(kSuccessful, 24, kIgnore, kNoIes)));
  EXPECT_TRUE(is_unknown_ngap_procedure(pdu(kUnsuccessful, 24, kIgnore, kNoIes)));
  for (const uint8_t type : {kInitiating, kSuccessful, kUnsuccessful}) {
    EXPECT_FALSE(is_unknown_ngap_procedure(pdu(type, 21, kReject, kNoIes)));
  }
  EXPECT_EQ(decode_error(pdu(kUnsuccessful, 24, kIgnore, kNoIes)), Errc::unsupported);
}

TEST(NgapEnvelope, DamagedMessagesAreNotUnknownProcedures) {
  // A known procedure whose message is cut off inside.
  EXPECT_EQ(decode_error(pdu(kInitiating, 21, kReject, {0x00, 0x00, 0x04, 0x00})),
            Errc::parse_error);
  // An unknown procedure that is cut off, or followed by more.
  Octets octets = pdu(kInitiating, 255, kReject, kNoIes);
  for (size_t size = 0; size < octets.size(); ++size) {
    const auto part = std::span<const uint8_t>(octets).first(size);
    EXPECT_EQ(decode_error(part), Errc::parse_error) << size;
    EXPECT_FALSE(read_ngap_envelope(part)) << size;
  }
  octets.push_back(0);
  EXPECT_EQ(decode_error(octets), Errc::parse_error);
  // Extension bit of the CHOICE, index 3 of three alternatives, value 3 of three criticalities.
  for (const auto& [type, criticality] :
       {std::pair<uint8_t, uint8_t>{0x80, kReject}, {0x60, kReject}, {kInitiating, 0xc0}}) {
    const Octets invalid = pdu(type, 255, criticality, kNoIes);
    EXPECT_EQ(decode_error(invalid), Errc::parse_error);
    const auto envelope = read_ngap_envelope(invalid);
    ASSERT_FALSE(envelope);
    EXPECT_EQ(envelope.error().code, Errc::parse_error);
  }
}

// Length determinants of X.691 (02/2021) 11.9.3.6 to 11.9.3.8.
TEST(NgapEnvelope, ReadsEveryFormOfTheLength) {
  const auto message = [](std::initializer_list<uint8_t> length, size_t size,
                          std::initializer_list<uint8_t> last = {}, size_t rest = 0) {
    Octets octets = {kInitiating, 255, kNotify};
    octets.insert(octets.end(), length);
    octets.insert(octets.end(), size, 0);
    octets.insert(octets.end(), last);
    octets.insert(octets.end(), rest, 0);
    return octets;
  };
  EXPECT_TRUE(read_ngap_envelope(message({0x7f}, 127)));
  EXPECT_TRUE(read_ngap_envelope(message({0x80, 0x80}, 128)));
  EXPECT_TRUE(read_ngap_envelope(message({0xbf, 0xff}, 16383)));
  EXPECT_TRUE(read_ngap_envelope(message({0xc1}, 16384, {0x00})));
  EXPECT_TRUE(read_ngap_envelope(message({0xc4}, 65536, {0x85, 0x00}, 1280)));
  EXPECT_FALSE(read_ngap_envelope(message({0xc1}, 16384)));
  EXPECT_FALSE(read_ngap_envelope(message({0xc0}, 0, {0x00})));
  EXPECT_FALSE(read_ngap_envelope(message({0xc5}, 81920, {0x00})));
  EXPECT_FALSE(read_ngap_envelope(message({0x80}, 0)));
  EXPECT_FALSE(read_ngap_envelope(message({0x80, 0x80}, 127)));
}

}  // namespace
}  // namespace gstack::asn1
