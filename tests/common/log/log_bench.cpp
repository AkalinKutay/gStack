#include <benchmark/benchmark.h>
#include <unistd.h>

#include <cstdint>
#include <string>
#include <string_view>

#include "common/arch/arch.h"
#include "common/log/log.h"
#include "common/metrics/metrics.h"

namespace gstack::log {
namespace {

void BM_LevelOff(benchmark::State& state) {
  set_level(Module::phy, Level::error);
  uint32_t slot = 0;
  for (auto _ : state) {
    GSTACK_LOG(phy, warn, "late slot={} margin_us={}", slot++, 12);
    benchmark::ClobberMemory();
  }
  set_level(Module::phy, Level::info);
}
BENCHMARK(BM_LevelOff);

constexpr uint64_t kBatch = 512;
constexpr uint64_t kIterations = 30 * kBatch;

// Batches that fit the ring; the log thread empties it between them.
template <class Body>
void timed_batches(benchmark::State& state, Body body) {
  rt::ThreadSpec spec;
  spec.name = "log";
  Config config;
  config.path = "/dev/null";
  config.levels.fill(Level::info);
  if (const Result<void> r = init(config, spec); !r) {
    state.SkipWithError(r.error().message.c_str());
    return;
  }
  metrics::Counter& dropped = metrics::counter("log_dropped", "main");
  const uint64_t dropped_before = dropped.value();
  while (state.KeepRunningBatch(kBatch)) {
    const uint64_t start = arch::ticks();
    for (uint32_t i = 0; i < kBatch; ++i) body(i);
    state.SetIterationTime(static_cast<double>(arch::ticks_to_ns(arch::ticks() - start)) * 1e-9);
    usleep(15'000);
  }
  if (dropped.value() != dropped_before) {
    state.SkipWithError("the log thread did not keep up");
  }
  shutdown();
}

void BM_TwoNumbers(benchmark::State& state) {
  timed_batches(state,
                [](uint32_t i) { GSTACK_LOG(phy, warn, "late slot={} margin_us={}", i, 12); });
}
BENCHMARK(BM_TwoNumbers)->UseManualTime()->Iterations(kIterations);

void BM_NumberAndText(benchmark::State& state) {
  timed_batches(state, [](uint32_t i) {
    GSTACK_LOG(phy, warn, "late slot={} stage={}", i, std::string_view("ldpc-decode"));
  });
}
BENCHMARK(BM_NumberAndText)->UseManualTime()->Iterations(kIterations);

}  // namespace
}  // namespace gstack::log
