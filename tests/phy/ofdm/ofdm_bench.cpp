#include <benchmark/benchmark.h>

#include <algorithm>
#include <bit>
#include <cstdint>
#include <random>
#include <span>
#include <string>
#include <vector>

#include "common/arch/arch.h"
#include "phy/ofdm/demodulator.h"
#include "phy/ofdm/kernels.h"
#include "phy/ofdm/modulator.h"

// Slots of 14 symbols, one symbol and the kernels, 20 MHz (51 RB) and 40 MHz (106 RB). "kcycles" is
// what phy.md 5.4 sets the targets in: independent of the clock frequency "ghz", which is not fixed
// here. "kcycles_p10" is the tenth percentile: without the load that comes and goes on the other
// hardware thread of a P core, which the cell keeps empty (platform.md 2.1).

namespace {

namespace arch = gstack::arch;
using gstack::AlignedVector;
using gstack::cf32;
using gstack::cs16;
using namespace gstack::phy;

constexpr size_t kSymbols = kSymbolsPerSlot;

// Core cycles per tick of the constant-rate counter, from a chain of operations that each take one
// cycle and depend on the one before; phy.md 5.3 measures in the same way.
double cycles_per_tick() {
  constexpr int kSteps =
      16'000;  // long against the reorder buffer, which hides the end of the chain
  uint64_t value = 0x9E3779B97F4A7C15;
  benchmark::DoNotOptimize(value);
  const uint64_t begin = arch::ticks();
  for (int i = 0; i < kSteps; ++i) {
    value ^= std::rotr(value, 7);  // two operations
  }
  benchmark::DoNotOptimize(value);
  return 2 * kSteps / static_cast<double>(arch::ticks() - begin);
}

// Cycles of every iteration, with the clock frequency measured right after each group of them.
class CycleCounter {
 public:
  CycleCounter() { cycles_.reserve(1U << 20); }

  template <class Work>
  void measure(const Work& work) {
    const uint64_t begin = arch::ticks();
    work();
    const uint64_t end = arch::ticks();
    if (cycles_.size() == cycles_.capacity()) {
      return;
    }
    cycles_.push_back(static_cast<double>(end - begin));
    if (cycles_.size() % kGroup == 0) {
      const double rate = cycles_per_tick();
      for (size_t i = cycles_.size() - kGroup; i < cycles_.size(); ++i) {
        cycles_[i] *= rate;
      }
      rates_.push_back(rate);
    }
  }

  void report(benchmark::State& state) {
    cycles_.resize(cycles_.size() / kGroup * kGroup);
    if (cycles_.empty()) {  // the first, short runs of the library
      return;
    }
    state.counters["kcycles"] = quantile(cycles_, 0.5) / 1'000;
    state.counters["kcycles_p10"] = quantile(cycles_, 0.1) / 1'000;
    const double ns_per_tick = static_cast<double>(arch::ticks_to_ns(1U << 30)) / (1U << 30);
    state.counters["ghz"] = quantile(rates_, 0.5) / ns_per_tick;
  }

 private:
  static constexpr size_t kGroup = 16;

  // The value below which this part of them lies.
  static double quantile(std::vector<double>& values, double part) {
    const auto at =
        values.begin() + static_cast<ptrdiff_t>(part * static_cast<double>(values.size()));
    std::nth_element(values.begin(), at, values.end());
    return *at;
  }

  std::vector<double> cycles_, rates_;
};

OfdmConfig config_of(const benchmark::State& state) {
  const bool wide = state.range(0) == 40;
  return {.n_rb = static_cast<uint16_t>(wide ? 106 : 51),
          .fft_size = static_cast<uint16_t>(wide ? 1536 : 768),
          .carrier_hz = 3'600'000'000};
}

void fill_with_qpsk(ResourceGrid& grid) {
  std::mt19937_64 random(1);
  for (size_t l = 0; l < kSymbols; ++l) {
    for (cf32& re : grid.symbol(0, l)) {
      re = {(random() & 1) != 0 ? 0.7071F : -0.7071F, (random() & 1) != 0 ? 0.7071F : -0.7071F};
    }
  }
}

void modulate_slot(benchmark::State& state) {
  const OfdmConfig config = config_of(state);
  OfdmModulator modulator(config.fft_size, FftPlanning::Measured);
  const OfdmTxTables tables = make_tx_tables(config, -14);
  ResourceGrid grid(1, config.n_rb);
  fill_with_qpsk(grid);
  AlignedVector<cs16> samples(slot_samples(config.fft_size));
  CycleCounter cycles;
  for (auto _ : state) {
    cycles.measure([&] {
      benchmark::DoNotOptimize(modulator.modulate_slot(tables, 0, grid, 0, 0x3FFF, samples));
      benchmark::ClobberMemory();
    });
  }
  cycles.report(state);
}
BENCHMARK(modulate_slot)->Arg(20)->Arg(40);

void demodulate(benchmark::State& state, size_t n_symbols) {
  const OfdmConfig config = config_of(state);
  // Measured as well: planning by estimate would discard the measurements of earlier runs.
  OfdmModulator modulator(config.fft_size, FftPlanning::Measured);
  OfdmDemodulator demodulator(config.fft_size, FftPlanning::Measured);
  const OfdmRxTables tables = make_rx_tables(config);
  ResourceGrid grid(1, config.n_rb);
  fill_with_qpsk(grid);
  AlignedVector<cs16> samples(slot_samples(config.fft_size));
  modulator.modulate_slot(make_tx_tables(config, -14), 0, grid, 0, 0x3FFF, samples);
  CycleCounter cycles;
  size_t l = 0;
  for (auto _ : state) {
    cycles.measure([&] {
      for (size_t i = 0; i < n_symbols; ++i) {
        demodulator.demodulate_symbol(tables, 0, l, samples, grid.symbol(0, l));
        l = (l + 1) % kSymbols;
      }
      benchmark::ClobberMemory();
    });
  }
  cycles.report(state);
}
BENCHMARK_CAPTURE(demodulate, slot, kSymbols)->Arg(20)->Arg(40);
BENCHMARK_CAPTURE(demodulate, symbol, 1)->Arg(20)->Arg(40);

// The transform alone, 14 times, for the comparison with phy.md 5.3.
void fft_slot(benchmark::State& state, FftDirection direction) {
  const auto size = static_cast<size_t>(state.range(0));
  const Fft fft(size, direction, FftPlanning::Measured);
  AlignedVector<cf32> in(size, cf32{0.5F, -0.25F});
  AlignedVector<cf32> out(size);
  CycleCounter cycles;
  for (auto _ : state) {
    cycles.measure([&] {
      for (size_t i = 0; i < kSymbols; ++i) {
        fft.run(in.data(), out.data());
      }
      benchmark::ClobberMemory();
    });
  }
  cycles.report(state);
}
BENCHMARK_CAPTURE(fft_slot, forward, FftDirection::Forward)->Arg(768)->Arg(1536);
BENCHMARK_CAPTURE(fft_slot, inverse, FftDirection::Inverse)->Arg(768)->Arg(1536);

// One symbol of 40 MHz through the kernels.
void kernels_symbol(benchmark::State& state, const detail::OfdmKernels* kernels) {
  AlignedVector<cf32> in(1'536, cf32{1'000.4F, -2'000.6F});
  AlignedVector<cf32> scaled(1'536);
  AlignedVector<cs16> samples(1'644);
  CycleCounter cycles;
  for (auto _ : state) {
    cycles.measure([&] {
      kernels->scale(in.data(), {0.5F, 0.5F}, scaled.data(), 1'272);
      benchmark::DoNotOptimize(kernels->to_int16(in.data(), samples.data(), 1'536));
      kernels->to_float(samples.data(), scaled.data(), 1'536);
      benchmark::ClobberMemory();
    });
  }
  cycles.report(state);
}

[[maybe_unused]] const bool registered = [] {
  for (const detail::OfdmKernels* kernels : detail::runnable_ofdm_kernels()) {
    benchmark::RegisterBenchmark(("kernels_symbol/" + std::string(kernels->name)).c_str(),
                                 kernels_symbol, kernels);
  }
  return true;
}();

}  // namespace
