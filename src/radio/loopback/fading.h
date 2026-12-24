#pragma once

#include <cstdint>
#include <memory>
#include <span>

#include "common/result.h"
#include "common/time/slot_point.h"
#include "common/types.h"
#include "radio/loopback/channel.h"

namespace gstack::radio {

inline constexpr uint32_t kMaxFadingTaps = 64;
inline constexpr uint32_t kMaxTapDelay = 4096;  // samples

// Multipath of one link: a filter whose taps change from block to block.
class Fading {
 public:
  virtual ~Fading() = default;

  // Delay of every tap in samples, on top of ChannelLink::delay_samples; at most kMaxFadingTaps.
  virtual std::span<const uint32_t> tap_delays() const noexcept = 0;

  // Gain of every tap for the kBlockSamples samples received from t on, a multiple of
  // kBlockSamples; 4096 is a gain of one. Depends on t alone, so that the order of the calls does
  // not change the channel.
  virtual void gains(SampleTime t, std::span<cs16> out) const noexcept = 0;
};

// Defined in fading/. key: random number of the link, derived from the seed of the hub.
Result<std::unique_ptr<Fading>> make_fading(uint8_t tdl_profile, float doppler_hz,
                                            uint32_t sample_rate_hz, uint64_t key);

}  // namespace gstack::radio
