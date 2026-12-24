#include <benchmark/benchmark.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <random>
#include <string>
#include <vector>

#include "common/types.h"
#include "phy/modulation/demapper.h"
#include "phy/modulation/demapper_kernels.h"
#include "phy/modulation/mapper_kernels.h"

namespace {

using namespace gstack;
using phy::detail::DemapperKernels;
using phy::detail::MapperKernels;

// PDCCH of AL 1 without DM-RS, a DM-RS symbol's worth of one UE, one symbol and a full slot of
// PUSCH on 40 MHz (phy.md 5.2: 12 data symbols of 106 RB).
constexpr int64_t kSizes[] = {54, 144, 1272, 15264};
constexpr uint8_t kOrders[] = {2, 4, 6, 8};

// Core cycles, whatever the frequency was: a chain of dependent single-cycle instructions, timed
// right behind the benchmark, gives the length of one cycle (phy.md 5.3).
class CycleCounter {
 public:
  void start() { begin_ = Clock::now(); }
  double cycles() const {
    const double elapsed = seconds(Clock::now() - begin_);
    double chain = 1;
    for (int attempt = 0; attempt < 5; ++attempt) {
      uint64_t x = 0x123456789ABCDEF;
      const auto begin = Clock::now();
      benchmark::DoNotOptimize(x);
      for (int i = 0; i < 20000; ++i) {
        x ^= x >> 1;
      }
      benchmark::DoNotOptimize(x);
      chain = std::min(chain, seconds(Clock::now() - begin));
    }
    return elapsed / (chain / 40000);
  }

 private:
  using Clock = std::chrono::steady_clock;
  static double seconds(Clock::duration d) { return std::chrono::duration<double>(d).count(); }
  Clock::time_point begin_;
};

void report(benchmark::State& state, const CycleCounter& counter, int64_t elements,
            const char* unit) {
  const double cycles = counter.cycles();
  const auto total = static_cast<double>(state.iterations()) * static_cast<double>(elements);
  state.counters[std::string("cycles/") + unit] = cycles / total;
  state.counters[std::string(unit) + "/cycle"] = total / cycles;
}

void demap(benchmark::State& state, const DemapperKernels* kernels, uint8_t qam_order) {
  const auto n = static_cast<size_t>(state.range(0));
  std::mt19937_64 random(1);
  std::uniform_real_distribution<float> uniform(-1.3F, 1.3F);
  AlignedVector<cf32> symbols(n);
  AlignedVector<float> noise_var(n);
  AlignedVector<int8_t> llr(n * qam_order);
  for (size_t i = 0; i < n; ++i) {
    symbols[i] = {uniform(random), uniform(random)};
    noise_var[i] = 0.01F + 0.001F * uniform(random);
  }
  CycleCounter counter;
  counter.start();
  for (auto _ : state) {
    kernels->demap(qam_order, symbols.data(), noise_var.data(), n, phy::kLlrScale, llr.data());
    benchmark::ClobberMemory();
  }
  report(state, counter, state.range(0), "RE");
}

void descramble(benchmark::State& state, const DemapperKernels* kernels) {
  const auto n = static_cast<size_t>(state.range(0));
  AlignedVector<uint8_t> sequence(n / 8);
  for (size_t i = 0; i < sequence.size(); ++i) {
    sequence[i] = static_cast<uint8_t>(i * 151 + 7);
  }
  AlignedVector<int8_t> llr(n, int8_t{5});
  CycleCounter counter;
  counter.start();
  for (auto _ : state) {
    kernels->descramble(sequence.data(), llr.data(), n);
    benchmark::ClobberMemory();
  }
  report(state, counter, state.range(0), "LLR");
}

void map(benchmark::State& state, const MapperKernels* kernels, uint8_t qam_order) {
  const auto n = static_cast<size_t>(state.range(0));
  AlignedVector<uint8_t> bits(n * qam_order / 8 + 1);
  for (size_t i = 0; i < bits.size(); ++i) {
    bits[i] = static_cast<uint8_t>(i * 151 + 7);
  }
  AlignedVector<cf32> symbols(n);
  CycleCounter counter;
  counter.start();
  for (auto _ : state) {
    phy::detail::map(*kernels, qam_order, bits.data(), 0, 1.4F, symbols);
    benchmark::ClobberMemory();
  }
  report(state, counter, state.range(0), "RE");
}

[[maybe_unused]] const bool registered = [] {
  const auto add_sizes = [](benchmark::internal::Benchmark* bench) {
    for (const int64_t size : kSizes) {
      bench->Arg(size);
    }
  };
  for (const DemapperKernels* kernels : phy::detail::runnable_demapper_kernels()) {
    for (const uint8_t order : kOrders) {
      add_sizes(benchmark::RegisterBenchmark(
          ("demap/" + std::string(kernels->name) + "/Qm" + std::to_string(order)).c_str(), demap,
          kernels, order));
    }
    benchmark::RegisterBenchmark(("descramble/" + std::string(kernels->name)).c_str(), descramble,
                                 kernels)
        ->Arg(864)
        ->Arg(122'112);
  }
  for (const MapperKernels* kernels : phy::detail::runnable_mapper_kernels()) {
    for (const uint8_t order : kOrders) {
      add_sizes(benchmark::RegisterBenchmark(
          ("map/" + std::string(kernels->name) + "/Qm" + std::to_string(order)).c_str(), map,
          kernels, order));
    }
  }
  return true;
}();

}  // namespace
