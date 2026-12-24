// Writes one trace file with known events to the directory argv[1], for trace2perfetto_test.py.

#include <unistd.h>

#include <atomic>
#include <cstdio>

#include "common/trace/trace.h"

int main(int argc, char** argv) {
  namespace rt = gstack::rt;
  namespace trace = gstack::trace;
  if (argc != 2) {
    std::fputs("usage: common_trace_sample <directory>\n", stderr);
    return 2;
  }
  static const trace::EventId slot_event = trace::event("slot");
  static const trace::EventId encode_event = trace::event("encode");
  static const trace::EventId late_event = trace::event("late");

  trace::Config config;
  config.dir = argv[1];
  config.ring_mib = 1;
  config.dump_ms = 60'000;
  rt::ThreadSpec spec;
  spec.name = "trace";
  if (const auto r = trace::init(config, spec); !r) {
    std::fprintf(stderr, "%s\n", r.error().message.c_str());
    return 1;
  }

  const auto l1 = [](void*, const std::atomic<bool>&) noexcept {
    for (uint32_t slot = 0; slot < 100; ++slot) {
      const trace::Scope outer(slot_event, slot);
      trace::emit(encode_event, trace::Phase::begin, slot, slot * 2);
      trace::emit(encode_event, trace::Phase::end, slot);
    }
    // Dumped while the last scope is open.
    const trace::Scope open(slot_event, 100);
    trace::dump_and_wait("sample run", 20'000'000'000);
  };
  const auto l2 = [](void* ready, const std::atomic<bool>& stop) noexcept {
    trace::emit(slot_event, trace::Phase::end, 7);  // its begin is not in the file
    trace::emit(late_event, trace::Phase::instant, 20 * 1024 + 20 * 512 + 7, UINT32_MAX);
    static_cast<std::atomic<bool>*>(ready)->store(true);
    static_cast<std::atomic<bool>*>(ready)->notify_one();
    while (!stop.load()) {  // the ring ends with the thread
      usleep(1000);
    }
  };
  std::atomic<bool> ready{false};
  spec.name = "ran-slot";
  auto ran_slot = rt::Thread::start(spec, l2, &ready);
  if (!ran_slot) {
    return 1;
  }
  ready.wait(false);
  spec.name = "l1-dl";
  auto l1_dl = rt::Thread::start(spec, l1, nullptr);
  if (!l1_dl) {
    return 1;
  }
  l1_dl.value().join();
  trace::shutdown();
  return 0;
}
