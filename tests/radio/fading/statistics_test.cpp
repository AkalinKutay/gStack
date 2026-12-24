// The fading channels of TS 38.104 G.2: profile, Doppler spectrum and distribution are measured
// from signals that went through a link, and compared with the tables and formulas of the standard.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <numbers>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "common/result.h"
#include "common/rt/guard.h"
#include "common/time/slot_point.h"
#include "common/types.h"
#include "radio/loopback/channel.h"
#include "radio/loopback/channel_hub.h"
#include "radio/loopback/fading.h"
#include "radio/loopback/fading/tdl.h"
#include "radio/loopback/kernels.h"
#include "tests/common/rt_guard/require.h"
#include "tests/radio/fading/tools.h"
#include "tests/radio/loopback/signals.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::radio {
namespace {

constexpr double kTurn = 2 * std::numbers::pi;

struct Path {
  double delay_ns, power_db;
};
struct Model {
  TdlProfile profile;
  uint32_t rate;
  float doppler_hz;
  std::vector<Path> paths;
};

// TS 38.104 V17.23.0 Tables G.2.1.1-2 to -4, with a Doppler frequency of Table G.2.2-1 each.
std::vector<Model> models() {
  const std::vector<Path> a = {{0, -15.5},   {10, 0},      {15, -5.1},   {20, -5.1},
                               {25, -9.6},   {50, -8.2},   {65, -13.1},  {75, -11.5},
                               {105, -11.0}, {135, -16.2}, {150, -16.6}, {290, -26.2}};
  const std::vector<Path> b = {{0, 0},      {10, -2.2},  {20, -0.6},  {30, -0.6},
                               {35, -0.3},  {45, -1.2},  {55, -5.9},  {120, -2.2},
                               {170, -0.8}, {245, -6.3}, {330, -7.5}, {480, -7.1}};
  const std::vector<Path> c = {{0, -6.9},   {65, 0},       {70, -7.7},    {190, -2.5},
                               {195, -2.4}, {200, -9.9},   {240, -8.0},   {325, -6.6},
                               {520, -7.1}, {1045, -13.0}, {1510, -14.2}, {2595, -16.0}};
  return {{TdlProfile::tdla30, kRate20, 10, a},   {TdlProfile::tdla30, kRate40, 10, a},
          {TdlProfile::tdlb100, kRate20, 400, b}, {TdlProfile::tdlb100, kRate40, 400, b},
          {TdlProfile::tdlc300, kRate20, 100, c}, {TdlProfile::tdlc300, kRate40, 1200, c}};
}

std::string name_of(const Model& model) {
  return "profile " + std::to_string(static_cast<int>(model.profile)) + " at " +
         std::to_string(model.rate) + " samples/s";
}

// Tones at multiples of 1/32 of the sample rate up to the edge of the band. The gains stay the same
// for a block of 64 samples, so a DFT over one block gives the response at each tone, untouched by
// the others.
constexpr int kEdge = 13;  // 13 / 32 = 0.406
constexpr size_t kTones = 2 * kEdge + 1;
using Response = std::array<cf64, kTones>;
constexpr double tone_at(size_t k) { return (static_cast<double>(k) - kEdge) / 32; }

// a conj(b) without the checks for infinite results of the operator.
cf64 times_conj(cf64 a, cf64 b) {
  return {a.real() * b.real() + a.imag() * b.imag(), a.imag() * b.real() - a.real() * b.imag()};
}
cf64 unit(double turns) { return std::polar(1.0, kTurn * (turns - std::floor(turns))); }

constexpr double kToneAmplitude = 1200;
// Grow as in a chirp, which keeps the peaks low.
cf64 phase_of(size_t tone) { return unit(static_cast<double>(tone * tone) / (2.0 * kTones)); }

// The sum of all tones for 256 samples, more than the longest channel. Before that is silence.
const std::vector<cs16>& tones() {
  static const std::vector<cs16> samples = [] {
    std::vector<cs16> sum(256);
    for (size_t t = 0; t < sum.size(); ++t) {
      cf64 x = 0;
      for (size_t k = 0; k < kTones; ++k) {
        x += kToneAmplitude * phase_of(k) * unit(tone_at(k) * static_cast<double>(t));
      }
      sum[t] = {static_cast<int16_t>(std::lround(x.real())),
                static_cast<int16_t>(std::lround(x.imag()))};
    }
    return sum;
  }();
  return samples;
}

// The response at tone k, from the last block of the received tones.
cf64 response_at(const Block& block, size_t k) {
  constexpr size_t kPeriod = 32;  // of all tones; the block holds two of them
  static const std::vector<cf64> table = [] {
    std::vector<cf64> turns(kTones * kPeriod);
    for (size_t n = 0; n < turns.size(); ++n) {
      const size_t tone = n / kPeriod, t = n % kPeriod;
      turns[n] = phase_of(tone) * unit(tone_at(tone) * static_cast<double>(t));
    }
    return turns;
  }();
  cf64 sum = 0;
  for (size_t t = 0; t < kPeriod; ++t) {
    const cf64 both = to_double(block[t]) + to_double(block[t + kPeriod]);
    sum += times_conj(both, table[k * kPeriod + t]);
  }
  return sum / (kBlockSamples * kToneAmplitude);
}

// One tone at either edge of the band. They are no multiples of 1/64 of the sample rate, so they
// get a signal of their own; with the other tones they would leak into each other.
constexpr double kEdgeAmplitude = 4000;
const std::vector<cs16>& edge_tones() {
  static const std::vector<cs16> samples = [] {
    std::vector<cs16> sum(256);
    for (size_t t = 0; t < sum.size(); ++t) {
      const cf64 up = unit(kFadingBandwidth * static_cast<double>(t));
      sum[t] = {static_cast<int16_t>(std::lround(kEdgeAmplitude * 2 * up.real())), 0};
    }
    return sum;
  }();
  return samples;
}
// Power of the response at `frequency`, a part of the sample rate.
double edge_power(const Block& block, double frequency) {
  cf64 sum = 0;
  for (size_t t = 0; t < kBlockSamples; ++t) {
    sum += times_conj(to_double(block[t]), unit(frequency * static_cast<double>(t)));
  }
  return std::norm(sum / (kBlockSamples * kEdgeAmplitude));
}

// Sounds a link in single blocks that may be far apart.
class Sounder {
 public:
  Sounder(const Model& model, uint64_t key, const std::vector<cs16>& signal = tones())
      : signal_(signal),
        path_(attenuated(), model.rate, 0,
              fading_of(model.profile, model.doppler_hz, model.rate, key)) {}

  Block at(SampleTime t) {
    ring_.put(t + 64 - static_cast<SampleTime>(signal_.size()), signal_);
    BlockSum sum{};
    Block block;
    {
      const rt::RtScope scope;
      path_.add(ring_, t + 64, t, sum);
      channel_kernels().round(sum, block.data());
    }
    return block;
  }

 private:
  static ChannelLink attenuated() {
    ChannelLink link;
    link.gain_db = -6;  // room for the peaks
    return link;
  }

  const std::vector<cs16>& signal_;
  SampleRing ring_;
  LinkPath path_;
};
const double kSounderGain = std::pow(10.0, -6.0 / 20);

double linear(double db) { return std::pow(10.0, db / 10); }

// Mean of H(f1) conj(H(f2)) over time for f1 - f2 = `turns` of the sample rate, from the table.
cf64 correlation_over_frequency(const Model& model, double turns) {
  double total = 0;
  cf64 sum = 0;
  for (const Path& path : model.paths) {
    total += linear(path.power_db);
    sum +=
        linear(path.power_db) * unit(-turns * (path.delay_ns * 1e-9 * model.rate + kFadingDelay));
  }
  return sum / total;
}

// The time between two measurements, about 0.15 periods of the Doppler frequency.
SampleTime spacing_of(const Model& model) {
  const double periods = static_cast<double>(model.rate) / static_cast<double>(model.doppler_hz);
  return std::llround(0.15 * periods / kBlockSamples) * kBlockSamples;
}
double periods_apart(const Model& model) {
  return static_cast<double>(spacing_of(model)) * static_cast<double>(model.doppler_hz) /
         model.rate;
}

class Statistics : public testing::TestWithParam<size_t> {
 protected:
  const Model model_ = models()[GetParam()];
};

// The delays and powers of the paths are the Fourier transform of the correlation between
// frequencies. The correlation over time belongs to the classical spectrum: J0(2 pi f_D tau).
TEST_P(Statistics, ProfileAndCorrelationAreThoseOfTheStandard) {
  constexpr size_t kKeys = 16, kTimes = 4000, kLags = 20;
  constexpr double kCount = kKeys * kTimes;
  std::array<double, kTones> power{};
  std::array<cf64, kTones> over_frequency{};  // by distance in tones
  std::array<cf64, kLags + 1> over_time{};
  for (size_t key = 0; key < kKeys; ++key) {
    Sounder sounder(model_, 1000 + key);
    std::array<Response, kLags + 1> history{};  // the response n times ago at (now - n) % size
    for (size_t now = 0; now < kLags + kTimes; ++now) {
      const Block block = sounder.at(static_cast<SampleTime>(now + 1) * spacing_of(model_));
      Response& h = history[now % history.size()];
      for (size_t k = 0; k < kTones; ++k) h[k] = response_at(block, k) / kSounderGain;
      if (now < kLags) continue;
      for (size_t k = 0; k < kTones; ++k) {
        power[k] += std::norm(h[k]);
        for (size_t other = 0; other <= k; ++other) {
          over_frequency[k - other] += times_conj(h[k], h[other]);
        }
      }
      for (size_t lag = 0; lag <= kLags; ++lag) {
        const Response& before = history[(now - lag) % history.size()];
        for (size_t k = 0; k < kTones; ++k) over_time[lag] += times_conj(h[k], before[k]);
      }
    }
  }
  for (double& p : power) p /= kCount;
  for (cf64& c : over_time) c /= kTones * kCount;
  for (size_t distance = 0; distance < kTones; ++distance) {
    over_frequency[distance] /= static_cast<double>(kTones - distance) * kCount;
  }

  const double mean_db = 10 * std::log10(over_frequency[0].real());
  EXPECT_NEAR(mean_db, 0, 0.1) << name_of(model_);
  // The filter is within 0.08 dB at every frequency; the rest is the spread of the estimate.
  double worst_db = 0;
  for (const double p : power) worst_db = std::max(worst_db, std::abs(10 * std::log10(p)));
  EXPECT_LT(worst_db, 0.25) << name_of(model_);
  double frequency_error = 0, time_error = 0;
  for (size_t distance = 0; distance < kTones; ++distance) {
    const cf64 exact = correlation_over_frequency(model_, static_cast<double>(distance) / 32);
    frequency_error = std::max(frequency_error, std::abs(over_frequency[distance] - exact));
  }
  EXPECT_LT(frequency_error, 0.03) << name_of(model_);
  for (size_t lag = 0; lag <= kLags; ++lag) {
    const double exact =
        std::cyl_bessel_j(0.0, kTurn * periods_apart(model_) * static_cast<double>(lag));
    time_error = std::max(time_error, std::abs(over_time[lag] - exact));
  }
  EXPECT_LT(time_error, 0.03) << name_of(model_);
  std::printf(
      "%s: mean power %+.3f dB, of a tone within %.3f dB, correlation over frequency "
      "within %.4f, over time within %.4f\n",
      name_of(model_).c_str(), mean_db, worst_db, frequency_error, time_error);
}

// The tones above end at 0.406 of the sample rate; a cell of 40 MHz goes up to kFadingBandwidth.
TEST_P(Statistics, PowerHoldsUpToTheEdgeOfTheBand) {
  constexpr size_t kKeys = 16, kTimes = 4000;
  std::array<double, 2> power{};
  for (size_t key = 0; key < kKeys; ++key) {
    Sounder sounder(model_, 1000 + key, edge_tones());
    for (size_t n = 1; n <= kTimes; ++n) {
      const Block block = sounder.at(static_cast<SampleTime>(n) * spacing_of(model_));
      power[0] += edge_power(block, -kFadingBandwidth);
      power[1] += edge_power(block, kFadingBandwidth);
    }
  }
  for (const double p : power) {
    const double db = 10 * std::log10(p / (kKeys * kTimes) / (kSounderGain * kSounderGain));
    std::printf("%s: %+.3f dB at an edge\n", name_of(model_).c_str(), db);
    EXPECT_NEAR(db, 0, 0.25) << name_of(model_);  // as for the other tones
  }
}

// Power below a Doppler frequency f: 1/2 + asin(f / f_D) / pi, the integral of the classical
// spectrum 1 / (pi f_D sqrt(1 - (f / f_D)^2)); nothing lies beyond f_D.
TEST_P(Statistics, DopplerSpectrumIsTheClassicalOne) {
  constexpr size_t kLength = 1000;  // 150 periods of f_D: a resolution of about 0.01 f_D
  const double step = periods_apart(model_);
  std::vector<double> window(kLength);
  for (size_t n = 0; n < kLength; ++n) {
    window[n] = 0.5 - 0.5 * std::cos(kTurn * (static_cast<double>(n) + 0.5) / kLength);
  }
  std::vector<cf64> turns(kLength);
  for (size_t n = 0; n < kLength; ++n) turns[n] = unit(static_cast<double>(n) / kLength);
  std::vector<double> spectrum(kLength);  // from -1/2 to 1/2 turns per step
  for (uint64_t key = 0; key < 32; ++key) {
    Sounder sounder(model_, key);
    std::vector<cf64> windowed(kLength);
    for (size_t n = 0; n < kLength; ++n) {
      const Block block = sounder.at(static_cast<SampleTime>(n + 1) * spacing_of(model_));
      windowed[n] = response_at(block, kEdge / 2) * window[n];
    }
    for (size_t bin = 0; bin < kLength; ++bin) {
      const size_t frequency = (bin + kLength / 2) % kLength;
      cf64 sum = 0;
      for (size_t n = 0; n < kLength; ++n) {
        sum += times_conj(windowed[n], turns[frequency * n % kLength]);
      }
      spectrum[bin] += std::norm(sum);
    }
  }
  double total = 0;
  for (const double p : spectrum) total += p;
  double below = 0, worst = 0, outside = 0;
  for (size_t bin = 0; bin < kLength; ++bin) {
    const double f = (static_cast<double>(bin) / kLength - 0.5) / step;  // in units of f_D
    below += spectrum[bin] / total / 2;
    const double exact = 0.5 + std::asin(std::clamp(f, -1.0, 1.0)) / std::numbers::pi;
    worst = std::max(worst, std::abs(below - exact));
    below += spectrum[bin] / total / 2;
    if (std::abs(f) > 1.03) outside += spectrum[bin] / total;
  }
  std::printf("%s: off by %.4f, %.2e outside\n", name_of(model_).c_str(), worst, outside);
  EXPECT_LT(worst, 0.04) << name_of(model_);
  EXPECT_LT(outside, 1e-3) << name_of(model_);
}

INSTANTIATE_TEST_SUITE_P(Tdl, Statistics, testing::Range<size_t>(0, 6));

// Largest distance between the distribution of the values and 1 - exp(-x), that of the power of a
// Rayleigh fading channel with a mean of one.
double distance_from_rayleigh(std::vector<double> powers) {
  std::sort(powers.begin(), powers.end());
  double distance = 0;
  const auto count = static_cast<double>(powers.size());
  for (size_t k = 0; k < powers.size(); ++k) {
    const double exact = 1 - std::exp(-powers[k]);
    distance = std::max({distance, std::abs(exact - static_cast<double>(k) / count),
                         std::abs(exact - static_cast<double>(k + 1) / count)});
  }
  return distance;
}

TEST(Tdl, EnvelopeIsRayleigh) {
  const Model model = models()[5];  // its last path has taps of its own
  constexpr size_t kKeys = 400, kTimes = 50;
  std::vector<double> whole, single;
  size_t last = 0;
  for (size_t key = 0; key < kKeys; ++key) {
    const auto fading = fading_of(model.profile, model.doppler_hz, model.rate, key);
    const std::span<const uint32_t> delays = fading->tap_delays();
    // 2595 ns are 119.6 samples, so the largest weight is that of the 120th.
    last = static_cast<size_t>(std::find(delays.begin(), delays.end(), 120 + kFadingDelay) -
                               delays.begin());
    ASSERT_LT(last, delays.size());
    for (size_t n = 0; n < kTimes; ++n) {
      const auto t = static_cast<SampleTime>(n * 1'000'003 * kBlockSamples);  // 1.4 s apart
      const std::vector<cs16> gains = gains_at(*fading, t);
      cf64 sum = 0;
      for (size_t tap = 0; tap < gains.size(); ++tap) {
        sum += to_double(gains[tap]) * unit(-0.21 * delays[tap]);
      }
      whole.push_back(std::norm(sum / 4096.0));
      single.push_back(std::norm(to_double(gains[last]) / 4096.0));
    }
  }
  double mean = 0;
  for (const double p : single) mean += p / static_cast<double>(single.size());
  for (double& p : single) p /= mean;
  // Kolmogorov-Smirnov at the 1 % level. A path is the sum of 32 waves only: to the first order of
  // the Edgeworth series that moves its distribution by exp(-x) (x - x^2 / 2) / 64, at most 0.0036.
  const double limit = 1.63 / std::sqrt(double{kKeys * kTimes});
  std::printf("whole channel %.4f, one path %.4f, limit %.4f\n", distance_from_rayleigh(whole),
              distance_from_rayleigh(single), limit);
  EXPECT_LT(distance_from_rayleigh(whole), limit);
  EXPECT_LT(distance_from_rayleigh(single), limit + 0.0036);
  // Deep fades decide about block errors: 1 % of the time below -20 dB.
  const auto deep = static_cast<double>(
      std::count_if(whole.begin(), whole.end(), [](double p) { return p < 0.01; }));
  const double expected = (1 - std::exp(-0.01)) * static_cast<double>(whole.size());
  EXPECT_NEAR(deep, expected, 4 * std::sqrt(expected));
}

struct Direction {
  uint32_t from, to;
};
// Correlation of the channels of two links that belong to one hub.
void expect_independent(uint32_t endpoints, const std::array<Direction, 2>& links) {
  const Model model = models()[2];
  const std::shared_ptr<ChannelHub> hub = ChannelHub::create(endpoints, model.rate, 7).value();
  ChannelLink link;
  link.gain_db = -6;
  link.tdl_profile = static_cast<uint8_t>(model.profile);
  link.doppler_hz = model.doppler_hz;
  for (const Direction& d : links) hub->set_link(d.from, d.to, link);
  std::vector<ChannelPort> ports;
  for (uint32_t endpoint = 0; endpoint < endpoints; ++endpoint) {
    Result<ChannelPort> port = ChannelPort::attach(hub, endpoint);
    ASSERT_TRUE(port) << port.error().message;
    ports.push_back(std::move(port).value());
    ASSERT_TRUE(ports.back().start(0, 64));
  }
  constexpr size_t kTimes = 20'000;
  const auto signal_length = static_cast<SampleTime>(tones().size());
  std::array<double, 2> power{};
  cf64 cross = 0, reversed = 0;
  for (size_t n = 1; n <= kTimes; ++n) {
    const auto t = static_cast<SampleTime>(n) * 50'003 * 64;  // 0.14 s: 56 periods of f_D
    for (ChannelPort& port : ports) port.skip_to(t);
    for (uint32_t endpoint = 0; endpoint < endpoints; ++endpoint) {
      ChannelPort& port = ports[endpoint];
      ASSERT_EQ(port.reserve(t + 64 - signal_length, t + 64), PortStatus::ok);
      if (endpoint == links[0].from || endpoint == links[1].from) {
        port.put(t + 64 - signal_length, tones());
      }
      port.commit(t + 64);
    }
    std::array<Block, 2> blocks{};
    for (size_t l = 0; l < 2; ++l) {
      ASSERT_EQ(ports[links[l].to].receive(t, blocks[l]), PortStatus::ok);
    }
    for (const size_t k : {2U, 13U, 24U}) {  // 7.9 MHz apart
      const cf64 a = response_at(blocks[0], k), b = response_at(blocks[1], k);
      power[0] += std::norm(a);
      power[1] += std::norm(b);
      cross += a * std::conj(b);
      reversed += a * b;
    }
  }
  // The estimate spreads by 1 / sqrt(count), here with one count per time as the tones are not
  // independent of each other.
  const double limit = 4 / std::sqrt(double{kTimes});
  const double scale = std::sqrt(power[0] * power[1]);
  EXPECT_LT(std::abs(cross) / scale, limit);
  EXPECT_LT(std::abs(reversed) / scale, limit);
  const double expected = 3 * kTimes * kSounderGain * kSounderGain;
  EXPECT_NEAR(power[0] / expected, 1, limit);
  EXPECT_NEAR(power[1] / expected, 1, limit);
}

// Two receiving antennas are two endpoints that hear the same sender. TS 38.104 Table G.2.3.1.2-1:
// low correlation is none at all.
TEST(Tdl, AntennasFadeIndependently) { expect_independent(3, {{{2, 0}, {2, 1}}}); }

// Every link has a key of its own, also the two between the same endpoints.
TEST(Tdl, DirectionsFadeIndependently) { expect_independent(2, {{{0, 1}, {1, 0}}}); }

}  // namespace
}  // namespace gstack::radio
