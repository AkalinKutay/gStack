// What noise makes of requests to silent UEs: TS 38.104 V17.23.0 8.3.1, phy.md 3.4.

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

// Up to 11 bits the rate is a union bound over the codewords and over the delay windows, which are
// not independent: with 2^10 directions in 32 dimensions it is about twice the real one.
constexpr double kShortCode = 0.5;
struct Silence {
  const char* name;
  PucchPdu pdu;
  double present;      // the rate that the thresholds are made for; an upper bound
  double least = 0.8;  // part of it that remains, so that no sensitivity is given away
};
class PucchSilence : public testing::TestWithParam<Silence> {};
INSTANTIATE_TEST_SUITE_P(
    Phy, PucchSilence,
    testing::Values(
        Silence{"f0_1_symbol_sr", test::format0_pdu(1, 0, 1), 0.01},
        Silence{"f0_1_symbol_1_bit", test::format0_pdu(1, 1), 0.01},
        Silence{"f0_1_symbol_2_bits_sr", test::format0_pdu(1, 2, 1), 0.01},
        Silence{"f0_2_symbols_sr", test::format0_pdu(2, 0, 1), 0.01},
        Silence{"f0_2_symbols_1_bit_sr", test::format0_pdu(2, 1, 1), 0.01},
        Silence{"f0_2_symbols_2_bits", test::format0_pdu(2, 2), 0.01},
        Silence{"f1_4_symbols_2_bits", test::format1_pdu(2, 4), 0.01},
        Silence{"f1_14_symbols_sr", test::format1_pdu(0), 0.01},
        Silence{"f1_14_symbols_2_bits", test::format1_pdu(2), 0.01},
        Silence{"f1_14_symbols_1_bit_1_hop", test::format1_pdu(1, 14, false), 0.01},
        Silence{"f2_3_bits_1_rb_1_symbol", test::format2_pdu(1, 1, 3), 0.01, kShortCode},
        Silence{"f2_4_bits_1_rb", test::format2_pdu(1, 2, 4), 0.01, kShortCode},
        Silence{"f2_9_bits_2_rb", test::format2_pdu(2, 2, 9), 0.01, kShortCode},
        Silence{"f2_9_bits_2_rb_1_hop", test::format2_pdu(2, 2, 9, 0, false), 0.01, kShortCode},
        Silence{"f2_11_bits_1_rb", test::format2_pdu(1, 2, 11), 0.01, kShortCode},
        Silence{"f2_11_bits_16_rb", test::format2_pdu(16, 2, 11), 0.01, kShortCode},
        Silence{"f2_14_bits_2_rb", test::format2_pdu(2, 2, 14), 0.05},
        Silence{"f2_19_bits_2_rb", test::format2_pdu(2, 2, 19), 0.05},
        Silence{"f2_22_bits_9_rb", test::format2_pdu(9, 2, 22), 0.05}),
    case_name);

// TS 38.104 V17.23.0 8.3.1.2: at most 1 % of the HARQ-ACK bits of a silent UE become ACKs. The
// thresholds aim at half of that.
TEST_P(PucchSilence, NoiseIsRarelyAnAck) {
  const Silence& s = GetParam();
  for (const size_t n_rx : std::array<size_t, 2>{1, 2}) {
    Scenario scenario;
    scenario.n_rx = n_rx;
    scenario.users.push_back({.pdu = s.pdu, .silent = true});
    constexpr int kTrials = 20'000;
    const Tally tally = simulate(scenario, kTrials, 3 + n_rx)[0];
    std::printf("%-26s %zu RX: present %.4f of %.2f, DTX to ACK %.4f\n", s.name, n_rx,
                tally.present_rate(), s.present, tally.dtx_to_ack_rate());
    // Five standard deviations of the count.
    const double sigma = std::sqrt(s.present / kTrials);
    EXPECT_LE(tally.present_rate(), s.present + 5 * sigma);
    EXPECT_GE(tally.present_rate(), s.least * s.present - 5 * sigma);
    EXPECT_LE(tally.dtx_to_ack_rate(), 0.01);
  }
}

}  // namespace
}  // namespace gstack::phy
