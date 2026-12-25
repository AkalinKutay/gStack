#include "tests/ran/rlc/um_auditor.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <optional>
#include <vector>

// The UM entity is not in this directory; its tests use the auditor. Here the auditor itself is
// held against steps of TS 38.322 V17.4.0 5.2.2 that are worked out by hand.
namespace gstack::ran {
namespace {

using Bytes = std::vector<uint8_t>;

void expect(const UmAuditor& um, uint32_t reassembly, uint32_t highest,
            std::optional<uint32_t> trigger, const char* step) {
  const UmAuditor::State state = um.state();
  EXPECT_EQ(state.rx_next_reassembly, reassembly) << step;
  EXPECT_EQ(state.rx_next_highest, highest) << step;
  EXPECT_EQ(state.reassembly_running, trigger.has_value()) << step;
  if (trigger) {
    EXPECT_EQ(state.rx_timer_trigger, *trigger) << step;
  }
}

TEST(UmAuditor, ReceivesWithSixBitSn) {
  UmAuditor um(6, 10);
  EXPECT_EQ(um.receive(Bytes{0x00, 7, 8}, 0), (Bytes{7, 8}));
  expect(um, 0, 0, std::nullopt, "a complete SDU changes nothing");
  EXPECT_FALSE(um.receive(Bytes{0x40, 1, 2}, 0));
  expect(um, 0, 1, std::nullopt, "first segment of 0: no gap");
  EXPECT_EQ(um.receive(Bytes{0x80, 0, 2, 3}, 0), (Bytes{1, 2, 3}));
  expect(um, 1, 1, std::nullopt, "0 is complete");
  EXPECT_FALSE(um.receive(Bytes{0x80, 0, 2, 3}, 0));
  expect(um, 1, 1, std::nullopt, "before RX_Next_Reassembly");
  EXPECT_FALSE(um.receive(Bytes{0x82, 0, 1, 5}, 0));
  expect(um, 1, 3, 3, "last segment of 2");
  EXPECT_EQ(um.receive(Bytes{0x42, 4}, 5), (Bytes{4, 5}));
  expect(um, 1, 3, 3, "1 is still missing");
  um.tick(19);
  expect(um, 1, 3, 3, "before the expiry");
  um.tick(20);
  expect(um, 3, 3, std::nullopt, "10 ms: 1 is given up, 2 was delivered");
}

TEST(UmAuditor, WindowMovesForward) {
  UmAuditor um(6, 10);
  EXPECT_FALSE(um.receive(Bytes{0x40, 1}, 0));
  EXPECT_FALSE(um.receive(Bytes{0x40 | 31, 1}, 0));
  expect(um, 0, 32, 32, "0 is at the lower edge");
  EXPECT_FALSE(um.receive(Bytes{0x40 | 32, 1}, 1));
  expect(um, 1, 33, 32, "0 has left the window");
  EXPECT_FALSE(um.receive(Bytes{0x80, 0, 1, 2}, 1)) << "SN 0 is outside: 64 is meant";
  expect(um, 33, 1, 1, "32 - 1 = 31 before 1 is 33");
}

TEST(UmAuditor, SendsWithTwelveBitSn) {
  UmAuditor um(12, 10);
  um.push({1, 2, 3});
  um.push({4, 5, 6});
  um.push({7, 8, 9, 10, 11});
  um.check_sent(Bytes{0x00, 1, 2, 3}, 10);
  EXPECT_EQ(um.state().tx_next, 0U) << "no SN in the PDU of a complete SDU";
  um.check_sent(Bytes{0x40, 0x00, 4}, 3);
  um.check_sent(Bytes{0x80, 0x00, 0, 1, 5, 6}, 10);
  EXPECT_EQ(um.state().tx_next, 1U);
  um.check_sent(Bytes{0x40, 0x01, 7}, 3);
  um.check_sent(Bytes{0xC0, 0x01, 0, 1, 8, 9}, 6);
  um.check_sent(Bytes{0x80, 0x01, 0, 3, 10, 11}, 6);
  EXPECT_EQ(um.state().tx_next, 2U);
}

}  // namespace
}  // namespace gstack::ran
