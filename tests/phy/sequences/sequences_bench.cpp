#include <benchmark/benchmark.h>

#include <cstdint>
#include <vector>

#include "common/types.h"
#include "phy/sequences/gold.h"
#include "phy/sequences/low_papr.h"
#include "phy/sequences/pucch_hopping.h"
#include "phy/sequences/zadoff_chu.h"
#include "tests/bench/iterations.h"

namespace {

using namespace gstack;

constexpr uint32_t kInit = 0x2B5A17C3;

// First bit, the last SSB index of PBCH, the last REs of a 40 MHz DM-RS symbol, a late code block.
void gold_word(benchmark::State& state) {
  uint32_t start = static_cast<uint32_t>(state.range(0));
  for (auto _ : state) {
    benchmark::DoNotOptimize(start);
    benchmark::DoNotOptimize(phy::gold_word(kInit, start));
  }
}
BENCHMARK(gold_word)->Arg(0)->Arg(6048)->Arg(2543)->Arg(103'597);

// PDCCH of AL 1, 2, 4 and 8, PDSCH with 256QAM on 20 and 40 MHz.
void gold_scramble(benchmark::State& state) {
  const auto n_bits = static_cast<size_t>(state.range(0));
  AlignedVector<uint8_t> bits(n_bits / 8);
  for (auto _ : state) {
    phy::gold_scramble(kInit, 0, n_bits, bits.data());
    benchmark::ClobberMemory();
  }
  state.SetBytesProcessed(bench::iterations(state) * static_cast<int64_t>(bits.size()));
}
BENCHMARK(gold_scramble)->Arg(108)->Arg(216)->Arg(432)->Arg(864)->Arg(53'856)->Arg(111'936);

void gold_bits(benchmark::State& state) {
  const auto n_bits = static_cast<size_t>(state.range(0));
  AlignedVector<uint8_t> bits(n_bits / 8);
  for (auto _ : state) {
    phy::gold_bits(kInit, 1234, n_bits, bits.data());
    benchmark::ClobberMemory();
  }
}
BENCHMARK(gold_bits)->Arg(864)->Arg(111'936);

// DM-RS of one PDSCH symbol on 20 and 40 MHz.
void gold_qpsk(benchmark::State& state) {
  AlignedVector<cf32> r(static_cast<size_t>(state.range(0)));
  for (auto _ : state) {
    phy::gold_qpsk(kInit, 36, 1.4F, r);
    benchmark::ClobberMemory();
  }
}
BENCHMARK(gold_qpsk)->Arg(306)->Arg(636);

void low_papr_rb(benchmark::State& state) {
  std::array<cf32, 12> r;
  uint32_t shift = 7;
  for (auto _ : state) {
    benchmark::DoNotOptimize(shift);
    phy::low_papr_rb(17, shift, r);
    benchmark::DoNotOptimize(r);
  }
}
BENCHMARK(low_papr_rb);

void pucch_hopping(benchmark::State& state) {
  uint32_t slot = 18;
  for (auto _ : state) {
    benchmark::DoNotOptimize(slot);
    benchmark::DoNotOptimize(phy::pucch_group(true, 1007, slot, 1));
    benchmark::DoNotOptimize(phy::pucch_shift_hopping(1007, slot));
  }
}
BENCHMARK(pucch_hopping);

void prach_spectrum(benchmark::State& state) {
  phy::PrachPreamble preamble{.root = 57, .cyclic_shift = 46};
  for (auto _ : state) {
    benchmark::DoNotOptimize(preamble);
    benchmark::DoNotOptimize(phy::prach_spectrum(preamble));
  }
}
BENCHMARK(prach_spectrum);

}  // namespace
