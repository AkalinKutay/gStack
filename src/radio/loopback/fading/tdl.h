#pragma once

#include <cstdint>

namespace gstack::radio {

// Values of ChannelLink::tdl_profile: the delay profiles for FR1 of TS 38.104 V17.23.0 G.2.1.1. The
// number behind the letter is the r.m.s. delay spread in ns. The mean gain of each is one, so that
// ChannelLink::gain_db stays the mean gain of the link.
enum class TdlProfile : uint8_t { flat = 0, tdla30 = 1, tdlb100 = 2, tdlc300 = 3 };

// The paths do not lie on whole samples. Each of them is an interpolation filter over 16 taps, and
// the filter needs this many samples in advance: the first path arrives delay_samples +
// kFadingDelay after it was sent, with every profile and sample rate.
inline constexpr uint32_t kFadingDelay = 7;

// The filter is exact to 0.1 dB of mean power at frequencies up to this part of the sample rate:
// 106 resource blocks of 30 kHz at 46.08 MS/s take up 0.4141 on either side.
inline constexpr double kFadingBandwidth = 0.4141;

// The highest doppler_hz is the sample rate divided by this: 1406 Hz at 23.04 MS/s.
inline constexpr uint32_t kFadingDopplerRatio = 16'384;

}  // namespace gstack::radio
