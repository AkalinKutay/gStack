// The estimator against what theory says about it, on channels that are known exactly: errors of
// the least squares and of the smoothed estimates, noise power, delay, carrier frequency offset,
// and the error of the equalized symbols. The calls run inside an RtScope.

#include "phy/uplink/channel_estimator.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <random>
#include <span>
#include <string>
#include <vector>

#include "common/rt/guard.h"
#include "common/types.h"
#include "phy/common/llr.h"
#include "phy/common/resource_grid.h"
#include "phy/modulation/demapper.h"
#include "phy/uplink/equalizer.h"
#include "tests/phy/channel_estimator/signals.h"
#include "tests/phy/channel_estimator/uplink_channel.h"

namespace gstack::phy {
namespace {

using test::cf64;
using test::ChannelSpec;
using test::hopping_pusch_signal;
using test::kDmrsPos0;
using test::kDmrsPos1;
using test::kDmrsPos2;
using test::kDmrsPos3;
using test::kTdlA30;
using test::kTdlB100;
using test::kTdlC300;
using test::pusch_signal;

constexpr size_t kMaxRb = 106;
constexpr double kBoost = 1.9952623;  // beta_DMRS^2 with two CDM groups without data, 3 dB

ChannelEstimator& estimator() {
  static ChannelEstimator instance(kMaxRb);
  return instance;
}

double from_db(double db) { return std::pow(10, db / 10); }

// Slot after slot of one signal through independent channels.
class Link {
 public:
  Link(const UplinkSignal& signal, size_t n_antennas, size_t n_rb, uint64_t seed)
      : signal_(signal),
        sent_(1, n_rb),
        received_(n_antennas, n_rb),
        estimate_(n_antennas, n_rb),
        random_(seed) {}

  void next_slot(const ChannelSpec& channel, double noise_var) {
    next_slot(channel, channel, noise_var);
  }
  // With another channel in the second half of the slot.
  void next_slot(const ChannelSpec& first, const ChannelSpec& second, double noise_var) {
    test::send_qpsk(signal_, random_, sent_);
    responses_.clear();
    for (size_t a = 0; a < received_.n_antennas(); ++a) {
      responses_.emplace_back(first, sent_.n_subcarriers(), random_);
      if (&first != &second) {
        responses_.back().replace_from(kSymbolsPerSlot / 2,
                                       {second, sent_.n_subcarriers(), random_});
      }
    }
    test::receive(sent_, responses_, noise_var, random_, received_);
    ChannelEstimator& used = estimator();
    const rt::RtScope scope;
    used.estimate(received_, signal_, estimate_);
  }

  const ChannelEstimate& estimate() const { return estimate_; }

  // Mean of |estimated - true channel|^2 over the subcarriers begin, ..., end - 1 of the
  // allocation, in all symbols.
  double channel_error(size_t begin, size_t end) const {
    double sum = 0;
    for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
      sum += symbol_error(l, begin, end) / kSymbolsPerSlot;
    }
    return sum;
  }
  double channel_error() const { return channel_error(0, sent_.n_subcarriers()); }
  // The same in OFDM symbol l alone; the hops cover the slot.
  double symbol_error(size_t l, size_t begin, size_t end) const {
    const std::vector<size_t> subcarriers =
        test::subcarriers_of(signal_, estimate_.hop_of(l)->layout);
    double sum = 0;
    double count = 0;
    for (size_t a = 0; a < received_.n_antennas(); ++a) {
      const std::vector<cf64> h = test::estimated_channel(estimate_, a, l);
      for (size_t k = begin; k < std::min(end, h.size()); ++k) {
        sum += std::norm(h[k] - responses_[a].at(l, subcarriers[k]));
        ++count;
      }
    }
    return sum / count;
  }
  double symbol_error(size_t l) const { return symbol_error(l, 0, sent_.n_subcarriers()); }

  // Mean of |least squares estimate - true channel|^2, PUSCH without hopping.
  double pilot_error() const {
    double sum = 0;
    double count = 0;
    const std::vector<size_t> subcarriers = test::subcarriers_of(signal_, signal_.hops[0]);
    size_t index = 0;
    for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
      if ((uint32_t{signal_.hops[0].dmrs_symbol_mask} >> l & 1U) == 0) {
        continue;
      }
      for (size_t a = 0; a < received_.n_antennas(); ++a) {
        const std::span<const cf32> pilots = estimate_.pilots(a, index);
        for (size_t m = 0; m < pilots.size(); ++m) {
          sum += std::norm(cf64(pilots[m]) - responses_[a].at(l, subcarriers[2 * m]));
          ++count;
        }
      }
      ++index;
    }
    return sum / count;
  }

  // Mean of |equalized - sent symbol|^2 / noise_var: 1 if noise_var says the truth.
  double normalized_symbol_error() const {
    double sum = 0;
    double count = 0;
    std::vector<cf32> symbols(sent_.n_subcarriers());
    std::vector<float> noise_var(sent_.n_subcarriers());
    for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
      const std::vector<size_t> positions = test::data_positions(signal_, l);
      EXPECT_EQ(equalize(received_, estimate_, l, symbols, noise_var), positions.size());
      for (size_t i = 0; i < positions.size(); ++i) {
        const cf64 sent(sent_.symbol(0, l)[positions[i]]);
        sum += std::norm(cf64(symbols[i]) - sent) / static_cast<double>(noise_var[i]);
        ++count;
      }
    }
    return sum / count;
  }

 private:
  UplinkSignal signal_;
  ResourceGrid sent_, received_;
  ChannelEstimate estimate_;
  std::vector<test::Response> responses_;
  std::mt19937_64 random_;
};

// The bound of phy.md 3.3, step 2: an estimate from one DM-RS element has the noise of the element
// divided by beta_DMRS^2.
TEST(ChannelEstimator, LeastSquaresErrorIsTheNoiseOfThePilots) {
  for (const double snr_db : {-6.0, 10.0, 30.0}) {
    const double noise = from_db(-snr_db);
    Link link(pusch_signal(51, kDmrsPos1), 2, 51, 1);
    double error = 0;
    constexpr int kSlots = 20;
    for (int slot = 0; slot < kSlots; ++slot) {
      link.next_slot({}, noise);
      error += link.pilot_error() / kSlots;
    }
    // 24480 complex errors: standard deviation 0.6 %.
    EXPECT_NEAR(error * kBoost / noise, 1, 0.03) << snr_db;
  }
}

struct Smoothed {
  const char* name;
  std::span<const test::Path> paths;
  uint16_t n_rb;
  // Error of the smoothed estimate as part of the least squares bound, at most: at -6, 10, 30 dB.
  double part[3];
};

// With the true covariance of the channel at hand, the MMSE estimate from two DM-RS symbols reaches
// 1/45, 1/7 and 1/3.5 of the bound on a flat channel for 51, 2 and 1 resource blocks, and 1/9 at
// 30 dB on TDLC300 (51 resource blocks). The limits leave room for not knowing it.
TEST(ChannelEstimator, SmoothingIsFarBelowTheLeastSquaresBound) {
  const std::vector<Smoothed> cases = {
      {"flat", {}, 51, {0.05, 0.05, 0.07}},        {"flat", {}, 4, {0.12, 0.2, 0.3}},
      {"flat", {}, 2, {0.2, 0.25, 0.35}},          {"flat", {}, 1, {0.4, 0.4, 0.5}},
      {"TDLA30", kTdlA30, 51, {0.05, 0.05, 0.1}},  {"TDLB100", kTdlB100, 51, {0.07, 0.1, 0.15}},
      {"TDLC300", kTdlC300, 51, {0.09, 0.2, 0.3}}, {"TDLC300", kTdlC300, 6, {0.12, 0.27, 0.45}},
  };
  constexpr double kSnrDb[] = {-6, 10, 30};
  for (const Smoothed& c : cases) {
    for (size_t i = 0; i < std::size(kSnrDb); ++i) {
      const double noise = from_db(-kSnrDb[i]);
      Link link(pusch_signal(c.n_rb, kDmrsPos1), 1, c.n_rb, 2);
      const int n_slots = c.n_rb < 10 ? 400 : 60;
      double error = 0;
      for (int slot = 0; slot < n_slots; ++slot) {
        link.next_slot({.paths = c.paths}, noise);
        error += link.channel_error() / n_slots;
      }
      EXPECT_LT(error * kBoost / noise, c.part[i]) << c.name << " " << c.n_rb << " " << kSnrDb[i];
    }
  }
}

// noise_var() has hardly any bias, and what the equalizer hands to demap() is the real error of its
// symbols, the error of the channel estimate included.
TEST(ChannelEstimator, NoisePowerIsTheTruth) {
  struct Case {
    const char* name;
    std::span<const test::Path> paths;
    double doppler_hz;
    UplinkSignal signal;
    double snr_db, tolerance;
  };
  UplinkSignal scattered = pusch_signal(1, kDmrsPos1);
  scattered.blocks.push_back({3, 2});
  scattered.blocks.push_back({7, 9});
  scattered.blocks.push_back({20, 30});
  const std::vector<Case> cases = {
      {"flat, 51 RB", {}, 0, pusch_signal(51, kDmrsPos1), -6, 0.02},
      {"flat, 51 RB", {}, 0, pusch_signal(51, kDmrsPos1), 30, 0.02},
      {"TDLA30, 51 RB", kTdlA30, 10, pusch_signal(51, kDmrsPos1), 13, 0.02},
      {"TDLB100, 51 RB", kTdlB100, 400, pusch_signal(51, kDmrsPos1), -3, 0.03},
      {"TDLC300, 51 RB", kTdlC300, 100, pusch_signal(51, kDmrsPos1), 10, 0.03},
      {"TDLC300, 51 RB, pos 2", kTdlC300, 100, pusch_signal(51, kDmrsPos2), 25, 0.03},
      {"TDLC300, scattered", kTdlC300, 100, scattered, 10, 0.05},
      {"TDLA30, 2 RB, pos 2", kTdlA30, 10, pusch_signal(2, kDmrsPos2, 40), 0, 0.05},
      {"TDLA30, hopping", kTdlA30, 10, hopping_pusch_signal(12, 39), 5, 0.05},
  };
  for (const Case& c : cases) {
    const double noise = from_db(-c.snr_db);
    Link link(c.signal, 1, 51, 3);
    double noise_ratio = 0;
    double symbol_error = 0;
    constexpr int kSlots = 400;
    for (int slot = 0; slot < kSlots; ++slot) {
      link.next_slot({.paths = c.paths, .doppler_hz = c.doppler_hz}, noise);
      noise_ratio += static_cast<double>(link.estimate().noise_var()) / noise / kSlots;
      symbol_error += link.normalized_symbol_error() / kSlots;
    }
    EXPECT_NEAR(noise_ratio, 1, c.tolerance) << c.name << " " << c.snr_db;
    // Its mean over random estimates of the noise lies above 1; with 400 pilots by a percent.
    if (c.signal.blocks[c.signal.blocks.size() - 1].n_rb >= 12) {
      EXPECT_NEAR(symbol_error, 1, 0.06) << c.name << " " << c.snr_db;
    }
  }
}

// phy.md 3.6: half the inverse of the distance of the pilots, 8.33 us. Beyond, the delay appears on
// the other side.
TEST(ChannelEstimator, DelayUpToTheLimitOfTheComb) {
  for (const double part : {-0.97, -0.5, -0.1, 0.0, 0.03, 0.2, 0.7, 0.97}) {
    const double delay_ns = part * 8333;
    Link link(pusch_signal(51, kDmrsPos1), 1, 51, 4);
    for (int slot = 0; slot < 20; ++slot) {
      link.next_slot({.paths = {}, .delay_ns = delay_ns}, from_db(-10));
      // Half a step of the timing advance command, 260.4 ns / 2 (TS 38.213 V17.14.0 4.2).
      ASSERT_NEAR(static_cast<double>(link.estimate().timing_offset_ns()), delay_ns, 130);
      ASSERT_LT(link.channel_error() * kBoost / from_db(-10), 0.5) << delay_ns;
    }
  }
}

// On a channel with many paths the delay is the mean over their powers.
TEST(ChannelEstimator, DelayOfManyPathsIsTheirMean) {
  double mean_ns = 0;
  double total = 0;
  for (const test::Path& path : kTdlC300) {
    mean_ns += path.delay_ns * from_db(path.power_db);
    total += from_db(path.power_db);
  }
  Link link(pusch_signal(106, kDmrsPos1), 2, 106, 5);
  double measured = 0;
  constexpr int kSlots = 300;
  for (int slot = 0; slot < kSlots; ++slot) {
    link.next_slot({.paths = kTdlC300, .delay_ns = -400}, from_db(-10));
    measured += static_cast<double>(link.estimate().timing_offset_ns()) / kSlots;
  }
  EXPECT_NEAR(measured, mean_ns / total - 400, 30);
}

// phy.md 3.6: half the inverse of the smallest distance of two DM-RS symbols of a hop. For symbols
// 2 and 11 that is 1557 Hz, for 2, 7, 11 and for the hops 3504 Hz, for 2, 5, 8, 11 4672 Hz.
TEST(ChannelEstimator, CarrierFrequencyOffsetUpToTheLimit) {
  struct Case {
    UplinkSignal signal;
    size_t distance = 0;
  };
  for (const Case& c :
       {Case{pusch_signal(51, kDmrsPos1), 9}, Case{pusch_signal(51, kDmrsPos2), 4},
        Case{pusch_signal(51, kDmrsPos3), 3}, Case{hopping_pusch_signal(12, 39), 4}}) {
    const double noise = from_db(-10);
    const double seconds = test::kSymbolSeconds * static_cast<double>(c.distance);
    // The phase between two sums over n pilots of noise power s has the variance s / n. Six times
    // its root: 20 slots, and the middle of the delays is not known to the estimator.
    const double n_pilots = 6 * c.signal.blocks[0].n_rb;
    const double tolerance = 6 * std::sqrt(noise / kBoost / n_pilots) / (2 * test::kPi * seconds);
    for (const double part : {-0.95, -0.4, 0.0, 0.1, 0.95}) {
      const double cfo_hz = part / (2 * seconds);
      Link link(c.signal, 1, 51, 6);
      for (int slot = 0; slot < 20; ++slot) {
        link.next_slot({.paths = {}, .cfo_hz = cfo_hz}, noise);
        ASSERT_NEAR(static_cast<double>(link.estimate().cfo_hz()), cfo_hz, tolerance) << c.distance;
        ASSERT_LT(link.channel_error() * kBoost / noise, 0.3) << c.distance << " " << part;
      }
    }
  }
}

// Hardly any noise: what is left is the time between the symbols, 71.35 us for all but symbol 0.
TEST(ChannelEstimator, CarrierFrequencyOffsetHasNoBias) {
  for (const uint16_t mask : {kDmrsPos1, kDmrsPos2, kDmrsPos3}) {
    Link link(pusch_signal(51, mask), 1, 51, 10);
    link.next_slot({.paths = {}, .cfo_hz = 1400}, from_db(-60));
    EXPECT_NEAR(static_cast<double>(link.estimate().cfo_hz()), 1400, 1) << mask;
  }
}

// In noise the equalizer turns the symbols less than cfo_hz() says, which brings it nearer to the
// truth: the offsets here are those that TS 38.101-1 V17.23.0 6.4.1 allows, spread evenly.
TEST(ChannelEstimator, TurnsBackWhatCanBeBelieved) {
  Link link(pusch_signal(1, kDmrsPos1), 1, 1, 11);
  std::mt19937_64 random(12);
  std::uniform_real_distribution<double> offset(-380, 380);
  double measured_error = 0;
  double used_error = 0;
  for (int slot = 0; slot < 4000; ++slot) {
    const double cfo_hz = offset(random);
    link.next_slot({.paths = {}, .cfo_hz = cfo_hz}, from_db(3));
    const double turn = std::arg(cf64(link.estimate().weights(1).rotation) *
                                 std::conj(cf64(link.estimate().weights(0).rotation)));
    const double used_hz = -turn / (2 * test::kPi * test::kSymbolSeconds);
    measured_error += std::norm(static_cast<double>(link.estimate().cfo_hz()) - cfo_hz);
    used_error += std::norm(used_hz - cfo_hz);
  }
  EXPECT_LT(used_error, 0.6 * measured_error);
}

// Two antennas whose channels turn apart, by a quarter turn between two DM-RS symbols: the mean of
// their products has the correlation rho = cos(45 deg), and only the mean angle can be an offset of
// the carrier. How far it is believed depends on rho (phase variance (1 - rho^2) / (2 rho^2)), not
// on how many pairs of symbols show the same: a second hop like the first one changes nothing.
TEST(ChannelEstimator, HopsAlikeAreNoFurtherProofOfACarrierOffset) {
  constexpr uint16_t kRb = 4;
  const auto turn_of = [](const UplinkSignal& signal) {
    std::mt19937_64 random(13);
    ResourceGrid sent(1, kRb);
    test::send_qpsk(signal, random, sent);
    std::vector<test::Response> responses;
    for (const double per_symbol : {test::kPi / 8, 0.0}) {
      std::vector<cf64> h;
      for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
        h.insert(h.end(), sent.n_subcarriers(),
                 std::polar(1.0, per_symbol * static_cast<double>(l)));
      }
      responses.emplace_back(sent.n_subcarriers(), std::move(h));
    }
    ResourceGrid received(2, kRb);
    test::receive(sent, responses, from_db(-60), random, received);
    ChannelEstimate estimate(2, kRb);
    ChannelEstimator& used = estimator();
    {
      const rt::RtScope scope;
      used.estimate(received, signal, estimate);
    }
    // Half of the turn of the first antenna.
    EXPECT_NEAR(static_cast<double>(estimate.cfo_hz()),
                test::kPi / 16 / (2 * test::kPi * test::kSymbolSeconds), 2);
    return -std::arg(cf64(estimate.weights(1).rotation) *
                     std::conj(cf64(estimate.weights(0).rotation)));
  };
  UplinkSignal one_hop = pusch_signal(kRb, test::kDmrsHopping);
  one_hop.hops[0].n_symbols = 7;
  const double turn = turn_of(one_hop);
  EXPECT_GT(turn, 0.1 * test::kPi / 16);
  EXPECT_LT(turn, 0.6 * test::kPi / 16);
  EXPECT_NEAR(turn_of(hopping_pusch_signal(kRb, 0)), turn, 0.01 * turn);
}

// weights(l).error_var is the real error of the channel in every symbol. On a channel that does not
// change, noise must not look like a change: every symbol is then close to the mean of what the
// DM-RS symbols of the hop show.
TEST(ChannelEstimator, ErrorOfEverySymbolIsTheTruth) {
  struct Case {
    const char* name;
    std::span<const test::Path> paths;
    double doppler_hz;
    UplinkSignal signal;
    double snr_db;
    double max_part;  // of the error of one DM-RS symbol
  };
  // The mean is worth 1/2 for two DM-RS symbols and 1/3 for three. What is left of the turning of
  // the carrier comes on top, and more so in a hop of 12 resource blocks.
  const std::vector<Case> cases = {
      {"still", {}, 0, pusch_signal(51, kDmrsPos1), -3, 0.65},
      {"still, 3 DM-RS", {}, 0, pusch_signal(51, kDmrsPos2), -3, 0.5},
      {"still, hopping", {}, 0, hopping_pusch_signal(12, 39), -3, 0.85},
      {"200 Hz", kTdlC300, 200, pusch_signal(51, kDmrsPos1), 15, 2},
      {"200 Hz, 3 DM-RS", kTdlC300, 200, pusch_signal(51, kDmrsPos2), 15, 2},
  };
  for (const Case& c : cases) {
    Link link(c.signal, 2, 51, 13);
    std::array<double, kSymbolsPerSlot> error{};
    std::array<double, kSymbolsPerSlot> reported{};
    double one_symbol = 0;
    for (int slot = 0; slot < 300; ++slot) {
      link.next_slot({.paths = c.paths, .doppler_hz = c.doppler_hz}, from_db(-c.snr_db));
      one_symbol += static_cast<double>(link.estimate().error_var());
      for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
        error[l] += link.symbol_error(l);
        reported[l] += static_cast<double>(link.estimate().weights(l).error_var);
      }
    }
    for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
      EXPECT_NEAR(reported[l] / error[l], 1, 0.25) << c.name << " " << l;
      EXPECT_LT(error[l] / one_symbol, c.max_part) << c.name << " " << l;
    }
  }
}

// The filter has to suit both hops, although one DM-RS symbol of each is enough to choose it: here
// the first hop alone would allow a filter that is far too smooth for the second one.
TEST(ChannelEstimator, FilterSuitsBothHops) {
  constexpr double kNoise = 1e-2;
  Link link(hopping_pusch_signal(51, 0), 1, 51, 14);
  double error = 0;
  for (int slot = 0; slot < 100; ++slot) {
    link.next_slot({}, {.paths = kTdlC300}, kNoise);
    error += link.symbol_error(8) / 100;
  }
  EXPECT_LT(error * kBoost / kNoise, 0.5);
}

// One DM-RS symbol per hop does not show the carrier turning.
TEST(ChannelEstimator, WithoutASecondDmrsSymbolNoCfo) {
  Link link(pusch_signal(24, kDmrsPos0), 1, 51, 7);
  link.next_slot({.paths = {}, .cfo_hz = 200}, from_db(-20));
  EXPECT_EQ(link.estimate().cfo_hz(), 0);
  EXPECT_EQ(link.estimate().n_dmrs_symbols(), 1U);
}

// A few resource blocks at the edges of the grid, whose last element is the last of the memory:
// the first and the last subcarriers must not be much worse than the middle ones.
TEST(ChannelEstimator, EdgesOfSmallAllocations) {
  for (const uint16_t n_rb : {uint16_t{1}, uint16_t{2}, uint16_t{4}, uint16_t{7}}) {
    for (const uint8_t port : {uint8_t{0}, uint8_t{2}}) {
      const size_t n = n_rb * kSubcarriersPerRb;
      const double noise = from_db(-20);
      Link link(pusch_signal(n_rb, kDmrsPos1, static_cast<uint16_t>(51 - n_rb), port), 2, 51, 8);
      double edge = 0;
      double middle = 0;
      constexpr int kSlots = 300;
      for (int slot = 0; slot < kSlots; ++slot) {
        link.next_slot({.paths = kTdlA30, .doppler_hz = 10}, noise);
        edge += (link.channel_error(0, 1) + link.channel_error(n - 1, n)) / 2 / kSlots;
        middle += link.channel_error(n / 3, n - n / 3) / kSlots;
      }
      EXPECT_LT(edge * kBoost / noise, 1) << n_rb << " " << int{port};
      EXPECT_LT(middle * kBoost / noise, 0.4) << n_rb << " " << int{port};
    }
  }
}

// Where nothing was sent, (channel_power + error_var) / error_var stays near 1: phy.md 3.3, DTX.
TEST(ChannelEstimator, NoiseAloneHasNoChannelPower) {
  for (const uint16_t n_rb : {uint16_t{2}, uint16_t{20}, uint16_t{51}}) {
    ResourceGrid received(1, 51);
    ChannelEstimate estimate(1, 51);
    std::mt19937_64 random(9);
    std::normal_distribution<float> normal(0, 0.1F);
    double ratio = 0;
    constexpr int kSlots = 200;
    for (int slot = 0; slot < kSlots; ++slot) {
      for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
        for (cf32& value : received.symbol(0, l)) {
          value = {normal(random), normal(random)};
        }
      }
      estimator().estimate(received, pusch_signal(n_rb, kDmrsPos1), estimate);
      const auto error = static_cast<double>(estimate.error_var());
      ratio += (static_cast<double>(estimate.channel_power()) + error) / error / kSlots;
    }
    EXPECT_GT(ratio, 1) << n_rb;
    EXPECT_LT(ratio, 1.6) << n_rb;
  }
}

// Slots that never arrived are all zeros (platform.md 3.5). No LLR may claim to know a bit.
TEST(ChannelEstimator, EmptyGridGivesNoInformation) {
  const ResourceGrid received(2, 51);
  for (const UplinkSignal& signal :
       {pusch_signal(1, kDmrsPos0), pusch_signal(3, kDmrsPos1), pusch_signal(51, kDmrsPos2)}) {
    ChannelEstimate estimate(2, 51);
    std::vector<cf32> equalized(received.n_subcarriers());
    std::vector<float> noise_var(received.n_subcarriers());
    std::vector<int8_t> llr(8 * received.n_subcarriers(), int8_t{1});
    ChannelEstimator& used = estimator();
    size_t n_informed = 0;
    {
      const rt::RtScope scope;
      used.estimate(received, signal, estimate);
      for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
        const size_t n = equalize(received, estimate, l, equalized, noise_var);
        const std::span<int8_t> soft(llr.data(), 8 * n);
        demap(8, std::span(equalized).first(n), std::span(noise_var).first(n), kLlrScale, soft);
        n_informed += soft.size() - static_cast<size_t>(std::count(soft.begin(), soft.end(), 0));
      }
    }
    EXPECT_EQ(n_informed, 0U);
    EXPECT_EQ(estimate.channel_power(), 0);
    EXPECT_EQ(estimate.noise_var(), 0);
    EXPECT_EQ(estimate.error_var(), 0);
    EXPECT_TRUE(std::isfinite(estimate.timing_offset_ns()) && std::isfinite(estimate.cfo_hz()));
  }
}

}  // namespace
}  // namespace gstack::phy
