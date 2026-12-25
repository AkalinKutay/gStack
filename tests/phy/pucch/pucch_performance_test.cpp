// The limits of TS 38.104 V17.23.0 8.3 (phy.md 8.4), counted over many PUCCHs with fixed seeds. The
// signals come from the transmitter that pucch_vectors_test.cpp compares with the reference model.

#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>

#include "tests/common/rt_guard/require.h"
#include "tests/phy/pucch/pucch_simulation.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::phy {
namespace {

using test::Scenario;
using test::simulate;
using test::Tally;

constexpr const auto case_name = [](const auto& info) { return std::string(info.param.name); };

// What phy.md 8.4 wants to have in hand at every limit of the standard.
constexpr double kReserveDb = 0.5;

// --- TS 38.104 V17.23.0 Tables 8.3.2.2-2, 8.3.3.1.2-2, 8.3.3.2.2-2, 8.3.4.1.2-2, 8.3.4.2.2-2 ----
// 30 kHz, TDLC300-100, 2 RX.

enum class Measure { MissedAck, NackToAck, Bler };
struct Requirement {
  const char* name;
  PucchPdu pdu;
  Measure measure;
  double snr_db, max_rate;
  int trials;
  double one_rx;  // the same rate with one antenna, as phy.md 8.4 records it
  int fixed_harq = -1;
};

class PucchRequirement : public testing::TestWithParam<Requirement> {};
INSTANTIATE_TEST_SUITE_P(
    Ts38104, PucchRequirement,
    testing::Values(Requirement{"f0_1_symbol_20mhz", test::format0_pdu(1, 1), Measure::MissedAck,
                                9.8, 0.01, 20'000, 0.056, 1},
                    Requirement{"f0_1_symbol_40mhz", test::format0_pdu(1, 1, 0, 106),
                                Measure::MissedAck, 9.5, 0.01, 20'000, 0.061, 1},
                    Requirement{"f0_2_symbols_20mhz", test::format0_pdu(2, 1), Measure::MissedAck,
                                3.6, 0.01, 20'000, 0.048, 1},
                    Requirement{"f0_2_symbols_40mhz", test::format0_pdu(2, 1, 0, 106),
                                Measure::MissedAck, 3.8, 0.01, 20'000, 0.043, 1},
                    Requirement{"f1_nack_to_ack_20mhz", test::format1_pdu(2), Measure::NackToAck,
                                -3.3, 0.001, 30'000, 0.0048},
                    Requirement{"f1_nack_to_ack_40mhz", test::format1_pdu(2, 14, true, 106),
                                Measure::NackToAck, -3.9, 0.001, 30'000, 0.0045},
                    Requirement{"f1_missed_ack_20mhz", test::format1_pdu(2), Measure::MissedAck,
                                -4.4, 0.01, 20'000, 0.039},
                    Requirement{"f1_missed_ack_40mhz", test::format1_pdu(2, 14, true, 106),
                                Measure::MissedAck, -4.4, 0.01, 20'000, 0.043},
                    Requirement{"f2_4_bits_20mhz", test::format2_pdu(4, 1, 4), Measure::MissedAck,
                                5.6, 0.01, 20'000, 0.052},
                    Requirement{"f2_4_bits_40mhz", test::format2_pdu(4, 1, 4, 0, true, 106),
                                Measure::MissedAck, 5.5, 0.01, 20'000, 0.053},
                    Requirement{"f2_22_bits_20mhz", test::format2_pdu(9, 2, 22), Measure::Bler, 1.1,
                                0.01, 10'000, 0.049},
                    Requirement{"f2_22_bits_40mhz", test::format2_pdu(9, 2, 22, 0, true, 106),
                                Measure::Bler, 0.4, 0.01, 10'000, 0.033}),
    case_name);

TEST_P(PucchRequirement, HoldsWithReserve) {
  const Requirement& r = GetParam();
  Scenario scenario;
  scenario.n_rb = r.pdu.bwp_size;
  scenario.users.push_back(
      {.pdu = r.pdu, .snr_db = r.snr_db - kReserveDb, .fixed_harq = r.fixed_harq});
  const Tally tally = simulate(scenario, r.trials, 1)[0];
  const auto rate_of = [&](const Tally& t) {
    return r.measure == Measure::MissedAck   ? t.missed_ack_rate()
           : r.measure == Measure::NackToAck ? t.nack_to_ack_rate()
                                             : t.bler();
  };
  const double rate = rate_of(tally);
  std::printf("%-22s limit %5.1f dB, %.4f; at %5.1f dB: %.5f\n", r.name, r.snr_db, r.max_rate,
              r.snr_db - kReserveDb, rate);
  EXPECT_LE(rate, r.max_rate);

  // One antenna, as in the cell. The standard has no limit, but it must not get worse than it was,
  // by five standard deviations of the count.
  scenario.n_rx = 1;
  scenario.users[0].snr_db = r.snr_db;
  const Tally one = simulate(scenario, r.trials / 4, 2)[0];
  const double one_rate = rate_of(one);
  const int n = r.measure == Measure::MissedAck   ? one.ack_bits
                : r.measure == Measure::NackToAck ? one.nack_bits
                                                  : one.sent;
  EXPECT_LE(one_rate, r.one_rx + 5 * std::sqrt(r.one_rx / n));
  std::printf("%-22s 1 RX at %5.1f dB: missed ACK %.4f, NACK to ACK %.5f, lost %.4f\n", r.name,
              r.snr_db, one.missed_ack_rate(), one.nack_to_ack_rate(), one.bler());
}

}  // namespace
}  // namespace gstack::phy
