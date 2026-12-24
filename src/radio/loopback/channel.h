#pragma once

// Arithmetic of the software channel. Integers only, so that every machine and compiler computes
// the same bytes; and every result depends on the sample time alone, so that neither the packet
// size nor the order of the calls matters.

#include <array>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>

#include "common/rt/rt_path.h"
#include "common/time/slot_point.h"
#include "common/types.h"
#include "radio/loopback/kernels.h"

namespace gstack::radio {

class Fading;

inline constexpr uint32_t kMaxLinkDelay = 65'536;

// From one endpoint to another. Full scale, 0 dBFS, is a mean |x|^2 of 32768^2.
struct ChannelLink {
  uint32_t delay_samples = 0;
  float gain_db = 0;
  float cfo_hz = 0;
  float noise_dbfs = -std::numeric_limits<float>::infinity();  // added at the receiver
  uint8_t tdl_profile = 0;                                     // 0: flat
  float doppler_hz = 0;
  float erase_probability = 0;  // of a block of erase_samples; blocks count from sample 0 sent
  uint32_t erase_samples = 0;
};

// Output `index` of the SplitMix64 generator with this seed.
uint64_t splitmix64(uint64_t seed, uint64_t index) noexcept;

// The latest samples an endpoint sent. One thread writes, in ascending order; others read what is
// final at the same time. The caller keeps them apart: readers stay below an end that was published
// after seal(end), and the writer stays less than kSamples ahead of the oldest sample still read.
class SampleRing {
 public:
  static constexpr uint32_t kSamples = 1U << 19;  // 11 ms at 46.08 MS/s

  SampleRing();

  // Samples that are not put before seal() are silent; long silence costs nothing.
  GSTACK_RT void put(SampleTime t, std::span<const cs16> samples) noexcept;
  GSTACK_RT void seal(SampleTime end) noexcept;

  // The block that begins at t; silent from `end` on. false: all of it is silent, out unchanged.
  GSTACK_RT bool copy(SampleTime t, SampleTime end, Block& out) const noexcept;

 private:
  static constexpr uint32_t kBlocks = kSamples / kBlockSamples;

  cs16* open_block(int64_t block) noexcept;

  AlignedVector<cs16> samples_;
  AlignedVector<int64_t> blocks_;  // which block of the sample axis each part of the ring holds
};

// The path from one endpoint to another, without its noise.
class LinkPath {
 public:
  // fading: nullptr for a flat channel. The link must have passed check().
  LinkPath(const ChannelLink& link, uint32_t sample_rate_hz, uint64_t key,
           std::unique_ptr<Fading> fading);
  LinkPath(LinkPath&&) noexcept;
  LinkPath& operator=(LinkPath&&) noexcept;
  ~LinkPath();

  static std::optional<std::string> check(const ChannelLink& link, uint32_t sample_rate_hz);

  // Adds what arrives in the block at t, a multiple of kBlockSamples.
  GSTACK_RT void add(const SampleRing& sent, SampleTime end, SampleTime t,
                     BlockSum& sum) const noexcept;

  double gain() const noexcept;  // amplitude

  // The link only delays: copy() then gives the same samples as add() alone would.
  bool is_plain() const noexcept;
  GSTACK_RT bool copy(const SampleRing& sent, SampleTime end, SampleTime t,
                      Block& out) const noexcept {
    return sent.copy(t - delay_samples_, end, out);
  }

 private:
  struct Phasor {
    int64_t re, im;
  };

  Phasor phasor_at(SampleTime t) const noexcept;
  bool load(const SampleRing& sent, SampleTime end, SampleTime sent_at, Block& x) const noexcept;
  void erase(SampleTime sent_at, Block& x) const noexcept;
  void add_product(const cs16* x, const Phasor& p, BlockSum& sum) const noexcept;

  uint32_t delay_samples_;
  int64_t gain_;                          // 2^32 is one
  uint64_t phase_step_;                   // per sample; 2^64 is one turn
  uint64_t erase_key_, erase_threshold_;  // 2^63 erases everything
  int64_t erase_samples_;
  Block turn_;  // phase within a block; kTurnBits
  std::unique_ptr<Fading> fading_;
  uint32_t longest_tap_ = 0;  // samples
};

// White Gaussian noise of one receiver.
class NoiseSource {
 public:
  NoiseSource() noexcept = default;  // silent
  // power: mean |n|^2, 1 is full scale; at most kMaxPower
  NoiseSource(double power, uint64_t key);

  static constexpr double kMaxPower = 10;

  bool is_silent() const noexcept { return tables_ == nullptr; }
  GSTACK_RT void add(SampleTime t, BlockSum& sum) const noexcept;

 private:
  uint64_t key_ = 0;
  int shift_ = 0;
  std::unique_ptr<const NoiseTables> tables_;  // the radius is scaled to the power
};

// Tables of the arithmetic above, exposed for the tests.
inline constexpr uint32_t kSineSteps = 1024;
// sin(2 pi k / kSineSteps); 2^20 is one. A quarter turn longer, for the cosine.
const std::array<int32_t, kSineSteps + kSineSteps / 4 + 1>& sine_table() noexcept;
// Unit phasors in the middle of kAngleSteps equal parts of a turn; 2^14 is one.
const std::array<cs16, kAngleSteps>& angle_table() noexcept;
// Radius of a complex normal variable with components of variance 1, by step of
// NoiseTables::radius: root mean square over the random numbers of the step; 2^20 is one, 0 marks
// steps without any.
const std::array<int32_t, kRadiusSteps>& radius_table() noexcept;

}  // namespace gstack::radio
