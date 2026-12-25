#include "tests/phy/backend/air.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

#include "radio/loopback/fading.h"

namespace gstack::phy::backend {
namespace {

cs16 quantize(cf64 x) {
  const auto part = [](double value) {
    return static_cast<int16_t>(std::clamp(std::nearbyint(value), -32'768.0, 32'767.0));
  };
  return {part(x.real()), part(x.imag())};
}

}  // namespace

Air::Air(const Carrier& carrier, size_t n_rx, const Path& path, uint64_t seed)
    : length_(carrier.slot_samples()),
      n_rx_(n_rx),
      early_(path.profile == radio::TdlProfile::flat ? 0 : radio::kFadingDelay),
      ring_(std::make_unique<radio::SampleRing>()) {
  const radio::ChannelLink link{.delay_samples = path.delay_samples,
                                .gain_db = 0,
                                .cfo_hz = path.cfo_hz,
                                .noise_dbfs = 0,
                                .tdl_profile = static_cast<uint8_t>(path.profile),
                                .doppler_hz = path.doppler_hz,
                                .erase_probability = 0,
                                .erase_samples = 0};
  // The DFT of N samples collects the noise of all of them: SNR = N a^2 / sigma^2 for elements that
  // the inverse DFT without a scale has made.
  const double full_scale = kReAmplitude / kFullScale;
  const double noise = full_scale * full_scale * carrier.fft_size / power_of_db(path.snr_db);
  for (uint64_t antenna = 0; antenna < n_rx; ++antenna) {
    std::unique_ptr<radio::Fading> fading;
    if (path.profile != radio::TdlProfile::flat) {
      Result<std::unique_ptr<radio::Fading>> made =
          radio::make_fading(link.tdl_profile, path.doppler_hz, carrier.sample_rate_hz(),
                             radio::splitmix64(seed, 2 * antenna));
      if (!made) {
        throw std::invalid_argument(made.error().message);
      }
      fading = std::move(made).value();
    }
    paths_.emplace_back(link, carrier.sample_rate_hz(), radio::splitmix64(seed, 2 * antenna),
                        std::move(fading));
    noise_.emplace_back(noise, radio::splitmix64(seed, 2 * antenna + 1));
  }
}

Air::~Air() = default;

std::vector<cs16> Air::pass(SampleTime t, std::span<const cf64> sent) {
  if (!sent.empty()) {
    std::vector<cs16> samples(sent.size());
    std::transform(sent.begin(), sent.end(), samples.begin(),
                   [](cf64 x) { return quantize(kReAmplitude * x); });
    ring_->put(t - early_, samples);
  }
  const SampleTime end = t + static_cast<SampleTime>(length_);
  ring_->seal(end);
  std::vector<cs16> received(n_rx_ * length_);
  for (size_t antenna = 0; antenna < n_rx_; ++antenna) {
    for (size_t at = 0; at < length_; at += radio::kBlockSamples) {
      radio::BlockSum sum{};
      const SampleTime now = t + static_cast<SampleTime>(at);
      paths_[antenna].add(*ring_, end, now, sum);
      noise_[antenna].add(now, sum);
      radio::channel_kernels().round(sum, &received[antenna * length_ + at]);
    }
  }
  return received;
}

}  // namespace gstack::phy::backend
