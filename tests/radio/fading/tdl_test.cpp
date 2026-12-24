// The arithmetic and the limits of the fading channels, with every kind of kernels.

#include "radio/loopback/fading/tdl.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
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
#include "radio/loopback/kernels.h"
#include "tests/common/rt_guard/require.h"
#include "tests/radio/fading/tools.h"
#include "tests/radio/loopback/signals.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::radio {
namespace {

// --- Same bytes everywhere -------------------------------------------------------------------

struct GainDigest {
  TdlProfile profile;
  uint32_t rate;
  uint32_t doppler_hz;
  size_t taps;
  uint64_t digest;
};

// Values of reference.py, which computes the same gains with Python integers.
// clang-format off
constexpr GainDigest kGainDigests[] = {
    {TdlProfile::tdla30, 23040000, 10, 17, 0xC040D431C48B1ABC},
    {TdlProfile::tdla30, 46080000, 10, 23, 0x5A2A6C218F3024DB},
    {TdlProfile::tdlb100, 23040000, 400, 20, 0x6083DFC3EE99B1A3},
    {TdlProfile::tdlb100, 46080000, 400, 32, 0x837792DC4E133680},
    {TdlProfile::tdlc300, 23040000, 1200, 40, 0x2CEAA4B93744C235},
    {TdlProfile::tdlc300, 46080000, 1200, 50, 0xF40071EDFCCB7BE4},
};
constexpr uint64_t kFadedDigest = 0x773BBD1215F55F33;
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

TEST(Tdl, GainsMatchTheReferenceBitByBit) {
  std::vector<SampleTime> times = {-70 * SampleTime{kBlockSamples}};
  for (int64_t block = -3; block < 20; ++block) times.push_back(block * kBlockSamples);
  times.push_back(((int64_t{1} << 38) + 5) * kBlockSamples);  // over four days
  for (const GainDigest& expected : kGainDigests) {
    const auto fading = fading_of(expected.profile, static_cast<float>(expected.doppler_hz),
                                  expected.rate, 0x0123456789ABCDEF);
    std::vector<cs16> samples;
    for (const uint32_t delay : fading->tap_delays()) {
      samples.push_back({static_cast<int16_t>(delay), 0});
    }
    EXPECT_EQ(samples.size(), expected.taps);
    for (const SampleTime t : times) {
      const std::vector<cs16> gains = gains_at(*fading, t);
      samples.insert(samples.end(), gains.begin(), gains.end());
    }
    EXPECT_EQ(digest(samples), expected.digest)
        << static_cast<int>(expected.profile) << " at " << expected.rate;
  }
}

// The whole link with every other impairment on top. This test runs once with the scalar kernels
// and once with those of the machine, and both have to give the bytes of the reference.
TEST(Tdl, FadedSignalMatchesTheReferenceBitByBit) {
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
  link.tdl_profile = static_cast<uint8_t>(TdlProfile::tdlc300);
  link.doppler_hz = 100;
  link.erase_probability = 0.25F;
  link.erase_samples = 50;
  for (const size_t piece : {1000U, 250U, 40U}) {  // the size of the packets does not matter
    const std::shared_ptr<ChannelHub> hub = ChannelHub::create(2, kRate20, 20'260'117).value();
    hub->set_link(1, 0, link);
    std::vector<ChannelPort> ports;
    for (const uint32_t endpoint : {0U, 1U}) {
      Result<ChannelPort> port = ChannelPort::attach(hub, endpoint);
      ASSERT_TRUE(port) << port.error().message;
      ports.push_back(std::move(port).value());
      ASSERT_TRUE(ports.back().start(-200, 1000));
      ASSERT_EQ(ports.back().reserve(0, 2000), PortStatus::ok);
      if (endpoint == 1) ports.back().put(0, sent);
      ports.back().commit(2000);
    }
    std::vector<cs16> received(1000);
    for (size_t at = 0; at < received.size(); at += piece) {
      const rt::RtScope scope;
      ASSERT_EQ(ports[0].receive(static_cast<SampleTime>(at) - 200,
                                 std::span(received).subspan(at, piece)),
                PortStatus::ok);
    }
    EXPECT_EQ(digest(received), kFadedDigest) << piece;
  }
}

TEST(Tdl, GainsDependOnTheKeyAndTheTimeOnly) {
  const auto once = fading_of(TdlProfile::tdlb100, 400, kRate20, 5);
  const auto again = fading_of(TdlProfile::tdlb100, 400, kRate20, 5);
  const auto other = fading_of(TdlProfile::tdlb100, 400, kRate20, 6);
  std::vector<std::vector<cs16>> forwards;
  constexpr int64_t kBlocks = 200;
  for (int64_t b = 0; b < kBlocks; ++b) {
    forwards.push_back(gains_at(*once, (b - 100) * kBlockSamples));
  }
  for (int64_t n = 0; n < kBlocks; ++n) {  // 77 and 200 have no common factor
    const int64_t b = n * 77 % kBlocks;
    ASSERT_EQ(gains_at(*again, (b - 100) * kBlockSamples), forwards[static_cast<size_t>(b)]) << b;
    ASSERT_NE(gains_at(*other, (b - 100) * kBlockSamples), forwards[static_cast<size_t>(b)]) << b;
  }
}

// --- Set-up ----------------------------------------------------------------------------------

TEST(Tdl, WithoutDopplerTheChannelStandsStill) {
  const auto fading = fading_of(TdlProfile::tdla30, 0, kRate20, 3);
  const std::vector<cs16> gains = gains_at(*fading, 0);
  EXPECT_GT(energy(gains), 0);
  for (const SampleTime t : {SampleTime{-64}, SampleTime{64} * 12'345, SampleTime{1} << 50}) {
    EXPECT_EQ(gains_at(*fading, t), gains) << t;
  }
}

// No jumps, also where one line of the interpolation meets the next: per block a wave of f_D turns
// by 2 pi f_D 64 / fs, and the gain of a tap by no more than that times the sum of all amplitudes.
TEST(Tdl, GainsMoveSmoothly) {
  const auto fading = fading_of(TdlProfile::tdlc300, 1200, kRate20, 9);
  std::vector<cs16> before = gains_at(*fading, 0);
  double largest = 0;
  for (int64_t block = 1; block < 20'000; ++block) {
    const std::vector<cs16> now = gains_at(*fading, block * kBlockSamples);
    for (size_t tap = 0; tap < now.size(); ++tap) {
      largest = std::max(largest, std::abs(to_double(now[tap]) - to_double(before[tap])));
    }
    before = now;
  }
  const double turn = 2 * std::numbers::pi * 1200 * 64 / kRate20;
  EXPECT_GT(largest, 0.5 * turn * 4096);
  EXPECT_LT(largest, 4 * turn * 4096);
}

TEST(Tdl, RejectsWhatItCannotDo) {
  const auto problem = [](uint8_t profile, float doppler_hz, uint32_t rate) {
    const Result<std::unique_ptr<Fading>> made = make_fading(profile, doppler_hz, rate, 1);
    return made ? std::string() : made.error().message;
  };
  for (const uint8_t profile : {uint8_t{1}, uint8_t{2}, uint8_t{3}}) {
    for (const uint32_t rate : {500'000U, 15'360'000U, 30'720'000U, kRate20, kRate40}) {
      const uint32_t whole = rate / kFadingDopplerRatio;
      const auto highest = static_cast<float>(whole);
      EXPECT_EQ(problem(profile, highest, rate), "") << int{profile} << " " << rate;
      EXPECT_NE(problem(profile, highest + 1, rate), "") << int{profile} << " " << rate;
    }
  }
  EXPECT_NE(problem(0, 10, kRate20), "");
  EXPECT_NE(problem(4, 10, kRate20), "");
  EXPECT_NE(problem(1, -1, kRate20), "");
  EXPECT_NE(problem(1, std::numeric_limits<float>::quiet_NaN(), kRate20), "");
  EXPECT_NE(problem(1, 0, 0), "");
  EXPECT_NE(problem(3, 10, 122'880'000).find("74 taps"), std::string::npos);
  EXPECT_NE(problem(3, 10, 2'000'000'000).find("too long"), std::string::npos);

  const std::shared_ptr<ChannelHub> hub = ChannelHub::create(2, kRate20, 1).value();
  ChannelLink link;
  link.tdl_profile = 9;
  hub->set_link(0, 1, link);
  const Result<ChannelPort> port = ChannelPort::attach(hub, 1);
  ASSERT_FALSE(port);
  EXPECT_NE(port.error().message.find("tdl_profile 9"), std::string::npos) << port.error().message;
}

}  // namespace
}  // namespace gstack::radio
