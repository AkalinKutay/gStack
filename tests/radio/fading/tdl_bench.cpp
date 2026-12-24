// Cost of a fading link for one slot of 0.5 ms.

#include <benchmark/benchmark.h>

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "radio/loopback/channel_hub.h"
#include "radio/loopback/fading.h"
#include "tests/radio/loopback/signals.h"

namespace gstack::radio {
namespace {

constexpr int64_t kSlots = 16;  // the ring of the hub holds 22 at 46.08 MS/s

// Arguments: samples per slot, profile, Doppler frequency, frequency offset, senders. The noise is
// always on.
void BM_ReceiveFadedSlot(benchmark::State& state) {
  const auto slot = static_cast<uint32_t>(state.range(0));
  const uint32_t packet = slot == 23'040 ? 2560 : 1920;
  const auto endpoints = static_cast<uint32_t>(state.range(4)) + 1;
  const std::shared_ptr<ChannelHub> hub =
      ChannelHub::create(endpoints, slot * 2000, 1, SlotClock::Mode::realtime).value();
  ChannelLink link;
  link.gain_db = -3;
  link.noise_dbfs = -50;
  link.tdl_profile = static_cast<uint8_t>(state.range(1));
  link.doppler_hz = static_cast<float>(state.range(2));
  if (state.range(3) != 0) link.cfo_hz = 500;
  for (uint32_t s = 1; s < endpoints; ++s) hub->set_link(s, 0, link);
  std::vector<ChannelPort> ports;
  for (uint32_t e = 0; e < endpoints; ++e) {
    ports.push_back(ChannelPort::attach(hub, e).value());
    static_cast<void>(ports.back().start(0, slot).value());
  }
  const std::vector<cs16> signal = white_samples(slot, 6000, 1);
  for (int64_t n = 0; n < kSlots; ++n) {
    for (uint32_t s = 1; s < endpoints; ++s) {
      static_cast<void>(ports[s].reserve(n * slot, (n + 1) * slot));
      ports[s].put(n * slot, signal);
      ports[s].commit((n + 1) * slot);
    }
  }
  std::vector<cs16> out(packet);
  int64_t n = 0;
  for (auto _ : state) {
    for (uint32_t at = 0; at < slot; at += packet) {
      static_cast<void>(ports[0].receive(n * slot + at, out));
    }
    benchmark::DoNotOptimize(out.data());
    n = (n + 1) % kSlots;
  }
}
BENCHMARK(BM_ReceiveFadedSlot)
    ->ArgNames({"samples", "tdl", "doppler", "cfo", "senders"})
    ->Args({11'520, 0, 0, 0, 1})
    ->Args({11'520, 1, 10, 0, 1})
    ->Args({11'520, 2, 400, 0, 1})
    ->Args({11'520, 3, 100, 0, 1})
    ->Args({11'520, 3, 100, 1, 1})
    ->Args({11'520, 1, 10, 0, 2})
    ->Args({11'520, 2, 400, 0, 2})
    ->Args({11'520, 3, 100, 0, 2})
    ->Args({23'040, 0, 0, 0, 1})
    ->Args({23'040, 1, 10, 0, 1})
    ->Args({23'040, 2, 400, 0, 1})
    ->Args({23'040, 3, 100, 0, 1})
    ->Args({23'040, 3, 100, 1, 1})
    ->Args({23'040, 1, 10, 0, 2})
    ->Args({23'040, 2, 400, 0, 2})
    ->Args({23'040, 3, 100, 0, 2})
    ->Unit(benchmark::kMicrosecond);

// The gains alone, without the filter.
void BM_GainsOfASlot(benchmark::State& state) {
  const auto slot = static_cast<uint32_t>(state.range(0));
  const std::unique_ptr<Fading> fading =
      make_fading(static_cast<uint8_t>(state.range(1)), 100, slot * 2000, 1).value();
  std::vector<cs16> gains(fading->tap_delays().size());
  SampleTime t = 0;
  for (auto _ : state) {
    for (const SampleTime end = t + slot; t < end; t += kBlockSamples) {
      fading->gains(t, gains);
      benchmark::DoNotOptimize(gains.data());
    }
  }
}
BENCHMARK(BM_GainsOfASlot)
    ->ArgNames({"samples", "tdl"})
    ->Args({11'520, 3})
    ->Args({23'040, 3})
    ->Unit(benchmark::kMicrosecond);

}  // namespace
}  // namespace gstack::radio
