#include <benchmark/benchmark.h>

#include <atomic>
#include <filesystem>
#include <string>

#include "common/trace/trace.h"

namespace gstack::trace {
namespace {

const EventId kEvent = event("bench");

// The calling thread has no ring: the cost with tracing switched off.
void BM_EmitOff(benchmark::State& state) {
  uint32_t slot = 0;
  for (auto _ : state) {
    emit(kEvent, Phase::instant, slot++);
    benchmark::ClobberMemory();
  }
}
BENCHMARK(BM_EmitOff);

struct Work {
  benchmark::State& state;
  void (*body)(benchmark::State&);
};

// Only an rt::Thread gets a ring. Without a mask in its spec it stays on the CPUs of this thread.
void run_traced(benchmark::State& state, void (*body)(benchmark::State&)) {
  const std::string dir = std::filesystem::temp_directory_path().string();
  rt::ThreadSpec spec;
  spec.name = "trace";
  if (const Result<void> r = init({.dir = dir}, spec); !r) {
    state.SkipWithError(r.error().message.c_str());
    return;
  }
  Work work{state, body};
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
  shutdown();
}

void BM_Emit(benchmark::State& state) {
  run_traced(state, [](benchmark::State& s) {
    uint32_t slot = 0;
    for (auto _ : s) {
      emit(kEvent, Phase::instant, slot++, 7);
      benchmark::ClobberMemory();
    }
  });
}
BENCHMARK(BM_Emit);

void BM_Scope(benchmark::State& state) {
  run_traced(state, [](benchmark::State& s) {
    uint32_t slot = 0;
    for (auto _ : s) {
      const Scope scope(kEvent, slot++);
      benchmark::ClobberMemory();
    }
  });
}
BENCHMARK(BM_Scope);

}  // namespace
}  // namespace gstack::trace
