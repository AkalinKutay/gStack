// What estimating the channel costs against knowing it, in dB of SNR, on the channels, bandwidths
// and SNRs of TS 38.104 V17.23.0 8.2.1 and 8.3.4 (phy.md 8.4), on AWGN, and for small allocations.
// Every case prints its loss.

#include "tests/phy/channel_estimator/loss.h"

#include <gtest/gtest.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <random>
#include <span>
#include <string>
#include <vector>

#include "tests/common/tsan_scaled.h"
#include "tests/phy/channel_estimator/signals.h"
#include "tests/phy/channel_estimator/uplink_channel.h"

namespace gstack::phy {
namespace {

using test::kTdlA30;
using test::kTdlB100;
using test::kTdlC300;

struct Case {
  const char* name;
  std::span<const test::Path> paths;
  double doppler_hz;
  UplinkSignal signal;
  uint8_t qam_order;
  double snr_db;
  size_t n_antennas;
  double max_loss_db;
  int n_slots;
};

test::ChannelSource source_of(const test::ChannelSpec& spec) {
  return [spec](size_t n_antennas, size_t n_subcarriers, std::mt19937_64& random) {
    std::vector<test::Response> responses;
    for (size_t a = 0; a < n_antennas; ++a) {
      responses.emplace_back(spec, n_subcarriers, random);
    }
    return responses;
  };
}

ChannelEstimator& estimator() {
  static ChannelEstimator instance(106);
  return instance;
}

std::vector<Case> cases() {
  using test::hopping_pusch_signal;
  using test::kDmrsPos1;
  using test::kDmrsPos2;
  using test::pusch_signal;
  return {
      // One antenna on AWGN: the SNR at which the modulation is in use.
      {"awgn_20mhz_qpsk", {}, 0, pusch_signal(51, kDmrsPos1), 2, -3, 1, 0.2, 60},
      {"awgn_20mhz_16qam", {}, 0, pusch_signal(51, kDmrsPos1), 4, 10, 1, 0.1, 40},
      {"awgn_20mhz_64qam", {}, 0, pusch_signal(51, kDmrsPos1), 6, 17, 1, 0.1, 40},
      {"awgn_40mhz_256qam", {}, 0, pusch_signal(106, kDmrsPos1), 8, 26, 1, 0.1, 20},
      // G-FR1-A3-12, A4-12, A5-12, A3-13, A9-4 at the SNR of Tables 8.2.1.2-5 and -6, two antennas.
      {"tdlb100_400_a3_12", kTdlB100, 400, pusch_signal(51, kDmrsPos1), 2, -2.9, 2, 0.4, 120},
      {"tdlc300_100_a4_12", kTdlC300, 100, pusch_signal(51, kDmrsPos1), 4, 10.2, 2, 0.4, 120},
      {"tdla30_10_a5_12", kTdlA30, 10, pusch_signal(51, kDmrsPos1), 6, 12.5, 2, 0.15, 120},
      {"tdlb100_400_a3_13", kTdlB100, 400, pusch_signal(106, kDmrsPos1), 2, -2.5, 2, 0.4, 60},
      {"tdla30_10_a9_4", kTdlA30, 10, pusch_signal(106, kDmrsPos1), 8, 19.9, 2, 0.15, 60},
      // One antenna, as in the cell.
      {"tdla30_10_256qam_1rx", kTdlA30, 10, pusch_signal(106, kDmrsPos1), 8, 30, 1, 0.25, 60},
      {"tdlc300_100_16qam_1rx", kTdlC300, 100, pusch_signal(51, kDmrsPos1), 4, 14, 1, 0.45, 120},
      {"tdlc300_100_64qam_1rx", kTdlC300, 100, pusch_signal(51, kDmrsPos1), 6, 20, 1, 0.45, 120},
      // The channel turns the phase between the DM-RS symbols more than the carrier does: taking
      // that for a frequency offset costs 0.41 and 1.44 dB.
      {"tdlb100_400_20rb_16qam", kTdlB100, 400, pusch_signal(20, kDmrsPos1), 4, 12, 1, 0.35, 600},
      {"tdlb100_400_20rb_64qam", kTdlB100, 400, pusch_signal(20, kDmrsPos1), 6, 20, 1, 1.0, 600},
      // Small allocations; Msg3 has two resource blocks.
      {"msg3_awgn", {}, 0, pusch_signal(2, kDmrsPos2), 2, -3, 1, 0.5, 2000},
      {"msg3_tdlc300", kTdlC300, 100, pusch_signal(2, kDmrsPos2), 2, 2, 2, 0.6, 2000},
      {"msg3_hopping_tdla30", kTdlA30, 10, hopping_pusch_signal(2, 47), 2, 2, 1, 0.7, 2000},
      {"one_rb_awgn", {}, 0, pusch_signal(1, kDmrsPos1), 2, 2, 1, 0.8, 4000},
      {"four_rb_tdlc300_64qam", kTdlC300, 100, pusch_signal(4, kDmrsPos1), 6, 20, 1, 0.8, 1500},
      // Few pilots, long delays and a high SNR: a receiver that knows the covariance of the channel
      // loses 0.6 dB.
      {"one_rb_tdlc300_64qam", kTdlC300, 100, pusch_signal(1, kDmrsPos1), 6, 20, 1, 1.8, 4000},
      {"two_rb_tdlc300_256qam", kTdlC300, 100, pusch_signal(2, kDmrsPos1), 8, 30, 1, 1.8, 2000},
  };
}

class EstimationLoss : public testing::TestWithParam<Case> {};
constexpr const auto case_name = [](const auto& info) { return std::string(info.param.name); };
INSTANTIATE_TEST_SUITE_P(Phy, EstimationLoss, testing::ValuesIn(cases()), case_name);

TEST_P(EstimationLoss, StaysBelowTheLimit) {
  const Case& c = GetParam();
  const test::Loss loss = test::measure_loss(
      estimator(), c.signal, c.qam_order, c.snr_db, c.n_antennas,
      source_of({.paths = c.paths, .doppler_hz = c.doppler_hz}), tsan_scaled(c.n_slots), 1);
  std::printf("%s: %.2f dB at %.1f dB, %.3f bit per bit\n", c.name, loss.db, c.snr_db,
              loss.information);
  EXPECT_LT(loss.db, c.max_loss_db);
  EXPECT_GT(loss.db, 0);
}

struct TimingCase {
  const char* name;
  std::span<const test::Path> paths;
  UplinkSignal signal;
  uint8_t qam_order;
  double snr_db;
  int n_slots;
  double max_more_db;  // at +-1 us
};

std::vector<TimingCase> timing_cases() {
  using test::hopping_pusch_signal;
  using test::kDmrsPos1;
  using test::kDmrsPos2;
  using test::pusch_signal;
  return {
      {"2rb", {}, pusch_signal(2, kDmrsPos2), 2, -4, 2000, 0.1},
      {"2rb_hopping", {}, hopping_pusch_signal(2, 47), 2, -4, 2000, 0.1},
      {"4rb", {}, pusch_signal(4, kDmrsPos1), 2, -4, 1000, 0.1},
      {"5rb", {}, pusch_signal(5, kDmrsPos1), 2, -4, 1000, 0.1},
      {"10rb", {}, pusch_signal(10, kDmrsPos1), 2, -4, 500, 0.1},
      {"4rb_tdla30", kTdlA30, pusch_signal(4, kDmrsPos1), 2, -4, 1500, 0.2},
      {"4rb_tdla30_16qam", kTdlA30, pusch_signal(4, kDmrsPos1), 4, 10, 500, 0.05},
  };
}

class TimingErrorLoss : public testing::TestWithParam<TimingCase> {};
INSTANTIATE_TEST_SUITE_P(Phy, TimingErrorLoss, testing::ValuesIn(timing_cases()), case_name);

// phy.md 8.2: what a timing error of 1 us costs on top, in noise and with few pilots. Without
// fading it is below 0.1 dB for every size, and 1.7 us, more than the cyclic prefix allows, does
// not break the estimate either. The loss on time comes from the same noise.
TEST_P(TimingErrorLoss, StaysSmall) {
  const TimingCase& c = GetParam();
  const auto loss_at = [&](double delay_ns) {
    const test::ChannelSpec channel{
        .paths = c.paths, .doppler_hz = c.paths.empty() ? 0.0 : 10.0, .delay_ns = delay_ns};
    return test::measure_loss(estimator(), c.signal, c.qam_order, c.snr_db, 1, source_of(channel),
                              tsan_scaled(c.n_slots), 1)
        .db;
  };
  const double on_time = loss_at(0);
  std::printf("%s: %.2f dB on time", c.name, on_time);
  for (const double delay_ns : {-1700, -1000, 1000, 1700}) {
    const bool far = std::abs(delay_ns) > 1000;
    if (far && !c.paths.empty()) {
      continue;
    }
    const double more = loss_at(delay_ns) - on_time;
    std::printf(", %+.2f at %.0f ns", more, delay_ns);
    EXPECT_LT(more, far ? 0.25 : c.max_more_db) << delay_ns;
  }
  std::printf("\n");
}

}  // namespace
}  // namespace gstack::phy
