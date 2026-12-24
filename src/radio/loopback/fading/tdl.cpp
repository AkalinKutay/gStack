#include "radio/loopback/fading/tdl.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <numbers>
#include <span>
#include <string>
#include <utility>

#include "common/result.h"
#include "common/rt/rt_path.h"
#include "radio/loopback/channel.h"
#include "radio/loopback/fading.h"

namespace gstack::radio {
namespace {

constexpr size_t kPaths = 12;

struct DelayProfile {
  const char* name;
  std::array<uint16_t, kPaths> delay_ns;
  std::array<double, kPaths> power_db;  // relative to the strongest path
};

// TS 38.104 V17.23.0 Tables G.2.1.1-2, -3 and -4, in the order of TdlProfile
constexpr std::array<DelayProfile, 3> kProfiles = {{
    {"TDLA30",
     {0, 10, 15, 20, 25, 50, 65, 75, 105, 135, 150, 290},
     {-15.5, 0, -5.1, -5.1, -9.6, -8.2, -13.1, -11.5, -11.0, -16.2, -16.6, -26.2}},
    {"TDLB100",
     {0, 10, 20, 30, 35, 45, 55, 120, 170, 245, 330, 480},
     {0, -2.2, -0.6, -0.6, -0.3, -1.2, -5.9, -2.2, -0.8, -6.3, -7.5, -7.1}},
    {"TDLC300",
     {0, 65, 70, 190, 195, 200, 240, 325, 520, 1045, 1510, 2595},
     {-6.9, 0, -7.7, -2.5, -2.4, -9.9, -8.0, -6.6, -7.1, -13.0, -14.2, -16.0}},
}};

// --- Interpolation filter: sinc with a Kaiser window -------------------------------------------

constexpr uint32_t kFilterTaps = 2 * (kFadingDelay + 1);
constexpr double kKaiserBeta = 4.25;  // smallest error within kFadingBandwidth
// Taps with less mean power than this part of the whole channel only cost time.
constexpr double kMinTapPower = 1e-5;

// Weight of the sample that is x samples away from the path, |x| <= kFilterTaps / 2.
double interpolation(double x) noexcept {
  if (x == 0) return 1;
  const double edge = 2 * x / kFilterTaps, angle = std::numbers::pi * x;
  const double window = std::cyl_bessel_i(0.0, kKaiserBeta * std::sqrt(1 - edge * edge)) /
                        std::cyl_bessel_i(0.0, kKaiserBeta);
  return std::sin(angle) / angle * window;
}

// --- Time variation: a sum of sinusoids --------------------------------------------------------

// Every path is the sum of kSinusoids waves of equal power that arrive evenly spread around the
// receiver, with random phases: its Doppler spectrum is the classical one and its amplitude is
// close to Rayleigh. All phases are 64-bit fractions of a turn, so the channel is exact at any time
// and can be computed for any time directly.
constexpr uint32_t kSinusoids = 32;
constexpr int kSinusoidBits = std::countr_zero(kSinusoids);

// The gains are computed every 512 samples and interpolated along straight lines. At the highest
// Doppler frequency a wave turns by 1/32 of a circle meanwhile; the line is then off by 0.5 %.
constexpr int kBlockBits = std::countr_zero(kBlockSamples);
constexpr int kStepBits = 9;
constexpr int32_t kStepBlocks = 1 << (kStepBits - kBlockBits);
static_assert((1U << kStepBits) * 32 == kFadingDopplerRatio);

constexpr int kSineBits = 20;     // fraction of sine_table()
constexpr int kWeightBits = 24;   // fraction of TdlFading::weights_
constexpr int kLineBits = 20;     // fraction of TdlFading::Line
constexpr int kGainBits = 12;     // fraction of Fading::gains()
constexpr int kDopplerBits = 44;  // turns per step; with a cosine of kSineBits the 64 of a phase

struct Turn {
  int32_t re, im;  // kSineBits
};

// e^(j phase); 2^64 is one turn. As in channel.cpp, straight lines between the steps of the table.
Turn turn_of(uint64_t phase, const int32_t* sine) noexcept {
  constexpr int kIndexBits = std::countr_zero(kSineSteps);
  constexpr int kFractionBits = 16;
  const size_t index = phase >> (64 - kIndexBits);
  const auto fraction = static_cast<int32_t>((phase << kIndexBits) >> (64 - kFractionBits));
  const auto at = [&](size_t k) {
    constexpr int32_t kHalf = 1 << (kFractionBits - 1);
    return sine[k] + (((sine[k + 1] - sine[k]) * fraction + kHalf) >> kFractionBits);
  };
  return {at(index + kSineSteps / 4), at(index)};
}

// Used by one thread at a time, as the LinkPath that owns it: gains() keeps the last two points.
class TdlFading final : public Fading {
 public:
  // The arguments have passed make_fading().
  TdlFading(const DelayProfile& profile, double doppler_hz, uint32_t sample_rate_hz, uint64_t key);

  size_t taps_needed() const noexcept { return taps_needed_; }

  std::span<const uint32_t> tap_delays() const noexcept override {
    return std::span(delays_).first(taps_);
  }
  GSTACK_RT void gains(SampleTime t, std::span<cs16> out) const noexcept override;

 private:
  struct Line {  // the gains at one of the points
    std::array<int32_t, kMaxFadingTaps> i, q;
  };

  void set_taps(const DelayProfile& profile, uint32_t sample_rate_hz);
  GSTACK_RT void compute(int64_t step, Line& line) const noexcept;

  size_t taps_needed_ = 0, taps_ = 0;
  std::array<uint32_t, kMaxFadingTaps> delays_{};
  std::array<std::array<int32_t, kPaths>, kMaxFadingTaps> weights_{};  // by tap and path
  std::array<std::array<uint64_t, kSinusoids>, kPaths> phase_{};       // at sample 0
  std::array<std::array<uint64_t, kSinusoids>, kPaths> advance_{};     // per step

  mutable int64_t step_ = std::numeric_limits<int64_t>::min();  // of lines_[first_]
  mutable size_t first_ = 0;
  mutable std::array<Line, 2> lines_{};
};

TdlFading::TdlFading(const DelayProfile& profile, double doppler_hz, uint32_t sample_rate_hz,
                     uint64_t key) {
  set_taps(profile, sample_rate_hz);

  const int64_t doppler =
      std::llround(std::ldexp(doppler_hz / sample_rate_hz, kStepBits + kDopplerBits));
  const int32_t* const sine = sine_table().data();
  constexpr uint64_t kSpacing = uint64_t{1} << (64 - kSinusoidBits);
  for (size_t p = 0; p < kPaths; ++p) {
    // Every path has angles of its own: with common ones, two paths would keep the correlation that
    // their phases give them forever. The offset stays between 1/8 and 3/8 of the spacing: near 0
    // and 1/2 the angles a and -a would both occur, and these have the same Doppler frequency.
    const uint64_t offset = kSpacing / 8 + (splitmix64(key, p) >> (kSinusoidBits + 2));
    for (size_t n = 0; n < kSinusoids; ++n) {
      const int64_t cosine = turn_of(kSpacing * n + offset, sine).re;
      advance_[p][n] = static_cast<uint64_t>(doppler * cosine);
      phase_[p][n] = splitmix64(key, kPaths + p * kSinusoids + n);
    }
  }
}

void TdlFading::set_taps(const DelayProfile& profile, uint32_t sample_rate_hz) {
  std::array<double, kPaths> power{};
  double total = 0;
  for (size_t p = 0; p < kPaths; ++p) {
    power[p] = std::pow(10.0, profile.power_db[p] / 10);
    total += power[p];
  }
  std::array<double, kPaths> delay{};  // samples
  for (size_t p = 0; p < kPaths; ++p) {
    delay[p] = static_cast<double>(uint64_t{profile.delay_ns[p]} * sample_rate_hz) / 1e9;
  }
  const uint32_t end = static_cast<uint32_t>(delay.back()) + kFilterTaps;
  for (uint32_t tap = 0; tap < end; ++tap) {
    std::array<double, kPaths> weight{};
    double tap_power = 0;
    for (size_t p = 0; p < kPaths; ++p) {
      const auto first = static_cast<uint32_t>(delay[p]);
      if (tap < first || tap >= first + kFilterTaps) continue;
      weight[p] = interpolation(static_cast<double>(tap) - kFadingDelay - delay[p]) *
                  std::sqrt(power[p] / total);
      tap_power += weight[p] * weight[p];
    }
    if (tap_power < kMinTapPower) continue;
    if (++taps_needed_ > kMaxFadingTaps) continue;
    delays_[taps_] = tap;
    for (size_t p = 0; p < kPaths; ++p) {
      weights_[taps_][p] = static_cast<int32_t>(
          std::lround(std::ldexp(weight[p] / std::sqrt(double{kSinusoids}), kWeightBits)));
    }
    ++taps_;
  }
}

void TdlFading::compute(int64_t step, Line& line) const noexcept {
  const int32_t* const sine = sine_table().data();
  std::array<int32_t, kPaths> path_i{}, path_q{};
  for (size_t p = 0; p < kPaths; ++p) {
    for (size_t n = 0; n < kSinusoids; ++n) {
      const Turn wave = turn_of(phase_[p][n] + advance_[p][n] * static_cast<uint64_t>(step), sine);
      path_i[p] += wave.re;
      path_q[p] += wave.im;
    }
  }
  constexpr int kDown = kWeightBits + kSineBits - kLineBits;
  for (size_t tap = 0; tap < taps_; ++tap) {
    int64_t i = int64_t{1} << (kDown - 1), q = i;
    for (size_t p = 0; p < kPaths; ++p) {
      i += int64_t{weights_[tap][p]} * path_i[p];
      q += int64_t{weights_[tap][p]} * path_q[p];
    }
    line.i[tap] = static_cast<int32_t>(i >> kDown);
    line.q[tap] = static_cast<int32_t>(q >> kDown);
  }
}

void TdlFading::gains(SampleTime t, std::span<cs16> out) const noexcept {
  const int64_t step = t >> kStepBits;
  if (step != step_) {
    if (step == step_ + 1) {
      first_ ^= 1;
    } else {
      compute(step, lines_[first_]);
    }
    compute(step + 1, lines_[first_ ^ 1]);
    step_ = step;
  }
  const Line &from = lines_[first_], &to = lines_[first_ ^ 1];
  const auto part = static_cast<int32_t>((t >> kBlockBits) & (kStepBlocks - 1));
  const auto between = [part](int32_t a, int32_t b) {
    constexpr int kDown = kLineBits - kGainBits + kStepBits - kBlockBits;
    const int32_t sum = a * (kStepBlocks - part) + b * part;
    // The limit is beyond any peak that will ever occur, 18 dB above the mean.
    return static_cast<int16_t>(std::clamp((sum + (1 << (kDown - 1))) >> kDown,
                                           int32_t{std::numeric_limits<int16_t>::min()},
                                           int32_t{std::numeric_limits<int16_t>::max()}));
  };
  for (size_t tap = 0; tap < taps_; ++tap) {
    out[tap] = {between(from.i[tap], to.i[tap]), between(from.q[tap], to.q[tap])};
  }
}

}  // namespace

Result<std::unique_ptr<Fading>> make_fading(uint8_t tdl_profile, float doppler_hz,
                                            uint32_t sample_rate_hz, uint64_t key) {
  const auto reject = [](std::string reason) {
    return Error{Errc::invalid_argument, std::move(reason)};
  };
  if (tdl_profile == 0 || tdl_profile > kProfiles.size()) {
    return reject("tdl_profile " + std::to_string(tdl_profile) +
                  " is unknown; 1 is TDLA30, 2 is TDLB100 and 3 is TDLC300");
  }
  if (sample_rate_hz == 0) return reject("the sample rate is 0");
  const uint32_t highest = sample_rate_hz / kFadingDopplerRatio;
  if (!(doppler_hz >= 0 && static_cast<double>(doppler_hz) <= highest)) {  // also if it is NaN
    return reject("doppler_hz is not between 0 and " + std::to_string(highest) +
                  ", the highest at this sample rate");
  }
  const DelayProfile& profile = kProfiles[tdl_profile - 1U];
  if (uint64_t{profile.delay_ns.back()} * sample_rate_hz / 1'000'000'000 + kFilterTaps >
      kMaxTapDelay) {
    return reject(std::string(profile.name) + " is too long at this sample rate");
  }
  auto fading =
      std::make_unique<TdlFading>(profile, static_cast<double>(doppler_hz), sample_rate_hz, key);
  if (fading->taps_needed() > kMaxFadingTaps) {
    return reject(std::string(profile.name) + " needs " + std::to_string(fading->taps_needed()) +
                  " taps at this sample rate; the limit is " + std::to_string(kMaxFadingTaps));
  }
  return std::unique_ptr<Fading>(std::move(fading));
}

}  // namespace gstack::radio
