// The limits of TS 38.104 V17.23.0 8.3 on the channel of the loopback radio, src/radio/loopback/
// fading: tapped delay lines on the sample raster with the Doppler spectrum of TS 38.104 G.2, a
// second implementation beside the one of pucch_simulation.h.

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <numbers>
#include <random>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include "common/result.h"
#include "common/time/slot_point.h"
#include "common/types.h"
#include "radio/loopback/channel.h"
#include "radio/loopback/fading.h"
#include "radio/loopback/fading/tdl.h"
#include "tests/phy/pucch/pucch_simulation.h"

namespace gstack::phy {
namespace {

constexpr uint32_t kSampleRateHz = 46'080'000;
constexpr size_t kSymbolSamples = 1536 + 108;  // phy.md 1.2
constexpr size_t kRb = 51;

// Adds what one antenna receives of a transmission through a new channel.
void add_received(std::span<const test::SymbolElements> sent, double snr_db, uint64_t key,
                  size_t antenna, ResourceGrid& grid) {
  const Result<std::unique_ptr<radio::Fading>> made =
      radio::make_fading(static_cast<uint8_t>(radio::TdlProfile::tdlc300), 100, kSampleRateHz, key);
  if (!made) {
    throw std::runtime_error(made.error().message);
  }
  const radio::Fading& fading = *made.value();
  std::vector<cs16> gains(fading.tap_delays().size());
  const double amplitude = std::pow(10, snr_db / 20) / 4096;
  for (const test::SymbolElements& elements : sent) {
    // The filter in the middle of the symbol.
    const auto middle =
        static_cast<SampleTime>(elements.symbol * kSymbolSamples + kSymbolSamples / 2);
    fading.gains(middle / radio::kBlockSamples * radio::kBlockSamples, gains);
    const std::span<cf32> to =
        grid.symbol(antenna, elements.symbol).subspan(elements.first_crb * kSubcarriersPerRb);
    for (size_t k = 0; k < elements.values.size(); ++k) {
      // Around the middle of the carrier, where the interpolation of the taps is exact.
      const double subcarrier = static_cast<double>(elements.first_crb * kSubcarriersPerRb + k) -
                                static_cast<double>(kRb * kSubcarriersPerRb) / 2;
      test::cf64 h{};
      for (size_t tap = 0; tap < gains.size(); ++tap) {
        // The delay that every profile has on top is no property of the channel.
        const double delay = static_cast<double>(fading.tap_delays()[tap]) -
                             static_cast<double>(radio::kFadingDelay);
        h += test::cf64(gains[tap].i, gains[tap].q) *
             std::polar(1.0, -2 * std::numbers::pi * test::kSubcarrierHz * subcarrier * delay /
                                 kSampleRateHz);
      }
      to[k] += cf32(amplitude * h * test::cf64(elements.values[k]));
    }
  }
}

struct Case {
  const char* name;
  PucchPdu pdu;
  double snr_db;
  int fixed_harq;
};
class PucchOnLoopbackFading : public testing::TestWithParam<Case> {};
constexpr const auto case_name = [](const auto& info) { return std::string(info.param.name); };
INSTANTIATE_TEST_SUITE_P(Ts38104, PucchOnLoopbackFading,
                         testing::Values(Case{"f0_1_symbol", test::format0_pdu(1, 1), 9.8, 1},
                                         Case{"f0_2_symbols", test::format0_pdu(2, 1), 3.6, 1},
                                         Case{"f1", test::format1_pdu(2), -4.4, -1},
                                         Case{"f2_4_bits", test::format2_pdu(4, 1, 4), 5.6, -1},
                                         Case{"f2_22_bits", test::format2_pdu(9, 2, 22), 1.1, -1}),
                         case_name);

// ACK missed detection or, for 22 bits, UCI BLER: at most 1 %, 2 RX, 20 MHz.
TEST_P(PucchOnLoopbackFading, HoldsTheLimit) {
  const Case& c = GetParam();
  constexpr int kTrials = 4'000;
  std::mt19937_64 random(5);
  std::normal_distribution<float> noise(0, std::numbers::sqrt2_v<float> / 2);
  const test::User user{.pdu = c.pdu, .snr_db = c.snr_db, .fixed_harq = c.fixed_harq};
  test::Tally tally;
  uint64_t key = 1;
  ResourceGrid grid(2, kRb);
  for (int trial = 0; trial < kTrials; ++trial) {
    const test::Uci uci = test::random_uci(user, random);
    const std::vector<test::SymbolElements> sent = test::transmit(c.pdu, 8, uci);
    for (size_t a = 0; a < 2; ++a) {
      for (const test::SymbolElements& elements : sent) {
        for (cf32& value :
             grid.symbol(a, elements.symbol)
                 .subspan(elements.first_crb * kSubcarriersPerRb, elements.values.size())) {
          const float re = noise(random);
          value = {re, noise(random)};
        }
      }
      add_received(sent, c.snr_db, key++, a, grid);
    }
    PucchReceiver& receiver = test::shared_receiver();
    receiver.start(grid, 0, {0, 0, 8}, {&c.pdu, 1});
    test::count(user, uci, receiver.receive(0), tally);
  }
  const double rate = c.pdu.harq_bits > 4 ? tally.bler() : tally.missed_ack_rate();
  std::printf("%-14s at %5.1f dB: %.4f\n", c.name, c.snr_db, rate);
  EXPECT_LE(rate, 0.01);
}

}  // namespace
}  // namespace gstack::phy
