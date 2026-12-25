// The loss of loss_test.cpp on the channel of the loopback radio, src/radio/loopback/fading: tapped
// delay lines on the sample raster with the Doppler spectrum of TS 38.104 V17.23.0 G.2.

#include "radio/loopback/fading.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <random>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "common/result.h"
#include "common/time/slot_point.h"
#include "common/types.h"
#include "radio/loopback/channel.h"
#include "radio/loopback/fading/tdl.h"
#include "tests/phy/channel_estimator/loss.h"
#include "tests/phy/channel_estimator/signals.h"
#include "tests/phy/channel_estimator/uplink_channel.h"

namespace gstack::phy {
namespace {

constexpr uint32_t kSampleRateHz = 46'080'000;
constexpr size_t kSymbolSamples = 1536 + 108;  // phy.md 1.2

// The response of the filter at the middle of each OFDM symbol of the slot that begins at start.
test::Response response_of(const radio::Fading& fading, SampleTime start, size_t n_subcarriers) {
  std::vector<cs16> gains(fading.tap_delays().size());
  std::vector<test::cf64> h(kSymbolsPerSlot * n_subcarriers);
  for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
    const auto middle = static_cast<SampleTime>(l * kSymbolSamples + kSymbolSamples / 2);
    fading.gains((start + middle) / radio::kBlockSamples * radio::kBlockSamples, gains);
    for (size_t tap = 0; tap < gains.size(); ++tap) {
      // The delay that every profile has on top is no property of the channel.
      const double delay =
          static_cast<double>(fading.tap_delays()[tap]) - static_cast<double>(radio::kFadingDelay);
      const double turn = -2 * test::kPi * test::kSubcarrierHz * delay / kSampleRateHz;
      for (size_t k = 0; k < n_subcarriers; ++k) {
        // Around the middle of the carrier, where the interpolation of the taps is exact.
        const double subcarrier = static_cast<double>(k) - static_cast<double>(n_subcarriers) / 2;
        h[l * n_subcarriers + k] +=
            test::cf64(gains[tap].i, gains[tap].q) / 4096.0 * std::polar(1.0, turn * subcarrier);
      }
    }
  }
  return {n_subcarriers, std::move(h)};
}

struct Case {
  const char* name;
  radio::TdlProfile profile;
  float doppler_hz;
  uint16_t n_rb;
  uint8_t qam_order;
  double snr_db, max_loss_db;
};

class FadingLoss : public testing::TestWithParam<Case> {};
constexpr const auto case_name = [](const auto& info) { return std::string(info.param.name); };
INSTANTIATE_TEST_SUITE_P(
    Phy, FadingLoss,
    testing::Values(Case{"tdla30_10_a5_12", radio::TdlProfile::tdla30, 10, 51, 6, 12.5, 0.15},
                    Case{"tdlb100_400_a3_12", radio::TdlProfile::tdlb100, 400, 51, 2, -2.9, 0.4},
                    Case{"tdlc300_100_a4_12", radio::TdlProfile::tdlc300, 100, 51, 4, 10.2, 0.4},
                    Case{"tdla30_10_a9_4", radio::TdlProfile::tdla30, 10, 106, 8, 19.9, 0.15}),
    case_name);

TEST_P(FadingLoss, StaysBelowTheLimit) {
  const Case& c = GetParam();
  static ChannelEstimator estimator(106);
  uint64_t key = 1;
  const test::ChannelSource source = [&](size_t n_antennas, size_t n_subcarriers,
                                         std::mt19937_64&) {
    std::vector<test::Response> responses;
    for (size_t a = 0; a < n_antennas; ++a) {
      Result<std::unique_ptr<radio::Fading>> fading =
          radio::make_fading(static_cast<uint8_t>(c.profile), c.doppler_hz, kSampleRateHz, key++);
      if (!fading) {
        throw std::runtime_error(fading.error().message);
      }
      responses.push_back(response_of(*fading.value(), 0, n_subcarriers));
    }
    return responses;
  };
  const test::Loss loss = test::measure_loss(estimator, test::pusch_signal(c.n_rb, test::kDmrsPos1),
                                             c.qam_order, c.snr_db, 2, source, 100, 1);
  std::printf("%s: %.2f dB at %.1f dB, %.3f bit per bit\n", c.name, loss.db, c.snr_db,
              loss.information);
  EXPECT_LT(loss.db, c.max_loss_db);
  EXPECT_GT(loss.db, 0);
}

}  // namespace
}  // namespace gstack::phy
