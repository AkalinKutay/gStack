#include <benchmark/benchmark.h>

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "phy/crc/kernels.h"
#include "tests/bench/iterations.h"

namespace {

using gstack::phy::CrcType;
using gstack::phy::detail::CrcKernels;

// The shortest blocks, where a table look-up per byte can still win; DCI with 24 leading ones;
// small code block; largest BG2 and BG1 code block; largest TB of 40 MHz.
constexpr int64_t kSizes[] = {1, 2, 3, 4, 5, 6, 7, 8, 16, 40, 64, 480, 1056, 14084};

void remainder(benchmark::State& state, const CrcKernels* kernels) {
  const auto size = static_cast<size_t>(state.range(0));
  std::vector<uint8_t> data(size);
  for (size_t i = 0; i < size; ++i) {
    data[i] = static_cast<uint8_t>(i * 151 + 7);
  }
  for (auto _ : state) {
    benchmark::DoNotOptimize(data.data());
    benchmark::DoNotOptimize(
        gstack::phy::detail::crc(*kernels, CrcType::Crc24B, data.data(), size * 8));
  }
  state.SetBytesProcessed(gstack::bench::iterations(state) * state.range(0));
}

[[maybe_unused]] const bool registered = [] {
  for (const CrcKernels* kernels : gstack::phy::detail::runnable_crc_kernels()) {
    auto* bench = benchmark::RegisterBenchmark(("crc24b/" + std::string(kernels->name)).c_str(),
                                               remainder, kernels);
    for (const int64_t size : kSizes) {
      bench->Arg(size);
    }
  }
  return true;
}();

}  // namespace
