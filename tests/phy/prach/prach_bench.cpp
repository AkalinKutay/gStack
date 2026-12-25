#include <benchmark/benchmark.h>

#include <algorithm>
#include <span>
#include <string>
#include <vector>

#include "phy/uplink/prach_kernels.h"
#include "tests/phy/ldpc_encoder/cycle_counter.h"
#include "tests/phy/prach/prach_test_util.h"

// One occasion with one antenna; phy.md 5.4 allows 225 000 cycles on an E core for 22 roots at
// 40 MHz, and half of that at 20 MHz.

namespace {

using gstack::AlignedVector;
using gstack::cf32;
using gstack::cs16;
using namespace gstack::phy;

// One for all benchmarks: FFTW needs seconds to plan it.
PrachDetector& detector() {
  static PrachDetector instance(1'536, 1, FftPlanning::Measured);
  return instance;
}

// n_preambles: at 0 dB, of different roots.
void detect(benchmark::State& state, uint8_t format, uint16_t n_rb, uint8_t zcz_config,
            size_t n_preambles) {
  const ConfigRequest config =
      make_config({.format = format, .n_rb = n_rb, .n_rx = 1, .zcz_config = zcz_config});
  const PrachTables tables = make_prach_tables(config);
  const PrachPdu pdu = make_pdu(format);
  Slot slot(config);
  Random random(1);
  for (size_t i = 0; i < n_preambles; ++i) {
    slot.add_preamble({.index = static_cast<uint8_t>(7 * i),
                       .delay_ns = 1'000,
                       .amplitude = amplitude_at(0, config.fft_size),
                       .symbol = pdu.start_symbol},
                      random);
  }
  slot.add_noise(kNoisePower, random);
  const std::vector<std::span<const cs16>> samples = slot.samples();
  PrachDetections found;
  PrachDetector& planned = detector();
  test::run_and_count(state, tables.n_roots, [&] {
    planned.detect(tables, pdu, 0, samples, found);
    benchmark::ClobberMemory();
  });
  state.counters["found"] = static_cast<double>(found.size());
}
BENCHMARK_CAPTURE(detect, a2_20mhz_ncs46, kPrachFormatA2, 51, 14, 0);
BENCHMARK_CAPTURE(detect, a2_40mhz_ncs46, kPrachFormatA2, 106, 14, 0);
BENCHMARK_CAPTURE(detect, a2_40mhz_ncs46_8_preambles, kPrachFormatA2, 106, 14, 8);
BENCHMARK_CAPTURE(detect, b4_20mhz_ncs46, kPrachFormatB4, 51, 14, 0);
BENCHMARK_CAPTURE(detect, b4_40mhz_ncs46, kPrachFormatB4, 106, 14, 0);
BENCHMARK_CAPTURE(detect, a2_40mhz_ncs0, kPrachFormatA2, 106, 0, 0);

void kernels(benchmark::State& state, const detail::PrachKernels* table) {
  AlignedVector<cs16> samples(1'536, cs16{1'000, -2'000});
  AlignedVector<cf32> sum(1'536);
  AlignedVector<cf32> line(kPrachProfileSize, cf32{0.5F, -0.25F});
  AlignedVector<cf32> product(kPrachLength);
  AlignedVector<float> power(kPrachProfileSize);
  test::run_and_count(state, 1, [&] {
    std::ranges::fill(sum, cf32{});
    table->add_samples(samples.data(), sum.data(), sum.size());
    table->multiply(line.data(), line.data(), product.data(), product.size());
    benchmark::DoNotOptimize(table->add_power(line.data(), power.data(), power.size()));
    benchmark::ClobberMemory();
  });
}

[[maybe_unused]] const bool registered = [] {
  for (const detail::PrachKernels* const table : detail::runnable_prach_kernels()) {
    benchmark::RegisterBenchmark(("kernels/" + std::string(table->name)).c_str(), kernels, table);
  }
  return true;
}();

}  // namespace
