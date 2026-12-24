// Cost of receiving one slot of 0.5 ms from the hub.

#include <benchmark/benchmark.h>

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "radio/loopback/channel_hub.h"
#include "tests/radio/loopback/signals.h"

namespace gstack::radio {
namespace {

// Arguments: samples per slot, senders, frequency offset, noise.
void BM_ReceiveSlot(benchmark::State& state) {
  const auto slot = static_cast<uint32_t>(state.range(0));
  const auto senders = static_cast<uint32_t>(state.range(1));
  const uint32_t packet = slot == 23'040 ? 2560 : 1920;
  const std::shared_ptr<ChannelHub> hub =
      ChannelHub::create(senders + 1, slot * 2000, 1, SlotClock::Mode::realtime).value();
  ChannelLink link;
  link.gain_db = -3;
  link.delay_samples = 5;
  if (state.range(2) != 0) link.cfo_hz = 500;
  if (state.range(3) != 0) link.noise_dbfs = -50;
  for (uint32_t s = 1; s <= senders; ++s) hub->set_link(s, 0, link);
  std::vector<ChannelPort> ports;
  for (uint32_t e = 0; e <= senders; ++e) {
    ports.push_back(ChannelPort::attach(hub, e).value());
    static_cast<void>(ports.back().start(0, slot).value());
  }
  const std::vector<cs16> signal = white_samples(slot, 6000, 1);
  for (uint32_t s = 1; s <= senders; ++s) {
    static_cast<void>(ports[s].reserve(0, slot));
    ports[s].put(0, signal);
    ports[s].commit(slot);
  }
  std::vector<cs16> out(slot);
  for (auto _ : state) {
    for (uint32_t at = 0; at < slot; at += packet) {
      static_cast<void>(ports[0].receive(at, std::span(out).subspan(at, packet)));
    }
    benchmark::DoNotOptimize(out.data());
  }
}
BENCHMARK(BM_ReceiveSlot)
    ->ArgNames({"samples", "senders", "cfo", "noise"})
    ->Args({23'040, 1, 0, 0})
    ->Args({23'040, 1, 1, 0})
    ->Args({23'040, 1, 0, 1})
    ->Args({23'040, 1, 1, 1})
    ->Args({11'520, 1, 1, 1})
    ->Args({23'040, 4, 1, 1})
    ->Unit(benchmark::kMicrosecond);

}  // namespace
}  // namespace gstack::radio
