#pragma once

#include <gtest/gtest.h>

#include <array>
#include <optional>
#include <string>
#include <vector>

#include "ran/rrc/cell/cell_config.h"
#include "ran/rrc/codec/messages.h"

namespace gstack::ran::rrc::test {

// Octets of one line of tests/vectors/rrc/<file>, encoded by pycrate (gen_vectors.py).
Bytes vector_octets(const std::string& file, const std::string& name);
inline Bytes downlink(const std::string& name) { return vector_octets("downlink.txt", name); }
inline Bytes uplink(const std::string& name) { return vector_octets("uplink.txt", name); }

inline void expect_octets(const Result<Bytes>& encoded, const Bytes& expected) {
  ASSERT_TRUE(encoded) << encoded.error().message;
  EXPECT_EQ(encoded.value(), expected);
}
// The message must not be sent, and the text names the field at fault.
inline void expect_refused(const Result<Bytes>& encoded, const std::string& field) {
  ASSERT_FALSE(encoded) << "no fault about " << field;
  EXPECT_EQ(encoded.error().code, Errc::invalid_argument);
  EXPECT_NE(encoded.error().message.find(field), std::string::npos) << encoded.error().message;
}

inline constexpr std::array<uint16_t, 2> kBandwidthsMhz{20, 40};

// The example cell of ran-protocols.md 6.1
CellConfig make_test_cell(uint16_t bandwidth_mhz);

// The UE of gen_vectors.py: PUCCH index 13 of ran-protocols.md 2.13, only SRB1.
UeL2Config make_test_ue(const CellConfig& cell);

LogicalChannelConfig srb(Lcid lcid);
LogicalChannelConfig data_channel(DrbId drb);   // 5QI 9: AM
LogicalChannelConfig voice_channel(DrbId drb);  // 5QI 1: UM
DrbConfig data_drb(DrbId drb, PduSessionId session, uint64_t qfi_mask, bool default_drb);
DrbConfig voice_drb(DrbId drb, PduSessionId session, Qfi qfi);

// Two configurations of a UE and the message between them.
struct Change {
  explicit Change(const CellConfig& of)
      : cell(of), l2_before(make_test_ue(of)), l2_after(l2_before) {}

  // Both ends: SRB2 and the default DRB 1 of session 1 with flow 9, 256QAM
  void connect();
  Reconfiguration message(uint8_t transaction = 0) const;
  Result<Bytes> encode(uint8_t transaction = 0) const;

  CellConfig cell;
  UeL2Config l2_before, l2_after;
  std::vector<DrbConfig> drbs_before, drbs_after;
  Reconfiguration::Occasion occasion = Reconfiguration::Occasion::Regular;
  std::optional<KeyRefresh> refresh;
  std::vector<Bytes> nas;
};

}  // namespace gstack::ran::rrc::test
