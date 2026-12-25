// The cost of PDCP for one SDU of a DRB, warm caches. Run it pinned: taskset -c <cpu>. The column
// per_SDU is the result; argument: bytes of the SDU.

#include <benchmark/benchmark.h>
#include <time.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "tests/bench/iterations.h"
#include "tests/ran/pdcp/support.h"

namespace gstack::ran::test {
namespace {

End::Setup setup(PdcpSide side, bool am, bool integrity) {
  End::Setup setup;
  setup.side = side;
  setup.config = am ? am_config() : um_config();
  setup.config.sn_bits = 18;
  setup.config.discard_ms = kInf16;
  setup.config.t_reordering_ms = kInf16;
  setup.security = security(NeaId::Nea2, NiaId::Nia2, integrity, 1);
  setup.small_blocks = 1024;
  return setup;
}

void report(benchmark::State& state, size_t sdus_per_iteration) {
  state.counters["per_SDU"] = benchmark::Counter(
      static_cast<double>(bench::iterations(state)) * static_cast<double>(sdus_per_iteration),
      benchmark::Counter::kIsRate | benchmark::Counter::kInvert);
}

// From SDAP to the ring to RLC and until RLC has confirmed it. `batch` SDUs come at a time.
void transmit(benchmark::State& state, bool am, bool integrity, uint32_t batch) {
  End end(setup(PdcpSide::Gnb, am, integrity));
  const Bytes sdu(static_cast<size_t>(state.range(0)), 0x55);
  pdcp::DrbTx& tx = end.drb().tx;
  for (auto _ : state) {
    for (uint32_t i = 0; i < batch; ++i) {
      BufferPtr buffer = (*end.small).try_acquire();
      buffer.set_window(16, static_cast<uint32_t>(sdu.size()));
      tx.on_sdu(std::move(buffer), 0);
    }
    while (tx.pump(UINT32_MAX) != 0) {
    }
    RlcSdu out{};
    while (end.ring->try_pop(out)) {
      BufferPtr::adopt(out.sdu);
    }
    tx.on_status(
        {.type = RlcStatus::Type::Delivered, .bearer = end.bearer(kEpoch), .value = out.pdcp_sn});
  }
  report(state, batch);
}

// From RLC to SDAP, in order. The PDUs are written into their blocks between the runs.
void receive(benchmark::State& state, bool integrity) {
  constexpr uint32_t kPdus = 256;
  End ue(setup(PdcpSide::Ue, true, integrity));
  for (uint32_t i = 0; i < kPdus; ++i) {
    ue.send(Bytes(static_cast<size_t>(state.range(0)), 0x55));
  }
  std::vector<Pdu> pdus;
  while (pdus.size() < kPdus) {
    ue.pump_all();
    for (Pdu& pdu : ue.take()) {
      pdus.push_back(std::move(pdu));
    }
  }
  class Drop final : public IDrbSink {
   public:
    void on_drb_sdu(const BearerId&, uint32_t, BufferPtr) noexcept override { ++sdus; }
    void on_drb_integrity_failure(const BearerId&, uint32_t) noexcept override {}
    void on_count_threshold(const BearerId&, uint32_t) noexcept override {}
    size_t sdus = 0;
  } sink;
  End gnb(setup(PdcpSide::Gnb, true, integrity));
  const End::Setup config = setup(PdcpSide::Gnb, true, integrity);
  size_t runs = 0;
  std::vector<BufferRef> blocks(kPdus);
  for (auto _ : state) {
    gnb.drb().close();
    gnb.drb().open({.bearer = gnb.bearer(kEpoch),
                    .config = config.config,
                    .sink = &sink,
                    .compressor = nullptr},
                   config.security);
    for (uint32_t i = 0; i < kPdus; ++i) {
      blocks[i] = gnb.blocks.buffer(pdus[i].bytes).release();
    }
    const auto start = std::chrono::steady_clock::now();
    for (const BufferRef& block : blocks) {
      gnb.drb().rx.on_sdu({.bearer = gnb.bearer(kEpoch), .sdu = block, .barrier = false});
    }
    const std::chrono::duration<double> time = std::chrono::steady_clock::now() - start;
    state.SetIterationTime(time.count());
    ++runs;
  }
  if (sink.sdus != runs * kPdus) {
    state.SkipWithError("SDUs were not delivered");
  }
  report(state, kPdus);
}

// 9.5: the SDUs of the RLC fill target change over to new keys.
void reencrypt(benchmark::State& state) {
  End end(setup(PdcpSide::Gnb, true, true));
  const auto size = static_cast<uint32_t>(state.range(0));
  const uint32_t sdus = pdcp::kRlcFillTarget / (size + 7);
  for (uint32_t i = 0; i < sdus; ++i) {
    end.send(Bytes(size, 0x55));
  }
  end.take_all();
  uint16_t epoch = kEpoch;
  size_t written = 0;
  for (auto _ : state) {
    ++epoch;
    end.reestablish(epoch, security(NeaId::Nea2, NiaId::Nia2, true, static_cast<uint8_t>(epoch)));
    end.rx_barrier(epoch);
    const auto start = std::chrono::steady_clock::now();
    end.tx_barrier(epoch);
    while (const size_t bytes = end.pump()) {
      written += bytes;
    }
    const std::chrono::duration<double> time = std::chrono::steady_clock::now() - start;
    state.SetIterationTime(time.count());
    end.take();
  }
  if (written != size_t{sdus} * (size + 7) * static_cast<size_t>(bench::iterations(state))) {
    state.SkipWithError("SDUs were not sent again");
  }
  report(state, sdus);
}

// --- The longest call ---------------------------------------------------------------------------

// CPU time, so that another thread on the CPU does not count.
class Longest {
 public:
  template <class F>
  auto operator()(F call) {
    const double start = now();
    const auto result = call();
    seconds_ = std::max(seconds_, now() - start);
    return result;
  }
  double seconds() const { return seconds_; }

 private:
  static double now() {
    timespec time{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &time);
    return static_cast<double>(time.tv_sec) + static_cast<double>(time.tv_nsec) * 1e-9;
  }

  double seconds_ = 0;
};

SecurityConfig keys_of(bool snow3g, uint16_t epoch) {
  return snow3g ? security(NeaId::Nea1, NiaId::Nia1, true, static_cast<uint8_t>(epoch))
                : security(NeaId::Nea2, NiaId::Nia2, true, static_cast<uint8_t>(epoch));
}

// A DRB with all buffers of pkt_up. The calls of a scenario go through Longest until nothing is
// left of what it is about.
End::Setup full(bool snow3g, uint16_t discard_ms = kInf16) {
  End::Setup setup;
  setup.config.discard_ms = discard_ms;
  setup.security = keys_of(snow3g, kEpoch);
  setup.small_blocks = 16384;
  return setup;
}
void send_many(End& end, uint32_t sdus, uint32_t size) {
  const Bytes sdu(size, 0x55);
  for (uint32_t i = 0; i < sdus; ++i) {
    end.send(sdu);
  }
}
void barrier(End& end, uint16_t epoch, const SecurityConfig& keys, Longest& longest) {
  longest([&] { return end.reestablish(epoch, keys), 0; });
  longest([&] { return end.rx_barrier(epoch), 0; });
  longest([&] { return end.tx_barrier(epoch), 0; });
}
// n SDUs of one byte with the COUNTs from 1 on.
void receive_many(End& end, uint32_t n) {
  constexpr uint32_t kPdu = 8, kInBlock = 1024;
  for (uint32_t i = 0; i < n; i += kInBlock) {
    const BufferPtr tb = end.blocks.buffer(Bytes(size_t{kInBlock} * kPdu));
    for (uint32_t k = 0; k < std::min(kInBlock, n - i); ++k) {
      const uint32_t count = 1 + i + k;
      const std::span<uint8_t> pdu = tb.bytes().subspan(size_t{k} * kPdu, kPdu);
      pdcp::SnFormat(18).write_header(pdu, pdcp::kDataPdu, count);
      end.drb().rx.on_sdu({.bearer = end.bearer(end.drb().rx.active_epoch()),
                           .sdu = BufferView(tb, k * kPdu, kPdu).share(),
                           .barrier = false});
    }
  }
}

// Nothing is confirmed in four epochs, and a part of the SDUs is sent in each of them.
void many_epochs(End& end, Longest& longest, bool snow3g) {
  send_many(end, 8192, 1400);
  end.take_all();
  for (uint16_t epoch = 2; epoch < 8; ++epoch) {
    barrier(end, epoch, keys_of(snow3g, epoch), longest);
    for (int sent = 0; sent < 3000 / epoch;) {
      longest([&] { return end.pump(); });
      sent += static_cast<int>(end.take().size());
    }
  }
}
void small_sdus(End& end, Longest& longest, bool /*snow3g*/) {
  send_many(end, 16384, 4);
  for (int idle = 0; idle < kIdleCalls;) {
    idle = longest([&] { return end.pump(); }) == 0 ? idle + 1 : 0;
    end.take();
  }
}
void delivery(End& end, Longest& longest, bool /*snow3g*/) {
  send_many(end, 16384, 100);
  end.take_all();
  longest([&] { return end.delivered(16383), 0; });
  for (uint64_t now = 1; now < 20; ++now) {
    longest([&] { return end.tick(now), 0; });
  }
}
void status_report(End& end, Longest& longest, bool snow3g) {
  send_many(end, 16384, 100);
  end.take_all();
  barrier(end, 2, keys_of(snow3g, 2), longest);
  Bytes report(5 + 16384 / 8, 0xFF);
  std::fill_n(report.begin(), 5, uint8_t{0});  // all but the first one
  longest([&] { return end.receive(report), 0; });
  for (int i = 0; i < kIdleCalls; ++i) {
    longest([&] { return end.pump(); });
  }
}
void expiry(End& end, Longest& longest, bool /*snow3g*/) {
  send_many(end, 16384, 100);
  for (uint64_t now = 200'000; now < 200'020; ++now) {
    longest([&] { return end.tick(now), 0; });
  }
}
void release(End& end, Longest& longest, bool /*snow3g*/) {
  send_many(end, 16384, 100);
  longest([&] { return end.drb().close(), 0; });
  for (bool done = false; !done;) {
    done = longest([&] {
      pdcp::Work work;
      return end.drb().drain(work, true);
    });
  }
}
void reordering(End& end, Longest& longest, bool /*snow3g*/) {
  receive_many(end, 60'000);
  end.tick(1);
  for (uint64_t now = 100'000; now < 100'240; ++now) {
    longest([&] { return end.tick(now), 0; });
  }
}
void own_status_report(End& end, Longest& longest, bool /*snow3g*/) {
  receive_many(end, 60'000);
  barrier(end, 2, SecurityConfig{}, longest);
  longest([&] { return end.pump(); });
}

struct Scenario {
  const char* name;
  void (*run)(End&, Longest&, bool snow3g);
  bool snow3g, plain;
  uint16_t discard_ms;
};
void longest_call(benchmark::State& state, const Scenario& scenario) {
  for (auto _ : state) {
    End::Setup setup = full(scenario.snow3g, scenario.discard_ms);
    if (scenario.plain) {
      setup.security = SecurityConfig{};
    }
    setup.config.status_report_required = scenario.run == own_status_report;
    End end(setup);
    end.sink.drops = true;
    Longest longest;
    scenario.run(end, longest, scenario.snow3g);
    state.SetIterationTime(longest.seconds());
  }
}

const bool kRegistered = [] {
  static constexpr Scenario kScenarios[] = {
      {"many_epochs/nea2_nia2", many_epochs, false, false, kInf16},
      {"many_epochs/nea1_nia1", many_epochs, true, false, kInf16},
      {"small_sdus/nea2_nia2", small_sdus, false, false, kInf16},
      {"small_sdus/nea1_nia1", small_sdus, true, false, kInf16},
      {"delivery", delivery, false, false, kInf16},
      {"status_report", status_report, false, false, kInf16},
      {"expiry", expiry, false, false, 150},
      {"release", release, false, false, kInf16},
      {"reordering", reordering, false, true, kInf16},
      {"own_status_report", own_status_report, false, true, kInf16},
  };
  for (const Scenario& scenario : kScenarios) {
    benchmark::RegisterBenchmark(
        (std::string("longest_call/") + scenario.name).c_str(),
        [&scenario](benchmark::State& state) { longest_call(state, scenario); })
        ->UseManualTime()
        ->Iterations(1)
        ->Unit(benchmark::kMicrosecond);
  }
  return true;
}();

void sizes(benchmark::internal::Benchmark* b) { b->Arg(64)->Arg(300)->Arg(1400); }

BENCHMARK_CAPTURE(transmit, am_nea2_nia2_one, true, true, 1)->Apply(sizes);
BENCHMARK_CAPTURE(transmit, am_nea2_nia2_batch, true, true, 32)->Apply(sizes);
BENCHMARK_CAPTURE(transmit, am_nea2_batch, true, false, 32)->Apply(sizes);
BENCHMARK_CAPTURE(transmit, um_nea2_nia2_one, false, true, 1)->Apply(sizes);
BENCHMARK_CAPTURE(receive, nea2_nia2, true)->Apply(sizes)->UseManualTime();
BENCHMARK_CAPTURE(receive, nea2, false)->Apply(sizes)->UseManualTime();
BENCHMARK(reencrypt)->Apply(sizes)->UseManualTime();

}  // namespace
}  // namespace gstack::ran::test
