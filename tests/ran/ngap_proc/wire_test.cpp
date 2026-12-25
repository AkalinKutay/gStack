// The hand-made messages against those of pycrate in tests/vectors/ngap (gen_vectors.py there).

#include <gtest/gtest.h>

#include <charconv>
#include <fstream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>

#include "tests/ran/ngap_proc/support.h"

namespace gstack::ran::ngap::test {
namespace {

std::map<std::string, Octets> read_vectors(const std::string& file) {
  std::ifstream in(std::string(GSTACK_VECTORS_DIR) + "/ngap/" + file);
  std::map<std::string, Octets> vectors;
  for (std::string line; std::getline(in, line);) {
    std::istringstream words(line);
    std::string name, hex;
    words >> name >> hex;
    Octets octets;
    for (size_t i = 0; i + 1 < hex.size(); i += 2) {
      uint8_t octet = 0;
      std::from_chars(hex.data() + i, hex.data() + i + 2, octet, 16);
      octets.push_back(octet);
    }
    vectors[name] = octets;
  }
  if (vectors.empty()) throw std::runtime_error(file + ": missing or empty");
  return vectors;
}

Octets value(const std::map<std::string, Octets>& vectors, const std::string& name, unsigned id) {
  Octets found = parse(vectors.at(name)).value_or(Pdu{}).value(id);
  if (found.empty()) throw std::runtime_error(name + ": no such IE");
  return found;
}

TEST(NgapWire, EnvelopeOfEveryVector) {
  for (const char* file : {"downlink.txt", "uplink.txt"}) {
    for (const auto& [name, octets] : read_vectors(file)) {
      const std::optional<Pdu> pdu = parse(octets);
      ASSERT_TRUE(pdu) << name;
      EXPECT_EQ(build(*pdu), octets) << name;
    }
  }
}

TEST(NgapWire, DownlinkValues) {
  const auto vectors = read_vectors("downlink.txt");
  const auto ies = [&](const char* name, unsigned id) { return value(vectors, name, id); };
  EXPECT_EQ(ies("DownlinkNASTransport", ie::kAmfUeId), amf_id((uint64_t{1} << 40) - 1));
  EXPECT_EQ(ies("DownlinkNASTransport", ie::kRanUeId), ran_id(0xFFFFFFFF));
  EXPECT_EQ(ies("DownlinkNASTransport", ie::kNasPdu), nas({0x7E, 0x00, 0x56}));
  EXPECT_EQ(ies("DownlinkNASTransport", ie::kUeAmbr), ambr(3'000'000'000, 4'000'000'000'000));
  EXPECT_EQ(ies("DownlinkNASTransport", ie::kUeCapability), nas({4, 5}));
  EXPECT_EQ(ies("DownlinkNASTransport", ie::kCapabilityWanted), enumerated(0, 0));
  EXPECT_EQ(ies("NGReset", ie::kResetType), reset_part({{5, 6}, {7, {}}, {{}, 8}, {{}, {}}}));
  EXPECT_EQ(ies("NGResetAcknowledge", ie::kConnections),
            connections({{5, 6}, {7, {}}, {{}, 8}, {{}, {}}}));
  EXPECT_EQ(ies("ng_reset_all", ie::kResetType), reset_all());
  EXPECT_EQ(ies("NGSetupFailure", ie::kCause), cause(kUnknownPlmn));
  EXPECT_EQ(ies("NGSetupFailure", ie::kTimeToWait), enumerated(4, 3));
  EXPECT_EQ(ies("NGSetupFailure", ie::kDiagnostics),
            diagnostics({21, 0, 0, {{2, 82, 0}, {0, 102, 1}}}));
  EXPECT_EQ(ies("ErrorIndication", ie::kCause), cause(kSemantic));
  EXPECT_EQ(ies("UEContextReleaseCommand", ie::kCause), cause(kNasNormalRelease));
  EXPECT_EQ(ies("release_command_twice", ie::kSessionsRelease).size(), 13U);
}

TEST(NgapWire, UplinkValues) {
  const auto vectors = read_vectors("uplink.txt");
  const auto ies = [&](const char* name, unsigned id) { return value(vectors, name, id); };
  EXPECT_EQ(ies("ue_context_release_request", ie::kCause), cause(kUserInactivity));
  EXPECT_EQ(ies("ue_context_release_request", ie::kSessionsInReleaseRequest),
            session_ids({1, 255}));
  EXPECT_EQ(ies("ue_context_release_complete", ie::kSessionsInReleaseComplete),
            session_ids({1, 255}));
  EXPECT_EQ(ies("ng_reset_part", ie::kResetType), reset_part({{5, 6}, {7, {}}, {{}, 8}, {{}, {}}}));
  EXPECT_EQ(ies("initial_ue_message", ie::kRanUeId), ran_id(0));
  EXPECT_EQ(ies("initial_ue_message", ie::kEstablishmentCause), enumerated(3, 4));
}

}  // namespace
}  // namespace gstack::ran::ngap::test
