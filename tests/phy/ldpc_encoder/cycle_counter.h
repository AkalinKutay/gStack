#pragma once

#include <benchmark/benchmark.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <vector>

// Core cycles of a benchmark, independent of the clock frequency (phy.md 5.3): right after the
// loop, 8000 operations of one cycle each that depend on one another are timed.
namespace gstack::phy::test {

inline double ns_per_cycle() {
  double best = 1e9;
  for (int repetition = 0; repetition < 20; ++repetition) {
    uint32_t x = 0x12345678;
    benchmark::DoNotOptimize(x);
    const auto begin = std::chrono::steady_clock::now();
    for (int i = 0; i < 4000; ++i) {
      x ^= x >> 7;
    }
    benchmark::DoNotOptimize(x);
    const std::chrono::duration<double, std::nano> time = std::chrono::steady_clock::now() - begin;
    best = std::min(best, time.count() / 8000);
  }
  return best;
}

// Runs step() in the benchmark loop and reports the median of its cycles per call and per item.
template <class Step>
void run_and_count(benchmark::State& state, double items, const Step& step) {
  using Clock = std::chrono::steady_clock;
  std::vector<double> times;
  times.reserve(static_cast<size_t>(state.max_iterations));
  for (auto _ : state) {
    // Batches: the clock itself takes some 20 ns.
    const auto begin = Clock::now();
    for (int i = 0; i < 16; ++i) {
      step();
    }
    const std::chrono::duration<double, std::nano> time = Clock::now() - begin;
    times.push_back(time.count() / 16);
  }
  const auto median = times.begin() + static_cast<ptrdiff_t>(times.size() / 2);
  std::nth_element(times.begin(), median, times.end());
  const double cycles = *median / ns_per_cycle();
  state.counters["cycles"] = cycles;
  state.counters["cycles_per_item"] = cycles / items;
}

}  // namespace gstack::phy::test
