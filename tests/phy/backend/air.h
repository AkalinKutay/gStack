#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "common/types.h"
#include "radio/loopback/channel.h"
#include "radio/loopback/fading/tdl.h"
#include "tests/phy/backend/signal.h"

namespace gstack::phy::backend {

// Resource elements of unit power arrive at this many steps of cs16: a full 40 MHz carrier has
// -26 dBFS, a single PRB -46: that leaves room for noise 17 dB stronger than a preamble.
inline constexpr double kReAmplitude = 32'768 * 0.05 / 35.7;

struct Path {
  double snr_db = 100;  // of a resource element, per antenna
  uint32_t delay_samples = 0;
  float cfo_hz = 0;
  radio::TdlProfile profile = radio::TdlProfile::flat;
  float doppler_hz = 0;
};

// The way from a UE to the antennas of the cell: fading that is independent per antenna, noise
// (docs/phy.md 8.4) and rounding to cs16. The same arguments give the same samples on every
// machine.
class Air {
 public:
  Air(const Carrier& carrier, size_t n_rx, const Path& path, uint64_t seed);
  ~Air();
  Air(const Air&) = delete;
  Air& operator=(const Air&) = delete;

  // What the antennas get in the slot that begins at sample t, antenna after antenna. sent: the
  // samples of the slot for resource elements of unit power; empty: silence.
  std::vector<cs16> pass(SampleTime t, std::span<const cf64> sent);

 private:
  const size_t length_, n_rx_;
  uint32_t early_;  // the fading channel delays by this much more
  std::unique_ptr<radio::SampleRing> ring_;
  std::vector<radio::LinkPath> paths_;
  std::vector<radio::NoiseSource> noise_;
};

}  // namespace gstack::phy::backend
