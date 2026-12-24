#include <benchmark/benchmark.h>

#include <atomic>

#include "common/metrics/metrics.h"
#include "common/rt/thread.h"

namespace gstack::metrics {
namespace {

struct Work {
  benchmark::State& state;
  void (*body)(benchmark::State&);
};

// The cells of an rt::Thread are its own; the benchmark's thread would use the shared ones.
void run_in_thread(benchmark::State& state, void (*body)(benchmark::State&)) {
  Work work{state, body};
  rt::ThreadSpec spec;
  spec.name = "bench";
  auto thread = rt::Thread::start(
      spec,
      [](void* w, const std::atomic<bool>&) noexcept {
        static_cast<Work*>(w)->body(static_cast<Work*>(w)->state);
      },
      &work);
  if (thread) {
    thread.value().join();
  } else {
    state.SkipWithError(thread.error().message.c_str());
  }
}

void BM_CounterAdd(benchmark::State& state) {
  run_in_thread(state, [](benchmark::State& s) {
    Counter& c = counter("bench_total");
    for (auto _ : s) c.add();
  });
}
BENCHMARK(BM_CounterAdd);

void BM_CounterAddShared(benchmark::State& state) {
  Counter& c = counter("bench_total");
  for (auto _ : state) c.add();
}
BENCHMARK(BM_CounterAddShared);

void BM_HistogramRecord(benchmark::State& state) {
  run_in_thread(state, [](benchmark::State& s) {
    Histogram& h = histogram("bench_us");
    uint64_t value = 1;
    for (auto _ : s) {
      h.record(value);
      value = value * 5 % 1021;  // all buckets up to 1023, without a pattern to predict
    }
  });
}
BENCHMARK(BM_HistogramRecord);

}  // namespace
}  // namespace gstack::metrics
