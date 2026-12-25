// Time of a tick of the scheduler with grids, PUCCH plans and HARQ. The numbers that count are the
// counters: mean, 99.9 % and the longest tick in us; the whole of ran-slot has 100 us on average
// and 300 us at worst (ran-protocols.md 11).
//
// The simulation does the same in every run, so the shortest of three times for a tick is what the
// scheduler needs for it; the longer ones have a visit of the operating system in them.

#include <benchmark/benchmark.h>

#include <algorithm>
#include <cstdint>
#include <numeric>
#include <vector>

#include "tests/ran/sched/closed_loop.h"

namespace gstack::ran::test {
namespace {

enum Load : int64_t { kFull32, kVoiceAndData, kSmallPackets, kEdge, kOne };

LoopSetup make_setup(int64_t load, uint16_t n_rb) {
  LoopSetup setup;
  setup.n_rb = n_rb;
  const size_t n_ue = load == kOne ? 1 : kMaxUe;
  for (size_t i = 0; i < n_ue; ++i) {
    UeSetup ue;
    ue.dl_snr_db = load == kEdge ? -3 : 10.0 + static_cast<double>(i % 16);
    ue.ul_max_db = load == kEdge ? 15 : 45;
    ue.fading_db = 2;
    ue.flows = std::vector<Flow>{signalling(1), signalling(2),
                                 best_effort(1, Traffic::Full, Traffic::Full)};
    if (load == kVoiceAndData && i < 2) {
      ue.flows = std::vector<Flow>{signalling(1), signalling(2), voice(1, 80, true, true)};
    }
    if (load == kSmallPackets) {
      ue.flows = std::vector<Flow>{signalling(1), signalling(2), voice(1, 80, true, true),
                                   best_effort(2, Traffic::Periodic, Traffic::Periodic)};
      ue.flows.at(3).period_slots = 8;
    }
    setup.ues.push_back(ue);
  }
  return setup;
}

void tick(benchmark::State& state) {
  constexpr int64_t kSlots = 10'000;
  std::vector<uint32_t> ns;
  for (auto _ : state) {
    ClosedLoop loop(make_setup(state.range(0), static_cast<uint16_t>(state.range(1))));
    loop.measure = true;
    loop.run(1000);
    loop.restart_counters();
    loop.run(kSlots);
    ns.resize(loop.tick_ns.size(), UINT32_MAX);
    std::transform(ns.begin(), ns.end(), loop.tick_ns.begin(), ns.begin(),
                   [](uint32_t a, uint32_t b) { return std::min(a, b); });
    const uint64_t sum = std::accumulate(ns.begin(), ns.end(), uint64_t{0});
    state.SetIterationTime(static_cast<double>(sum) * 1e-9 / kSlots);
  }
  std::sort(ns.begin(), ns.end());
  state.counters["mean_us"] =
      static_cast<double>(std::accumulate(ns.begin(), ns.end(), uint64_t{0})) * 1e-3 / kSlots;
  state.counters["p999_us"] = static_cast<double>(ns.at(ns.size() * 999 / 1000)) * 1e-3;
  state.counters["max_us"] = static_cast<double>(ns.back()) * 1e-3;
}
BENCHMARK(tick)
    ->ArgsProduct({{kFull32, kVoiceAndData, kSmallPackets, kEdge, kOne}, {106}})
    ->ArgNames({"load", "rbs"})
    ->UseManualTime()
    ->Iterations(3)
    ->Unit(benchmark::kMicrosecond);

}  // namespace
}  // namespace gstack::ran::test
