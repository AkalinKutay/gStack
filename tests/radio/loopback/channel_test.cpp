#include "radio/loopback/channel.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <complex>
#include <cstdint>
#include <memory>
#include <numbers>
#include <random>
#include <span>
#include <utility>
#include <vector>

#include "common/rt/guard.h"
#include "radio/loopback/channel_hub.h"
#include "radio/loopback/fading.h"
#include "radio/loopback/kernels.h"
#include "tests/common/rt_guard/require.h"
#include "tests/radio/loopback/signals.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::radio {
namespace {

constexpr uint32_t kRate = 23'040'000;
constexpr SampleTime kAllSent = SampleTime{1} << 40;

// What a receiver gets from one link and one noise source, `count` samples from `first` on.
std::vector<cs16> pass(const SampleRing& ring, SampleTime end, const LinkPath* path,
                       const NoiseSource& noise, SampleTime first, size_t count) {
  std::vector<cs16> out;
  out.reserve(count);
  const SampleTime last = first + static_cast<SampleTime>(count);
  const SampleTime start = first & ~SampleTime{kBlockSamples - 1};
  for (SampleTime block = start; block < last; block += kBlockSamples) {
    BlockSum sum{};
    Block rounded;
    {
      const rt::RtScope scope;
      if (path != nullptr) path->add(ring, end, block, sum);
      noise.add(block, sum);
      channel_kernels().round(sum, rounded.data());
    }
    for (uint32_t k = 0; k < kBlockSamples; ++k) {
      if (block + k >= first && block + k < last) out.push_back(rounded[k]);
    }
  }
  return out;
}

std::vector<cs16> through(const ChannelLink& link, std::span<const cs16> sent, SampleTime first,
                          size_t count) {
  EXPECT_EQ(LinkPath::check(link, kRate), std::nullopt);
  SampleRing ring;
  ring.put(0, sent);
  const LinkPath path(link, kRate, 1, nullptr);
  return pass(ring, static_cast<SampleTime>(sent.size()), &path, NoiseSource(), first, count);
}

class TwoTaps final : public Fading {
 public:
  std::span<const uint32_t> tap_delays() const noexcept override { return delays_; }
  void gains(SampleTime t, std::span<cs16> out) const noexcept override {
    out[0] = {2048, 0};                                          // 1/2
    out[1] = {0, static_cast<int16_t>(t < 640 ? 4096 : -8192)};  // j, then -2j
  }

 private:
  std::array<uint32_t, 2> delays_ = {0, 100};
};

// In no order, and as long as a filter can be.
class LongFilter final : public Fading {
 public:
  std::span<const uint32_t> tap_delays() const noexcept override { return delays_; }
  void gains(SampleTime /*t*/, std::span<cs16> out) const noexcept override {
    out[0] = {0, 4096};
    out[1] = {2048, 0};
    out[2] = {-1024, 0};
  }

 private:
  std::array<uint32_t, 3> delays_ = {kMaxTapDelay, 0, 1001};
};

// --- Same bytes everywhere -------------------------------------------------------------------

// Values of reference.py, which computes the same signal with Python integers.
// clang-format off
constexpr uint64_t kSplitMix[] = {6457827717110365317u, 3203168211198807973u, 9817491932198370423u};
constexpr cs16 kFirstReceived[] = {{6, 53}, {58, -47}, {-41, -93}, {111, 32}};
constexpr uint64_t kReceivedDigest = 0x09D49E079A82AF52;
// clang-format on

uint64_t digest(std::span<const cs16> samples) {  // FNV-1a over the little-endian bytes
  uint64_t value = 0xCBF29CE484222325;
  for (const cs16 x : samples) {
    for (const int16_t part : {x.i, x.q}) {
      const auto bits = static_cast<uint16_t>(part);
      for (const uint32_t byte : {bits & 0xFFU, uint32_t{bits} >> 8}) {
        value = (value ^ byte) * 0x100000001B3;
      }
    }
  }
  return value;
}

TEST(Channel, MatchesTheReferenceBitByBit) {
  for (uint64_t k = 0; k < 3; ++k) EXPECT_EQ(splitmix64(1'234'567, k), kSplitMix[k]);

  std::vector<cs16> sent(2000);
  for (uint32_t t = 0; t < sent.size(); ++t) {
    const uint32_t word = t * 2'654'435'761U + 12'345U;
    sent[t] = {static_cast<int16_t>(static_cast<uint16_t>(word >> 16)),
               static_cast<int16_t>(static_cast<uint16_t>(word))};
  }
  ChannelLink link;
  link.delay_samples = 37;
  link.gain_db = -6.5F;
  link.cfo_hz = 1234.5F;
  link.noise_dbfs = -50;
  link.erase_probability = 0.25F;
  link.erase_samples = 50;
  const std::shared_ptr<ChannelHub> hub = ChannelHub::create(2, kRate, 20'260'117).value();
  hub->set_link(1, 0, link);
  std::vector<ChannelPort> ports;
  for (const uint32_t endpoint : {0U, 1U}) {
    ports.push_back(ChannelPort::attach(hub, endpoint).value());
    ASSERT_TRUE(ports.back().start(-200, 1000));
    ASSERT_EQ(ports.back().reserve(0, 2000), PortStatus::ok);
    if (endpoint == 1) ports.back().put(0, sent);
    ports.back().commit(2000);
  }
  std::vector<cs16> received(1000);
  ASSERT_EQ(ports[0].receive(-200, received), PortStatus::ok);
  for (size_t k = 0; k < std::size(kFirstReceived); ++k) {
    EXPECT_EQ(received[300 + k], kFirstReceived[k]) << k;
  }
  EXPECT_EQ(digest(received), kReceivedDigest);
}

// The tables come from the math library, which may be off by some units of the last place. No entry
// is so close to a tie that this could change its rounding.
void expect_rounded(long double exact, int32_t actual, long double margin) {
  EXPECT_EQ(std::llround(exact), actual);
  EXPECT_LT(std::abs(exact - static_cast<long double>(actual)), 0.5L - margin);
}

TEST(Channel, TablesDoNotDependOnTheMathLibrary) {
  constexpr long double kTurn = 2 * std::numbers::pi_v<long double>;
  for (size_t k = 0; k < sine_table().size(); ++k) {
    const long double angle = kTurn * static_cast<long double>(k) / kSineSteps;
    expect_rounded(std::sin(angle) * (1 << 20), sine_table()[k], 1e-7L);
  }
  for (size_t k = 0; k < kAngleSteps; ++k) {
    const long double angle = kTurn * (static_cast<long double>(k) + 0.5L) / kAngleSteps;
    expect_rounded(std::cos(angle) * 16'384, angle_table()[k].i, 1e-7L);
    expect_rounded(std::sin(angle) * 16'384, angle_table()[k].q, 1e-7L);
  }
}

// The radius belongs to v / 2^22 with -2 ln u as its square. Steps are found as the kernels do.
TEST(Channel, RadiusTableHoldsTheMeanOfEveryStep) {
  constexpr uint32_t kNumbers = 1U << kRadiusBits;
  const auto step_of = [](uint32_t v) {
    int exponent = 0;
    const float fraction = std::frexp(static_cast<float>(2 * v + 1), &exponent);  // [1/2, 1)
    return static_cast<uint32_t>(exponent - 1) * 256 + static_cast<uint32_t>(fraction * 512) - 256;
  };
  const auto integral = [](uint32_t v) -> long double {  // of -2 ln u from 0 to v / 2^22
    const long double u = std::ldexp(static_cast<long double>(v), -static_cast<int>(kRadiusBits));
    return v == 0 ? 0 : 2 * (u - u * std::log(u));
  };
  std::vector<bool> used(kRadiusSteps);
  double power = 0;
  for (uint32_t begin = 0; begin < kNumbers;) {
    const uint32_t step = step_of(begin);
    uint32_t end = begin + 1;
    while (end < kNumbers && step_of(end) == step) ++end;
    const long double square =
        std::ldexp(integral(end) - integral(begin), static_cast<int>(kRadiusBits)) / (end - begin);
    expect_rounded(std::ldexp(std::sqrt(square), 20), radius_table()[step], 1e-5L);
    EXPECT_FALSE(used[step]);
    used[step] = true;
    power += std::pow(std::ldexp(radius_table()[step], -20), 2) * (end - begin) / kNumbers;
    begin = end;
  }
  EXPECT_NEAR(power, 2, 1e-6);  // two components of variance 1
  for (uint32_t step = 0; step < kRadiusSteps; ++step) {
    EXPECT_EQ(radius_table()[step] != 0, used[step]) << step;
  }
}

// --- Kernels ---------------------------------------------------------------------------------

// The table that GSTACK_SIMD selects against the scalar one, up to the limits of every argument.
class KernelTest : public testing::Test {
 protected:
  int32_t draw(int32_t limit) {
    const auto range = static_cast<uint64_t>(2 * int64_t{limit} + 1);
    // Every fourth number is a limit.
    if (random_() % 4 == 0) return random_() % 2 == 0 ? limit : -limit;
    return static_cast<int32_t>(static_cast<int64_t>(random_() % range) - limit);
  }
  Block samples(int32_t limit) {
    Block block;
    for (cs16& x : block) {
      x = {static_cast<int16_t>(draw(limit)), static_cast<int16_t>(draw(limit))};
      if (limit == 32'767 && random_() % 8 == 0) x.i = -32'768;
      if (limit == 32'767 && random_() % 8 == 0) x.q = -32'768;
    }
    return block;
  }
  Factor factor() { return {draw(16'384), draw(16'384), static_cast<int>(random_() % 25)}; }
  BlockSum sums() {
    BlockSum sum{};
    for (int32_t& x : sum.i) x = draw(INT32_MAX);
    for (int32_t& x : sum.q) x = draw(INT32_MAX);
    return sum;
  }
  static void expect_equal(const BlockSum& a, const BlockSum& b) {
    EXPECT_EQ(a.i, b.i);
    EXPECT_EQ(a.q, b.q);
  }

  static constexpr int kRounds = 2000;
  const ChannelKernels& tested_ = channel_kernels();
  const ChannelKernels& scalar_ = channel_kernels_scalar;
  std::mt19937_64 random_{1};
};

TEST_F(KernelTest, ProductsAreTheSame) {
  for (int round = 0; round < kRounds; ++round) {
    const Block signal = samples(32'767), turn = samples(11'585);  // on or inside the unit circle
    std::array<cs16, kBlockSamples + 1> shifted{};
    cs16* const x = &shifted[round % 2 == 0 ? 0 : 1];  // no alignment is needed
    std::copy(signal.begin(), signal.end(), x);
    const Factor f = factor();
    BlockSum a = sums(), b = a;
    tested_.add_scaled(x, f, a);
    scalar_.add_scaled(x, f, b);
    expect_equal(a, b);
    tested_.add_turning(x, f, turn, a);
    scalar_.add_turning(x, f, turn, b);
    expect_equal(a, b);
  }
}

TEST_F(KernelTest, NoiseAndRoundingAreTheSame) {
  NoiseTables tables{};
  tables.angle = angle_table();
  for (size_t k = 0; k < kRadiusSteps; ++k) {
    tables.radius[k] = static_cast<int16_t>(radius_table()[k] >> 9);
  }
  for (int round = 0; round < kRounds; ++round) {
    RandomState state;
    for (auto& words : state) {
      for (uint32_t& word : words) word = static_cast<uint32_t>(random_());
    }
    BlockSum a = sums(), b = a;
    const int shift = static_cast<int>(random_() % 30);
    tested_.add_noise(state, tables, shift, a);
    scalar_.add_noise(state, tables, shift, b);
    expect_equal(a, b);
    Block x, y;
    tested_.round(a, x.data());
    scalar_.round(b, y.data());
    EXPECT_EQ(x, y);
  }
}

// --- One link --------------------------------------------------------------------------------

TEST(Channel, DefaultLinkChangesNothing) {
  std::vector<cs16> sent = white_samples(5000, 32'767, 1);
  sent[100] = {-32'768, -32'768};
  sent[101] = {32'767, -32'768};
  EXPECT_EQ(through({}, sent, 0, sent.size()), sent);
}

// The hub copies the samples of such a link. A second link that carries nothing makes it calculate.
TEST(Channel, ShortcutForPlainLinksGivesTheSameSamples) {
  const std::vector<cs16> sent = white_samples(3000, 32'767, 12);
  const auto received = [&](bool shortcut) {
    const std::shared_ptr<ChannelHub> hub = ChannelHub::create(2, kRate, 1).value();
    ChannelLink link;
    link.delay_samples = 77;
    hub->set_link(1, 0, link);
    if (!shortcut) hub->set_link(0, 0, {});
    std::vector<ChannelPort> ports;
    for (const uint32_t endpoint : {0U, 1U}) {
      ports.push_back(ChannelPort::attach(hub, endpoint).value());
      EXPECT_TRUE(ports.back().start(0, 1000));
      EXPECT_EQ(ports.back().reserve(0, 10'000), PortStatus::ok);
      if (endpoint == 1) {
        ports.back().put(100, std::span(sent).first(1000));
        ports.back().put(5000, sent);
      }
      ports.back().commit(10'000);
    }
    std::vector<cs16> out(10'000);
    for (SampleTime t = 0; t < 10'000; t += 625) {
      EXPECT_EQ(ports[0].receive(t, std::span(out).subspan(static_cast<size_t>(t), 625)),
                PortStatus::ok);
    }
    return out;
  };
  const std::vector<cs16> out = received(true);
  EXPECT_EQ(out, received(false));
  EXPECT_TRUE(std::equal(sent.begin(), sent.begin() + 1000, out.begin() + 177));
  EXPECT_TRUE(std::equal(sent.begin(), sent.end(), out.begin() + 5077));
}

TEST(Channel, OnlyLinksThatJustDelayArePlain) {
  const auto plain = [](auto change, std::unique_ptr<Fading> fading = nullptr) {
    ChannelLink link;
    change(link);
    return LinkPath(link, kRate, 1, std::move(fading)).is_plain();
  };
  EXPECT_TRUE(plain([](ChannelLink&) {}));
  EXPECT_TRUE(plain([](ChannelLink& l) { l.delay_samples = 5; }));
  EXPECT_FALSE(plain([](ChannelLink& l) { l.gain_db = -0.01F; }));
  EXPECT_FALSE(plain([](ChannelLink& l) { l.cfo_hz = 0.1F; }));
  EXPECT_FALSE(plain([](ChannelLink& l) {
    l.erase_probability = 0.01F;
    l.erase_samples = 100;
  }));
  EXPECT_FALSE(plain([](ChannelLink&) {}, std::make_unique<TwoTaps>()));
}

TEST(Channel, WholeSamplesOfDelayShiftTheSignal) {
  const std::vector<cs16> sent = white_samples(3000, 20'000, 2);
  for (const uint32_t delay : {1U, 63U, 64U, 65U, 1000U, kMaxLinkDelay}) {
    ChannelLink link;
    link.delay_samples = delay;
    const std::vector<cs16> received = through(link, sent, 0, delay + sent.size());
    EXPECT_TRUE(std::all_of(received.begin(), received.begin() + delay,
                            [](cs16 x) { return x == cs16{}; }));
    EXPECT_TRUE(std::equal(sent.begin(), sent.end(), received.begin() + delay)) << delay;
  }
}

// Delay, gain and frequency offset measured from the received signal, as a receiver would.
TEST(Channel, CorrelationFindsDelayGainAndFrequencyOffset) {
  const std::vector<cs16> sent = white_samples(200'000, 15'000, 3);
  for (const float cfo_hz : {0.0F, 350.0F, -7000.0F, 60'000.0F}) {
    ChannelLink link;
    link.delay_samples = 123;
    link.gain_db = -7.25F;
    link.cfo_hz = cfo_hz;
    const std::vector<cs16> received = through(link, sent, 0, sent.size());

    // Short enough that the largest offset turns by less than a quarter over the correlation.
    size_t best = 0;
    double peak = 0;
    for (size_t lag = 0; lag < 400; ++lag) {
      const double level = std::abs(correlate(std::span(received).subspan(lag), {sent.data(), 64}));
      if (level > peak) {
        peak = level;
        best = lag;
      }
    }
    EXPECT_EQ(best, 123U) << cfo_hz;

    const std::span<const cs16> aligned = std::span(received).subspan(123);
    const double gain_db =
        10 * std::log10(energy(aligned.first(100'000)) / energy({sent.data(), 100'000}));
    EXPECT_NEAR(gain_db, -7.25, 0.001) << cfo_hz;

    // Between two probes d samples apart the phase of the correlation advances by 2 pi f d / fs,
    // here by less than half a turn. The probes are 32 samples long, so their centres of energy
    // may be a sample off, 1e-5 of the whole length.
    double phase = 0;
    cf64 before = correlate(aligned, {sent.data(), 32});
    size_t steps = 0;
    for (size_t at = 128; at + 32 <= 131'072; at += 128) {
      const cf64 now = correlate(aligned.subspan(at), {sent.data() + at, 32});
      phase += std::arg(now * std::conj(before));
      before = now;
      ++steps;
    }
    const double measured_hz =
        phase / (2 * std::numbers::pi) / static_cast<double>(steps * 128) * kRate;
    const double exact_hz = static_cast<double>(cfo_hz);
    EXPECT_NEAR(measured_hz, exact_hz, 0.01 + 1e-5 * std::abs(exact_hz)) << cfo_hz;
  }
}

// Every sample against the formula in double precision: g * exp(2 pi j f t / fs) * x(t - delay).
TEST(Channel, EverySampleFollowsTheFormula) {
  const std::vector<cs16> sent = white_samples(20'000, 32'767, 4);
  for (const float gain_db : {0.0F, -3.0F, -20.0F, -45.5F, -90.0F}) {
    for (const float cfo_hz : {0.0F, 911.0F, -123'456.0F, kRate / 2.0F}) {
      ChannelLink link;
      link.delay_samples = 77;
      link.gain_db = gain_db;
      link.cfo_hz = cfo_hz;
      const std::vector<cs16> received = through(link, sent, 0, sent.size());
      const double gain = std::pow(10.0, static_cast<double>(gain_db) / 20);
      double worst = 0;
      for (size_t t = 77; t < sent.size(); ++t) {
        const double turns = static_cast<double>(cfo_hz) * static_cast<double>(t) / kRate;
        const cf64 expected = std::polar(gain, 2 * std::numbers::pi * std::fmod(turns, 1.0)) *
                              to_double(sent[t - 77]);
        // The channel clips each component at the range of 16 bits.
        const auto clip = [](double x) { return std::clamp(x, -32'768.0, 32'767.0); };
        worst = std::max({worst, std::abs(clip(expected.real()) - received[t].i),
                          std::abs(clip(expected.imag()) - received[t].q)});
      }
      // Half a bit of rounding, and 14-bit factors: at most 1.5 * 2^-14 of full scale per factor.
      EXPECT_LT(worst, 0.51 + 46'341 * gain * 3 / 16'384) << gain_db << " dB, " << cfo_hz << " Hz";
    }
  }
}

TEST(Channel, PhaseStaysExactAfterDays) {
  // 10^13 samples are five days. 2^-10 of the sample rate has a period of 1024 samples.
  constexpr SampleTime kStart = 10'000'000'000'000 / 1024 * 1024;
  const std::vector<cs16> sent(4096, cs16{16'000, 0});
  SampleRing ring;
  ring.put(kStart, sent);
  ChannelLink link;
  link.cfo_hz = kRate / 1024.0F;
  const LinkPath path(link, kRate, 1, nullptr);
  const std::vector<cs16> received =
      pass(ring, kStart + 4096, &path, NoiseSource(), kStart, sent.size());
  for (size_t t = 0; t < received.size(); ++t) {
    const double angle = 2 * std::numbers::pi * static_cast<double>(t % 1024) / 1024;
    ASSERT_NEAR(received[t].i, 16'000 * std::cos(angle), 2.5) << t;
    ASSERT_NEAR(received[t].q, 16'000 * std::sin(angle), 2.5) << t;
  }
}

TEST(Channel, LinksAddUpAndClipAtSixteenBits) {
  const std::vector<cs16> a(64, cs16{30'000, -30'000}), b(64, cs16{10'000, 1000});
  SampleRing ring_a, ring_b;
  ring_a.put(0, a);
  ring_b.put(0, b);
  const LinkPath path({}, kRate, 1, nullptr);
  BlockSum sum{};
  path.add(ring_a, 64, 0, sum);
  path.add(ring_b, 64, 0, sum);
  Block out;
  channel_kernels().round(sum, out.data());
  EXPECT_EQ(out[5], (cs16{32'767, -29'000}));
  path.add(ring_a, 64, 0, sum);
  channel_kernels().round(sum, out.data());
  EXPECT_EQ(out[63], (cs16{32'767, -32'768}));
}

TEST(Channel, RejectsImpossibleLinks) {
  const auto problem = [](auto change) {
    ChannelLink link;
    change(link);
    return LinkPath::check(link, kRate).value_or("");
  };
  const float nan = std::numeric_limits<float>::quiet_NaN();
  EXPECT_EQ(problem([](ChannelLink&) {}), "");
  EXPECT_EQ(problem([](ChannelLink& l) { l.gain_db = -std::numeric_limits<float>::infinity(); }),
            "");
  EXPECT_NE(problem([](ChannelLink& l) { l.delay_samples = kMaxLinkDelay + 1; }), "");
  EXPECT_NE(problem([](ChannelLink& l) { l.gain_db = 31; }), "");
  EXPECT_NE(problem([&](ChannelLink& l) { l.gain_db = nan; }), "");
  EXPECT_NE(problem([](ChannelLink& l) { l.cfo_hz = kRate; }), "");
  EXPECT_NE(problem([&](ChannelLink& l) { l.cfo_hz = nan; }), "");
  EXPECT_NE(problem([](ChannelLink& l) { l.noise_dbfs = 11; }), "");
  EXPECT_NE(problem([](ChannelLink& l) { l.doppler_hz = -1; }), "");
  EXPECT_NE(problem([](ChannelLink& l) {
              l.erase_probability = 1.5F;
              l.erase_samples = 1;
            }),
            "");
  EXPECT_NE(problem([&](ChannelLink& l) {
              l.erase_probability = nan;
              l.erase_samples = 1;
            }),
            "");
  EXPECT_NE(problem([](ChannelLink& l) { l.erase_probability = 0.5F; }), "");
}

// --- Erased blocks ---------------------------------------------------------------------------

std::vector<bool> erased_blocks(float probability, uint32_t block, uint64_t key, size_t blocks) {
  const std::vector<cs16> ones(block * blocks, cs16{1000, 1000});
  ChannelLink link;
  link.erase_probability = probability;
  link.erase_samples = block;
  SampleRing ring;
  ring.put(0, ones);
  const LinkPath path(link, kRate, key, nullptr);
  const std::vector<cs16> received = pass(ring, kAllSent, &path, NoiseSource(), 0, ones.size());
  std::vector<bool> erased;
  for (size_t b = 0; b < blocks; ++b) {
    const cs16 first = received[b * block];
    EXPECT_TRUE(first == cs16{} || first == (cs16{1000, 1000}));
    EXPECT_TRUE(std::all_of(received.begin() + static_cast<ptrdiff_t>(b * block),
                            received.begin() + static_cast<ptrdiff_t>((b + 1) * block),
                            [&](cs16 x) { return x == first; }));
    erased.push_back(first == cs16{});
  }
  return erased;
}

TEST(Channel, ErasesWholeBlocksWithTheGivenProbability) {
  constexpr size_t kBlocks = 100'000;
  for (const float probability : {0.01F, 0.1F, 0.5F, 0.9F}) {
    const std::vector<bool> erased = erased_blocks(probability, 5, 99, kBlocks);
    const auto count = static_cast<double>(std::count(erased.begin(), erased.end(), true));
    const double p = static_cast<double>(probability);
    // Four standard deviations of the binomial distribution.
    EXPECT_NEAR(count / kBlocks, p, 4 * std::sqrt(p * (1 - p) / kBlocks)) << probability;
    // Neighbours are independent: both erased with probability p^2.
    double pairs = 0;
    for (size_t b = 0; b + 1 < kBlocks; ++b) pairs += erased[b] && erased[b + 1] ? 1 : 0;
    EXPECT_NEAR(pairs / kBlocks, p * p, 6 * std::sqrt(p * p / kBlocks)) << probability;
  }
  const std::vector<bool> all = erased_blocks(1, 7, 1, 1000), none = erased_blocks(0, 7, 1, 1000);
  EXPECT_EQ(std::count(all.begin(), all.end(), true), 1000);
  EXPECT_EQ(std::count(none.begin(), none.end(), true), 0);
}

TEST(Channel, ErasedBlocksDependOnTheKeyAndTheTimeOfSendingOnly) {
  const std::vector<bool> once = erased_blocks(0.5F, 100, 7, 500);
  EXPECT_EQ(erased_blocks(0.5F, 100, 7, 500), once);
  EXPECT_NE(erased_blocks(0.5F, 100, 8, 500), once);

  // A delay moves the gaps with the signal: a slot is lost as a whole.
  const std::vector<cs16> ones(50'000, cs16{1000, 1000});
  ChannelLink link;
  link.erase_probability = 0.5F;
  link.erase_samples = 100;
  link.delay_samples = 41;
  SampleRing ring;
  ring.put(0, ones);
  const LinkPath path(link, kRate, 7, nullptr);
  const std::vector<cs16> received = pass(ring, kAllSent, &path, NoiseSource(), 41, ones.size());
  for (size_t t = 0; t < ones.size(); ++t) ASSERT_EQ(received[t] == cs16{}, once[t / 100]) << t;
}

// --- Noise -----------------------------------------------------------------------------------

constexpr double kFullScale = 32'768;

std::vector<cs16> noise_samples(double dbfs, uint64_t key, size_t count) {
  return pass(SampleRing(), 0, nullptr, NoiseSource(std::pow(10.0, dbfs / 10), key), 0, count);
}

TEST(Noise, HasTheGivenPower) {
  constexpr size_t kCount = 1U << 20;
  for (const double dbfs : {-70.0, -40.0, -20.5, -12.0}) {
    const std::vector<cs16> n = noise_samples(dbfs, 5, kCount);
    // Rounding to whole bits adds 1/12 per component.
    const double expected = kFullScale * kFullScale * std::pow(10.0, dbfs / 10) + 1.0 / 6;
    // The power of n complex samples spreads by 1/sqrt(n).
    EXPECT_NEAR(energy(n) / kCount / expected, 1.0, 4 / std::sqrt(double{kCount})) << dbfs;
    cf64 mean = 0;
    for (const cs16 x : n) mean += to_double(x);
    EXPECT_LT(std::abs(mean) / kCount, 4 * std::sqrt(expected / kCount)) << dbfs;
  }
  // Below the resolution of the arithmetic, and none at all.
  EXPECT_EQ(energy(noise_samples(-200, 5, 6400)), 0);
  EXPECT_EQ(energy(noise_samples(-std::numeric_limits<double>::infinity(), 5, 6400)), 0);
}

TEST(Noise, IsNormallyDistributed) {
  constexpr size_t kCount = 1U << 20;
  const std::vector<cs16> n = noise_samples(-20, 11, kCount);
  const double sigma = kFullScale * std::pow(10.0, -1.0) / std::numbers::sqrt2;
  std::vector<double> values;
  for (const cs16 x : n) {
    values.push_back(x.i / sigma);
    values.push_back(x.q / sigma);
  }
  std::sort(values.begin(), values.end());
  const auto total = static_cast<double>(values.size());
  double distance = 0, fourth = 0;
  for (size_t k = 0; k < values.size(); ++k) {
    const double exact = std::erfc(-values[k] / std::numbers::sqrt2) / 2;
    distance = std::max(distance, std::abs(exact - static_cast<double>(k) / total));
    fourth += std::pow(values[k], 4);
  }
  // Kolmogorov-Smirnov at the 1 % level, plus the step of one bit: 0.4 / sigma.
  EXPECT_LT(distance, 1.63 / std::sqrt(total) + 0.4 / sigma);
  // The fourth moment of a normal variable is 3, its estimate spreads by sqrt(96 / n).
  EXPECT_NEAR(fourth / total, 3.0, 4 * std::sqrt(96 / total) + 0.005);
  // The tails: 6.334e-5 of the values lie beyond 4 sigma and 5.733e-7 beyond 5 sigma.
  const auto beyond = [&](double limit) {
    return static_cast<double>(
        std::count_if(values.begin(), values.end(), [&](double v) { return std::abs(v) > limit; }));
  };
  EXPECT_NEAR(beyond(4), 6.334e-5 * total, 4 * std::sqrt(6.334e-5 * total));
  EXPECT_LE(beyond(5), 1.2 + 4 * std::sqrt(1.2));
}

TEST(Noise, IsWhiteAndDiffersBetweenReceivers) {
  constexpr size_t kCount = 1U << 18;
  const std::vector<cs16> a = noise_samples(-20, 21, kCount + 1000),
                          b = noise_samples(-20, 22, kCount);
  const std::span<const cs16> first = std::span(a).first(kCount);
  const double limit = 5 * energy(first) / std::sqrt(double{kCount});
  for (const size_t lag : {1U, 2U, 4U, 8U, 16U, 32U, 63U, 64U, 65U, 128U, 512U, 1000U}) {
    EXPECT_LT(std::abs(correlate(std::span(a).subspan(lag), first)), limit) << lag;
  }
  EXPECT_LT(std::abs(correlate(b, first)), limit);
  double product = 0;  // of the two components of one sample
  for (const cs16 x : first) product += static_cast<double>(x.i) * x.q;
  EXPECT_LT(std::abs(product), limit);
  EXPECT_EQ(noise_samples(-20, 21, 1000), std::vector<cs16>(a.begin(), a.begin() + 1000));
}

// --- Ring ------------------------------------------------------------------------------------

TEST(SampleRing, KeepsWhatWasPutAndNothingElse) {
  SampleRing ring;
  const std::vector<cs16> x = white_samples(500, 1000, 6);
  // Long after, long before and around the origin; pieces that begin and end inside of blocks.
  for (const SampleTime t : {SampleTime{-1000}, SampleTime{1003}, SampleTime{1} << 45}) {
    ring.put(t, std::span(x).first(100));
    ring.put(t + 150, std::span(x).subspan(100, 77));
    ring.seal(t + 230);
    std::vector<cs16> expected(400);
    std::copy_n(x.begin(), 100, expected.begin() + 50);
    std::copy_n(x.begin() + 100, 77, expected.begin() + 200);
    for (int64_t at = -50; at + kBlockSamples <= 350; ++at) {
      Block out;
      out.fill({1, 1});
      const bool any = ring.copy(t + at, t + 230, out);
      if (!any) out.fill({});
      ASSERT_TRUE(std::equal(out.begin(), out.end(), expected.begin() + 50 + at)) << t << " " << at;
    }
  }
}

TEST(SampleRing, OldBlocksDoNotShowUpAgain) {
  SampleRing ring;
  const std::vector<cs16> x(SampleRing::kSamples, cs16{7, 7});
  ring.put(0, x);
  Block out;
  // One turn later nothing was put yet, half a turn later the first half was replaced.
  EXPECT_FALSE(ring.copy(SampleRing::kSamples, kAllSent, out));
  ring.put(SampleRing::kSamples, std::span(x).first(SampleRing::kSamples / 2));
  EXPECT_FALSE(ring.copy(0, kAllSent, out));
  EXPECT_TRUE(ring.copy(SampleRing::kSamples / 2, kAllSent, out));
  EXPECT_TRUE(ring.copy(SampleRing::kSamples, kAllSent, out));
}

// --- Fading hook -----------------------------------------------------------------------------

TEST(Channel, FadingIsAFilterThatChangesPerBlock) {
  const std::vector<cs16> sent = white_samples(1280, 8000, 8);
  SampleRing ring;
  ring.put(0, sent);
  ChannelLink link;
  link.delay_samples = 10;
  const LinkPath path(link, kRate, 1, std::make_unique<TwoTaps>());
  const std::vector<cs16> received = pass(ring, 1280, &path, NoiseSource(), 0, 1280);
  const auto x = [&](size_t t, size_t delay) {
    return t < delay ? cf64(0) : to_double(sent[t - delay]);
  };
  for (size_t t = 0; t < sent.size(); ++t) {
    const cf64 expected = 0.5 * x(t, 10) + cf64(0, t < 640 ? 1 : -2) * x(t, 110);
    ASSERT_LE(std::abs(expected.real() - received[t].i), 0.51) << t;
    ASSERT_LE(std::abs(expected.imag() - received[t].q), 0.51) << t;
  }
}

TEST(Channel, LongFiltersReadAllOfTheSignalTheyNeed) {
  const std::vector<cs16> sent = white_samples(6000, 8000, 9);
  SampleRing ring;
  ring.put(0, sent);
  for (const uint32_t delay : {0U, 1U, 63U}) {  // the start of the filter within a block
    ChannelLink link;
    link.delay_samples = delay;
    const LinkPath path(link, kRate, 1, std::make_unique<LongFilter>());
    const std::vector<cs16> received = pass(ring, 6000, &path, NoiseSource(), 0, 11'000);
    const auto x = [&](size_t t, size_t late) {
      return t < late || t - late >= sent.size() ? cf64(0) : to_double(sent[t - late]);
    };
    for (size_t t = 0; t < received.size(); ++t) {
      const cf64 expected = 0.5 * x(t, delay) - 0.25 * x(t, delay + 1001) +
                            cf64(0, 1) * x(t, delay + size_t{kMaxTapDelay});
      ASSERT_LE(std::abs(expected.real() - received[t].i), 0.51) << t;
      ASSERT_LE(std::abs(expected.imag() - received[t].q), 0.51) << t;
    }
  }
}

}  // namespace
}  // namespace gstack::radio
