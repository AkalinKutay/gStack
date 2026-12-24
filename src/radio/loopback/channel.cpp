#include "radio/loopback/channel.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <numbers>
#include <optional>
#include <span>
#include <string>
#include <utility>

#include "radio/loopback/fading.h"

namespace gstack::radio {
namespace {

constexpr int kSumBits = 8;          // fraction of BlockSum
constexpr int kGainBits = 32;        // fraction of LinkPath::gain_
constexpr int kSineBits = 20;        // fraction of sine_table()
constexpr int kFadingBits = 12;      // fraction of Fading::gains()
constexpr int kRadiusFraction = 20;  // fraction of radius_table()
constexpr int kMantissaBits = 14;    // limit of Factor and NoiseTables::radius
constexpr double kMaxGainDb = 30;

constexpr int32_t kBlock = kBlockSamples;

template <class T>
constexpr T round_shift(T value, int bits) noexcept {
  return bits == 0 ? value : (value + (T{1} << (bits - 1))) >> bits;
}

constexpr int64_t floor_div(int64_t a, int64_t b) noexcept { return a / b - (a % b < 0 ? 1 : 0); }

double from_db(double db) noexcept { return std::pow(10.0, db / 10); }

struct Turn {
  int64_t re, im;  // kSineBits
};

// e^(j phase); 2^64 is one turn. Straight lines between the steps of the table keep the error
// below 5e-6.
Turn turn_of(uint64_t phase) noexcept {
  constexpr int kIndexBits = std::countr_zero(kSineSteps);
  constexpr int kFractionBits = 20;
  const uint64_t index = phase >> (64 - kIndexBits);
  const auto fraction = static_cast<int64_t>((phase << kIndexBits) >> (64 - kFractionBits));
  const auto& sine = sine_table();
  const auto at = [&](size_t k) {
    const int64_t step = sine[k + 1] - sine[k];
    return sine[k] + round_shift(step * fraction, kFractionBits);
  };
  return {at(index + kSineSteps / 4), at(index)};
}

Factor to_factor(int64_t re, int64_t im) noexcept {  // kGainBits
  constexpr int64_t kLimit = (int64_t{1} << (kMantissaBits + kGainBits - kSumBits)) - 1;
  re = std::clamp(re, -kLimit, kLimit);
  im = std::clamp(im, -kLimit, kLimit);
  const auto largest = static_cast<uint64_t>(std::max(std::abs(re), std::abs(im)));
  // Not bit_width(): g++ 11 and 13 return different types.
  const int width = 64 - std::countl_zero(largest);
  const int excess = std::max(0, width - kMantissaBits);
  return {static_cast<int32_t>(round_shift(re, excess)),
          static_cast<int32_t>(round_shift(im, excess)), kGainBits - kSumBits - excess};
}

std::array<int32_t, kSineSteps + kSineSteps / 4 + 1> make_sine_table() noexcept {
  std::array<int32_t, kSineSteps + kSineSteps / 4 + 1> table{};
  for (size_t k = 0; k < table.size(); ++k) {
    const double angle = 2 * std::numbers::pi * static_cast<double>(k) / kSineSteps;
    table[k] = static_cast<int32_t>(std::lround(std::ldexp(std::sin(angle), kSineBits)));
  }
  return table;
}

std::array<cs16, kAngleSteps> make_angle_table() noexcept {
  std::array<cs16, kAngleSteps> table{};
  for (size_t k = 0; k < kAngleSteps; ++k) {
    const double angle = 2 * std::numbers::pi * (static_cast<double>(k) + 0.5) / kAngleSteps;
    table[k] = {static_cast<int16_t>(std::lround(std::ldexp(std::cos(angle), kTurnBits))),
                static_cast<int16_t>(std::lround(std::ldexp(std::sin(angle), kTurnBits)))};
  }
  return table;
}

std::array<int32_t, kRadiusSteps> make_radius_table() noexcept {
  std::array<int32_t, kRadiusSteps> table{};
  for (uint32_t step = 0; step < kRadiusSteps; ++step) {
    // The kernels look up odd numbers w = 2 v + 1 with w / 2^exponent in [1 + part / 256, + 1/256).
    const uint32_t exponent = step / 256, part = step % 256;
    const auto first_not_below = [exponent](uint32_t parts) {
      return ((uint64_t{parts} << exponent) + 255) / 256;
    };
    const uint64_t begin = first_not_below(256 + part) / 2;  // the first v
    const uint64_t end = first_not_below(257 + part) / 2;    // behind the last v
    if (begin == end) continue;
    // r^2 = -2 ln u for u uniform in [begin, end) / 2^kRadiusBits; its mean is an integral.
    const double a = std::ldexp(static_cast<double>(begin), -static_cast<int>(kRadiusBits));
    const double b = std::ldexp(static_cast<double>(end), -static_cast<int>(kRadiusBits));
    const double a_ln_a = begin == 0 ? 0 : a * std::log(a);
    const double square = 2 - 2 * (b * std::log(b) - a_ln_a) / (b - a);
    table[step] = static_cast<int32_t>(std::lround(std::ldexp(std::sqrt(square), kRadiusFraction)));
  }
  return table;
}

}  // namespace

uint64_t splitmix64(uint64_t seed, uint64_t index) noexcept {
  uint64_t z = seed + (index + 1) * 0x9E3779B97F4A7C15;
  z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9;
  z = (z ^ (z >> 27)) * 0x94D049BB133111EB;
  return z ^ (z >> 31);
}

const std::array<int32_t, kSineSteps + kSineSteps / 4 + 1>& sine_table() noexcept {
  static const std::array<int32_t, kSineSteps + kSineSteps / 4 + 1> table = make_sine_table();
  return table;
}

const std::array<cs16, kAngleSteps>& angle_table() noexcept {
  static const std::array<cs16, kAngleSteps> table = make_angle_table();
  return table;
}

const std::array<int32_t, kRadiusSteps>& radius_table() noexcept {
  static const std::array<int32_t, kRadiusSteps> table = make_radius_table();
  return table;
}

SampleRing::SampleRing()
    : samples_(kSamples), blocks_(kBlocks, std::numeric_limits<int64_t>::min()) {}

cs16* SampleRing::open_block(int64_t block) noexcept {
  const size_t place = static_cast<uint64_t>(block) % kBlocks;
  cs16* const samples = &samples_[place * kBlockSamples];
  if (blocks_[place] != block) {
    std::memset(samples, 0, sizeof(Block));
    blocks_[place] = block;
  }
  return samples;
}

void SampleRing::put(SampleTime t, std::span<const cs16> samples) noexcept {
  while (!samples.empty()) {
    const int64_t block = floor_div(t, kBlock);
    const auto offset = static_cast<size_t>(t - block * kBlock);
    const size_t count = std::min(samples.size(), kBlockSamples - offset);
    std::memcpy(open_block(block) + offset, samples.data(), count * sizeof(cs16));
    samples = samples.subspan(count);
    t += static_cast<int64_t>(count);
  }
}

// The writer opens the block it stops in: once `end` is published, readers look at the start of
// that block, so it must not be opened later.
void SampleRing::seal(SampleTime end) noexcept {
  const int64_t block = floor_div(end, kBlock);
  if (end != block * kBlock) open_block(block);
}

bool SampleRing::copy(SampleTime t, SampleTime end, Block& out) const noexcept {
  const int64_t block = floor_div(t, kBlock);
  const auto offset = static_cast<size_t>(t - block * kBlock);
  // The two halves of `out`: the rest of the block that holds t, and the start of the next one.
  const std::array<size_t, 3> split = {0, kBlockSamples - offset, kBlockSamples};
  std::array<const cs16*, 2> source{};
  std::array<size_t, 2> count{};
  for (size_t half = 0; half < 2; ++half) {
    const int64_t start = t + static_cast<int64_t>(split[half]);
    if (split[half] == split[half + 1] || start >= end) continue;  // never looks beyond `end`
    const int64_t size = std::min(static_cast<int64_t>(split[half + 1] - split[half]), end - start);
    const int64_t number = block + static_cast<int64_t>(half);
    const size_t place = static_cast<uint64_t>(number) % kBlocks;
    if (blocks_[place] != number) continue;
    source[half] = &samples_[place * kBlockSamples + (half == 0 ? offset : 0)];
    count[half] = static_cast<size_t>(size);
  }
  if (count[0] + count[1] == 0) return false;
  for (size_t half = 0; half < 2; ++half) {
    cs16* const to = out.data() + split[half];
    if (count[half] != 0) std::memcpy(to, source[half], count[half] * sizeof(cs16));
    std::fill(to + count[half], out.data() + split[half + 1], cs16{});
  }
  return true;
}

LinkPath::LinkPath(const ChannelLink& link, uint32_t sample_rate_hz, uint64_t key,
                   std::unique_ptr<Fading> fading)
    : delay_samples_(link.delay_samples),
      gain_(std::llround(
          std::ldexp(std::pow(10.0, static_cast<double>(link.gain_db) / 20), kGainBits))),
      // Two bits less than the phase has, so that half the sample rate stays inside of 64 bits.
      phase_step_(4 * static_cast<uint64_t>(std::llround(
                          std::ldexp(static_cast<double>(link.cfo_hz) / sample_rate_hz, 62)))),
      erase_key_(key),
      erase_threshold_(
          static_cast<uint64_t>(std::ldexp(static_cast<double>(link.erase_probability), 63))),
      erase_samples_(link.erase_samples),
      turn_{},
      fading_(std::move(fading)) {
  for (size_t k = 0; k < kBlockSamples; ++k) {
    const Turn turn = turn_of(phase_step_ * k);
    turn_[k] = {static_cast<int16_t>(round_shift(turn.re, kSineBits - kTurnBits)),
                static_cast<int16_t>(round_shift(turn.im, kSineBits - kTurnBits))};
  }
  if (fading_ != nullptr) {
    const std::span<const uint32_t> delays = fading_->tap_delays();
    GSTACK_ASSERT(!delays.empty() && delays.size() <= kMaxFadingTaps);
    longest_tap_ = *std::max_element(delays.begin(), delays.end());
    GSTACK_ASSERT(longest_tap_ <= kMaxTapDelay);
  }
}

LinkPath::LinkPath(LinkPath&&) noexcept = default;
LinkPath& LinkPath::operator=(LinkPath&&) noexcept = default;
LinkPath::~LinkPath() = default;

std::optional<std::string> LinkPath::check(const ChannelLink& link, uint32_t sample_rate_hz) {
  // Negated, so that NaN fails.
  if (link.delay_samples > kMaxLinkDelay) {
    return "delay_samples is above " + std::to_string(kMaxLinkDelay);
  }
  if (!(static_cast<double>(link.gain_db) <= kMaxGainDb)) return "gain_db is above 30";
  if (!(2 * std::abs(static_cast<double>(link.cfo_hz)) <= sample_rate_hz)) {
    return "cfo_hz is above half the sample rate";
  }
  if (!(from_db(static_cast<double>(link.noise_dbfs)) <= NoiseSource::kMaxPower)) {
    return "noise_dbfs is above 10";
  }
  if (!(link.doppler_hz >= 0 && std::isfinite(link.doppler_hz))) return "doppler_hz is negative";
  if (!(link.erase_probability >= 0 && link.erase_probability <= 1)) {
    return "erase_probability is not between 0 and 1";
  }
  if (link.erase_probability > 0 && link.erase_samples == 0) {
    return "erase_probability needs erase_samples";
  }
  return std::nullopt;
}

bool LinkPath::is_plain() const noexcept {
  return gain_ == int64_t{1} << kGainBits && phase_step_ == 0 && erase_threshold_ == 0 &&
         fading_ == nullptr;
}

double LinkPath::gain() const noexcept {
  return std::ldexp(static_cast<double>(gain_), -kGainBits);
}

LinkPath::Phasor LinkPath::phasor_at(SampleTime t) const noexcept {
  if (phase_step_ == 0) return {gain_, 0};
  const Turn turn = turn_of(phase_step_ * static_cast<uint64_t>(t));
  return {round_shift(gain_ * turn.re, kSineBits), round_shift(gain_ * turn.im, kSineBits)};
}

void LinkPath::erase(SampleTime sent_at, Block& x) const noexcept {
  const SampleTime end = sent_at + kBlock;
  for (SampleTime at = sent_at; at < end;) {
    const int64_t number = floor_div(at, erase_samples_);
    const SampleTime next = std::min(end, (number + 1) * erase_samples_);
    if (splitmix64(erase_key_, static_cast<uint64_t>(number)) >> 1 < erase_threshold_) {
      std::fill(x.begin() + (at - sent_at), x.begin() + (next - sent_at), cs16{});
    }
    at = next;
  }
}

// What was sent from sent_at on; false: nothing, x unchanged.
bool LinkPath::load(const SampleRing& sent, SampleTime end, SampleTime sent_at,
                    Block& x) const noexcept {
  if (!sent.copy(sent_at, end, x)) return false;
  if (erase_threshold_ != 0) erase(sent_at, x);
  return true;
}

void LinkPath::add_product(const cs16* x, const Phasor& p, BlockSum& sum) const noexcept {
  const Factor factor = to_factor(p.re, p.im);
  if (phase_step_ == 0) {
    channel_kernels().add_scaled(x, factor, sum);
  } else {
    channel_kernels().add_turning(x, factor, turn_, sum);
  }
}

void LinkPath::add(const SampleRing& sent, SampleTime end, SampleTime t,
                   BlockSum& sum) const noexcept {
  const SampleTime direct = t - delay_samples_;
  if (fading_ == nullptr) {
    Block x;
    if (load(sent, end, direct, x)) add_product(x.data(), phasor_at(t), sum);
    return;
  }

  // The taps read overlapping parts of the signal, so all of it is copied once. It begins at a
  // block of the ring, which is then copied in one piece.
  const SampleTime begin = floor_div(direct - longest_tap_, kBlock) * kBlock;
  const auto length = static_cast<size_t>(direct + kBlock - begin);
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-member-init): written below as far as it is read
  alignas(kCacheLine) std::array<cs16, kMaxTapDelay + 2 * kBlockSamples> window;
  bool silent = true;
  for (size_t at = 0; at < length; at += kBlockSamples) {
    Block x{};
    if (load(sent, end, begin + static_cast<SampleTime>(at), x)) silent = false;
    std::memcpy(&window[at], x.data(), sizeof(x));
  }
  if (silent) return;

  const std::span<const uint32_t> delays = fading_->tap_delays();
  std::array<cs16, kMaxFadingTaps> gains{};
  fading_->gains(t, std::span(gains).first(delays.size()));
  const Phasor flat = phasor_at(t);
  for (size_t tap = 0; tap < delays.size(); ++tap) {
    const int64_t re = gains[tap].i, im = gains[tap].q;
    const Phasor p = {round_shift(flat.re * re - flat.im * im, kFadingBits),
                      round_shift(flat.re * im + flat.im * re, kFadingBits)};
    add_product(&window[static_cast<size_t>(direct - begin) - delays[tap]], p, sum);
  }
}

NoiseSource::NoiseSource(double power, uint64_t key) : key_(key) {
  // Per component, in 1/256 of a bit.
  const double sigma = std::ldexp(std::sqrt(power / 2), 15 + kSumBits);
  if (!(sigma >= 1.0 / 16)) return;  // rounds to nothing
  const auto& radius = radius_table();
  const double largest =
      std::ldexp(*std::max_element(radius.begin(), radius.end()) * sigma, -kRadiusFraction);
  // Scales the largest radius to more than half of the 16-bit range that is allowed.
  const int up = kMantissaBits - 1 - std::ilogb(largest);
  constexpr int kScaleBits = 18;
  const int64_t scale = std::llround(std::ldexp(sigma, up + kScaleBits));
  auto tables = std::make_unique<NoiseTables>();
  tables->angle = angle_table();
  for (size_t k = 0; k < kRadiusSteps; ++k) {
    tables->radius[k] =
        static_cast<int16_t>(round_shift(radius[k] * scale, kRadiusFraction + kScaleBits));
  }
  tables_ = std::move(tables);
  shift_ = kTurnBits + up;
}

void NoiseSource::add(SampleTime t, BlockSum& sum) const noexcept {
  if (is_silent()) return;
  // Every block has generators of its own: SplitMix64 never repeats an output, so no two of them
  // begin with the same state.
  const uint64_t first = static_cast<uint64_t>(floor_div(t, kBlock)) * (2 * kLanes);
  RandomState random;
  for (size_t l = 0; l < kLanes; ++l) {
    const uint64_t a = splitmix64(key_, first + 2 * l), b = splitmix64(key_, first + 2 * l + 1);
    random[0][l] = static_cast<uint32_t>(a);
    random[1][l] = static_cast<uint32_t>(a >> 32);
    random[2][l] = static_cast<uint32_t>(b);
    random[3][l] = static_cast<uint32_t>(b >> 32);
  }
  channel_kernels().add_noise(random, *tables_, shift_, sum);
}

}  // namespace gstack::radio
