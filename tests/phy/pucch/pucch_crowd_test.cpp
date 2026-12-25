// What timing errors, frequency offsets and other UEs in the same resource blocks cost.

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "tests/common/rt_guard/require.h"
#include "tests/phy/pucch/pucch_simulation.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::phy {
namespace {

using test::Scenario;
using test::simulate;
using test::Tally;

constexpr const auto case_name = [](const auto& info) { return std::string(info.param.name); };

// --- Timing and frequency ------------------------------------------------------------------------

// Half of the cyclic prefix, 1.17 us, is what the FFT window allows to either side (phy.md 3.1),
// and 380 Hz is the largest offset of a UE (phy.md 3.6).
struct Offset {
  const char* name;
  PucchPdu pdu;
  double snr_db;  // 3 dB above the limits of TS 38.104, or where the same rate is reached
};
class PucchOffset : public testing::TestWithParam<Offset> {};
INSTANTIATE_TEST_SUITE_P(Phy, PucchOffset,
                         testing::Values(Offset{"f0_1_symbol", test::format0_pdu(1, 1), 12.8},
                                         Offset{"f0_2_symbols", test::format0_pdu(2, 2), 6.6},
                                         Offset{"f1_2_hops", test::format1_pdu(2), -1.4},
                                         Offset{"f1_1_hop", test::format1_pdu(1, 14, false), 3},
                                         Offset{"f2_4_bits", test::format2_pdu(4, 1, 4), 8.6},
                                         Offset{"f2_9_bits_2_rb", test::format2_pdu(2, 2, 9), 9},
                                         Offset{"f2_9_bits_2_rb_1_hop",
                                                test::format2_pdu(2, 2, 9, 0, false), 12},
                                         Offset{"f2_22_bits", test::format2_pdu(9, 2, 22), 4.1}),
                         case_name);

TEST_P(PucchOffset, TheLimitsCostLessThanThreeDb) {
  const Offset& o = GetParam();
  for (const double delay_ns : {-1000.0, 0.0, 1000.0}) {
    for (const double cfo_hz : {-380.0, 380.0}) {
      Scenario scenario;
      scenario.users.push_back(
          {.pdu = o.pdu, .snr_db = o.snr_db, .delay_ns = delay_ns, .cfo_hz = cfo_hz});
      const Tally tally = simulate(scenario, 4'000, 9)[0];
      std::printf("%-22s %5.0f ns %4.0f Hz: missed ACK %.4f, lost %.4f, timing %5.0f ns\n", o.name,
                  delay_ns, cfo_hz, tally.missed_ack_rate(), tally.bler(),
                  tally.timing_sum / (tally.sent - tally.sent_dtx));
      EXPECT_LE(tally.missed_ack_rate(), 0.01);
      // The delays of the channel come on top: their mean is 243 ns.
      EXPECT_NEAR(tally.timing_sum / (tally.sent - tally.sent_dtx), delay_ns + 243, 150);
    }
  }
}

// --- Other UEs in the same resource blocks -------------------------------------------------------

struct Crowd {
  const char* name;
  std::vector<PucchPdu> pdus;  // the first one is the UE under test
  double snr_db;
  double others_db = 6;  // against the UE under test
  bool silent_only = false;
  size_t n_rx = 2;
};
PucchPdu at(PucchPdu pdu, uint8_t shift) {
  pdu.initial_cyclic_shift = shift;
  return pdu;
}
class PucchCrowd : public testing::TestWithParam<Crowd> {};
INSTANTIATE_TEST_SUITE_P(
    Phy, PucchCrowd,
    testing::Values(
        // ran-protocols.md 2.13: three SRs, and the common resources with one HARQ-ACK bit each.
        Crowd{"f0_3_sr",
              {at(test::format0_pdu(2, 0, 1), 0), at(test::format0_pdu(2, 0, 1), 4),
               at(test::format0_pdu(2, 0, 1), 8)},
              6.6},
        Crowd{"f0_3_ues_1_bit",
              {at(test::format0_pdu(2, 1), 0), at(test::format0_pdu(2, 1), 4),
               at(test::format0_pdu(2, 1), 8)},
              6.6},
        // UEs that are 15 dB stronger hide one that sends in 2 % of the slots, but what the delays
        // leave of them in its shifts must not pass for a signal.
        Crowd{"f0_3_ues_15_db",
              {at(test::format0_pdu(2, 1), 0), at(test::format0_pdu(2, 1), 4),
               at(test::format0_pdu(2, 1), 8)},
              6.6,
              15,
              true},
        // The cell has one antenna.
        Crowd{"f0_3_sr_1_rx",
              {at(test::format0_pdu(2, 0, 1), 0), at(test::format0_pdu(2, 0, 1), 4),
               at(test::format0_pdu(2, 0, 1), 8)},
              15,
              6,
              false,
              1},
        Crowd{"f0_3_ues_1_bit_1_rx",
              {at(test::format0_pdu(2, 1), 0), at(test::format0_pdu(2, 1), 4),
               at(test::format0_pdu(2, 1), 8)},
              15,
              6,
              false,
              1}),
    case_name);

// All UEs have timing errors of up to 400 ns and frequency offsets of up to 380 Hz against each
// other.
TEST_P(PucchCrowd, OthersDoNotDisturb) {
  const Crowd& crowd = GetParam();
  for (const bool silent : {false, true}) {
    if (crowd.silent_only && !silent) {
      continue;
    }
    Scenario scenario;
    scenario.n_rx = crowd.n_rx;
    for (size_t i = 0; i < crowd.pdus.size(); ++i) {
      const double sign = i % 2 == 0 ? 1 : -1;
      scenario.users.push_back({.pdu = crowd.pdus[i],
                                .snr_db = crowd.snr_db + (i == 0 ? 0 : crowd.others_db),
                                .delay_ns = 200 * sign,
                                .cfo_hz = i == 0 ? 0 : 380 * sign,
                                .silent = silent && i == 0});
    }
    const Tally tally = simulate(scenario, 4'000, 11)[0];
    const double missed = crowd.pdus[0].harq_bits != 0
                              ? tally.missed_ack_rate()
                              : Tally::rate(tally.sr_missed, tally.sr_positive);
    std::printf("%-22s %s: missed %.4f, NACK to ACK %.5f, present %.4f, DTX to ACK %.4f\n",
                crowd.name, silent ? "silent" : "sends ", missed, tally.nack_to_ack_rate(),
                tally.present_rate(), tally.dtx_to_ack_rate());
    EXPECT_LE(missed, 0.01);
    EXPECT_LE(tally.nack_to_ack_rate(), 0.001 + 5 * std::sqrt(0.001 / 4'000));
    EXPECT_LE(tally.dtx_to_ack_rate(), 0.01);
    EXPECT_LE(tally.present_rate(), 0.02);
  }
}

}  // namespace
}  // namespace gstack::phy
