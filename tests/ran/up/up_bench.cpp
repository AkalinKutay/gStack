// ran-up with the real PDCP, SDAP and N3 port, over the loopback device in a network of its own.
//   uplink, downlink   time of ran-up for one packet, in batches of 256; arguments: bytes, and
//                      whether the DRB has integrity protection besides NEA2. Pin it to one CPU:
//                      taskset -c <cpu>.
//   the others         three threads: ran-slot (CPU 2, FIFO 80) writes once in a slot, ran-up runs
//                      on CPU 10 (FIFO 50), the UPF on CPU 3. How long messages wait in the ring
//                      until PDCP gets them, in us; the worst of all iterations. voice_to_upf also
//                      has the time until the slot is over in which the UE has made the packet.
//                      blocks: the most of tb_ul, pkt_slot and pkt_slot_large that were held;
//                      dropped: packets that the queue for N3 has refused, in all iterations.

#include <benchmark/benchmark.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <time.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

#include "common/metrics/metrics.h"
#include "common/rt/thread.h"
#include "ran/gtpu/n3_port.h"
#include "ran/pdcp/pdcp.h"
#include "tests/bench/iterations.h"
#include "tests/ran/up/support.h"
#include "tests/ran/up/ul_source.h"

namespace gstack::ran {
namespace {

using namespace test;
using Steady = std::chrono::steady_clock;

void enter_network_once() {
  static bool ready = [] {
    enter_network();
    cpu_set_t cpus;
    GSTACK_ASSERT(sched_getaffinity(0, sizeof(cpus), &cpus) == 0);
    set_up_network();
    GSTACK_ASSERT(sched_setaffinity(0, sizeof(cpus), &cpus) == 0);
    return true;
  }();
  benchmark::DoNotOptimize(ready);
}

// Room for all packets of a run, if net.core.rmem_max allows it
void hold_all(const Peer& peer) {
  const int bytes = 8'000'000;
  setsockopt(peer.fd(), SOL_SOCKET, SO_RCVBUF, &bytes, sizeof(bytes));
}

uint64_t now_ns() {
  timespec now{};
  clock_gettime(CLOCK_MONOTONIC, &now);
  return static_cast<uint64_t>(now.tv_sec) * 1'000'000'000 + static_cast<uint64_t>(now.tv_nsec);
}

uint32_t teid_of(UeKey ue) {
  return uint32_t{ue.generation} << 20 | static_cast<uint32_t>(ue.index) << 8 | kSession;
}

// Passes everything to the real PDCP and notes when it came. One FIFO of times for each UE, which
// has one DRB here.
class TimedPdcp final : public IDrbPdcpFactory {
 public:
  struct Times {
    std::vector<uint64_t> written = std::vector<uint64_t>(1 << 20);  // by ran-slot
    std::vector<uint32_t> waited_ns;
    size_t n_written = 0, n_read = 0;

    void write(uint64_t now) { written[n_written++ % written.size()] = now; }
    void read() {
      const uint64_t since = written[n_read++ % written.size()];
      if (waited_ns.size() < waited_ns.capacity()) {
        waited_ns.push_back(static_cast<uint32_t>(now_ns() - since));
      }
    }
  };
  TimedPdcp(IDrbPdcpFactory& real, size_t ues) : real_(real), times(ues) {
    for (Times& each : times) {
      each.waited_ns.reserve(1 << 20);
    }
  }

  DrbPdcp open(const BearerId& bearer, const PdcpConfig& config, const SecurityConfig& security,
               IDrbSink& sink) noexcept override {
    const DrbPdcp pdcp = real_.open(bearer, config, security, sink);
    drbs_.push_back(std::make_unique<Rx>(*pdcp.rx, times[static_cast<size_t>(bearer.ue.index)]));
    return {.tx = pdcp.tx, .rx = drbs_.back().get()};
  }
  void close(const DrbPdcp& /*drb*/) noexcept override {}

 private:
  struct Rx final : public IPdcpRx {
    Rx(IPdcpRx& to, Times& of) : real(to), times(of) {}
    void on_sdu(const RlcRxSdu& sdu) noexcept override {
      times.read();
      real.on_sdu(sdu);
    }
    void tick(uint64_t now_us) noexcept override { real.tick(now_us); }
    void reconfigure(const PdcpConfig& config) noexcept override { real.reconfigure(config); }
    void reestablish(uint16_t epoch, const SecurityConfig& keys) noexcept override {
      real.reestablish(epoch, keys);
    }
    uint16_t active_epoch() const noexcept override { return real.active_epoch(); }
    IPdcpRx& real;
    Times& times;
  };
  IDrbPdcpFactory& real_;
  std::vector<std::unique_ptr<Rx>> drbs_;

 public:
  std::vector<Times> times;
};

UeKey key(size_t ue) { return UlSource::key(ue); }

RlcRxSdu make(UlSource& ues, size_t ue, size_t bytes) {
  const RlcRxSdu message = ues.make(ue, bytes, now_ns());
  GSTACK_ASSERT(message.sdu.block != nullptr && "no block is left");
  return message;
}

// ran-up with one DRB for each UE. Belongs to the thread that makes it.
struct Rig {
  Rig(fakes::Rings& to, FdNotifier& wake, size_t ues, bool integrity, bool timed,
      const UpLimits& limits = {})
      : rings(to),
        events(rings.up_evt, *ran_cp),
        n3(std::move(make_n3_port({.local_address = ip(kGnb)}, *packets, *large, events)).value()),
        real(make_drb_pdcp_factory(
            PdcpSide::Gnb, {.out = rings.dl_sdu, .packets = *packets, .large_packets = *large})),
        times(*real, ues),
        up(std::move(RanUp::create({.pdcp = timed ? static_cast<IDrbPdcpFactory&>(times) : *real,
                                    .sdap = *sdap,
                                    .n3 = *n3,
                                    .events = events,
                                    .up_cmd = rings.up_cmd,
                                    .ul_sdu = rings.ul_sdu,
                                    .rlc_status = rings.rlc_status,
                                    .dl_sdu = rings.dl_sdu,
                                    .wake = wake,
                                    .clock = clock},
                                   limits))
               .value()) {
    for (size_t i = 0; i < ues; ++i) {
      GSTACK_ASSERT(rings.up_cmd.try_push(add_session(key(i), kSession)));
      GSTACK_ASSERT(rings.up_cmd.try_push(add_drb(key(i), kSession, kDrb, 1, integrity)));
      up->run_once();
    }
  }

  fakes::Rings& rings;
  SlotClock clock{SlotClock::Mode::realtime, 23'040'000, 11'520, 0};
  std::unique_ptr<FdNotifier> ran_cp = std::move(FdNotifier::create()).value();
  UpEvents events;
  Pool packets{2304, 16384}, large{9344, 512};
  std::unique_ptr<ISdap> sdap = make_sdap();
  std::unique_ptr<IN3Port> n3;
  std::unique_ptr<IDrbPdcpFactory> real;
  TimedPdcp times;
  std::unique_ptr<RanUp> up;
};

// --- Cost of a packet
// ------------------------------------------------------------------------------

constexpr size_t kPackets = 256;

void report(benchmark::State& state, double seconds) {
  state.counters["per_packet"] =
      benchmark::Counter(seconds / (static_cast<double>(bench::iterations(state)) * kPackets),
                         benchmark::Counter::kDefaults);
}

void uplink(benchmark::State& state) {
  enter_network_once();
  Peer upf;
  hold_all(upf);
  auto rings = std::make_unique<fakes::Rings>();
  auto wake = std::move(FdNotifier::create()).value();
  UlSource ues(1, {.integrity = state.range(1) != 0});
  Rig rig(*rings, *wake, 1, state.range(1) != 0, false,
          {.uplink = {.packets_per_ms = 1'000'000, .saved_packets = 1'000'000}});
  upf.discard();  // the first Echo Request
  double seconds = 0;
  size_t received = 0;
  for (auto _ : state) {
    for (size_t i = 0; i < kPackets; ++i) {
      GSTACK_ASSERT(rings->ul_sdu.try_push(make(ues, 0, static_cast<size_t>(state.range(0)))));
    }
    const auto start = Steady::now();
    while (rig.up->run_once()) {
    }
    const std::chrono::duration<double> time = Steady::now() - start;
    state.SetIterationTime(time.count());
    seconds += time.count();
    received += upf.discard();
  }
  if (received != kPackets * static_cast<size_t>(bench::iterations(state))) {
    state.SkipWithError("packets are missing");
  }
  report(state, seconds);
}
BENCHMARK(uplink)->ArgsProduct({{64, 300, 1400}, {0, 1}})->UseManualTime();

void downlink(benchmark::State& state) {
  enter_network_once();
  Peer upf;
  auto rings = std::make_unique<fakes::Rings>();
  auto wake = std::move(FdNotifier::create()).value();
  Rig rig(*rings, *wake, 1, state.range(1) != 0, false);
  const Bytes datagram =
      dl_g_pdu(teid_of(key(0)), kQfi, pattern(static_cast<size_t>(state.range(0))));
  double seconds = 0;
  size_t written = 0;
  for (auto _ : state) {
    double time = 0;
    for (size_t sent = 0; sent < kPackets; sent += 32) {  // below the fill target of RLC
      for (int i = 0; i < 32; ++i) {
        upf.send(datagram);
      }
      const auto start = Steady::now();
      while (rig.up->run_once()) {
      }
      time += std::chrono::duration<double>(Steady::now() - start).count();
      RlcSdu sdu{};
      while (rings->dl_sdu.try_pop(sdu)) {
        BufferPtr::adopt(sdu.sdu);
        ++written;
      }
      GSTACK_ASSERT(rings->rlc_status.try_push(
          {.type = RlcStatus::Type::Delivered, .bearer = sdu.bearer, .value = sdu.pdcp_sn}));
    }
    state.SetIterationTime(time);
    seconds += time;
  }
  if (written != kPackets * static_cast<size_t>(bench::iterations(state))) {
    state.SkipWithError("packets are missing");
  }
  report(state, seconds);
}
BENCHMARK(downlink)->ArgsProduct({{64, 300, 1400}, {0, 1}})->UseManualTime();

// --- Waiting in the ring
// -----------------------------------------------------------------------------

struct Load {
  size_t ues;
  double dl_per_ms, ul_per_ms;  // packets of 1400 bytes, for the first UE
  double voice_per_ms;          // packets of 100 bytes in each direction, for each of the others
  size_t run;                   // SDUs that the first UE releases at once, halfway
  double seconds;
  size_t run_bytes = 64;  // of each
  // UEs that fill a transport block with small SDUs in every UL slot (2.7), one slot of five
  size_t flooding = 0, flood_sdus = 0, flood_bytes = 0;
};
constexpr size_t kRunInSlot = 472;

rt::ThreadSpec spec(const char* name, size_t cpu, int priority) {
  rt::ThreadSpec spec;
  spec.name = name;
  spec.cpus.set(cpu);
  spec.policy = rt::SchedPolicy::fifo;
  spec.priority = priority;
  return spec;
}

struct Test {
  explicit Test(const Load& of) : load(of) {}

  const Load load;
  fakes::Rings rings;
  std::unique_ptr<FdNotifier> wake = std::move(FdNotifier::create()).value();
  std::unique_ptr<UlSource> ues;
  std::unique_ptr<Rig> rig;  // holds blocks of the UEs
  std::atomic<bool> up_ready{false}, slot_done{false};
  double cpu_share = 0;
  std::vector<uint32_t> to_upf_ns;  // from the UE to the UPF, UEs with voice only
  size_t ul_sent = 0, ring_full = 0;
};

void run_up(void* context, const std::atomic<bool>& stop) noexcept {
  const rt::RtExemption exempt;
  Test& test = *static_cast<Test*>(context);
  test.rig = std::make_unique<Rig>(test.rings, *test.wake, test.load.ues, true, true);
  const auto start = Steady::now();
  test.up_ready = true;
  test.rig->up->run(stop);
  rusage usage{};
  getrusage(RUSAGE_THREAD, &usage);
  const auto seconds = [](const timeval& time) {
    return static_cast<double>(time.tv_sec) + static_cast<double>(time.tv_usec) * 1e-6;
  };
  test.cpu_share = (seconds(usage.ru_utime) + seconds(usage.ru_stime)) /
                   std::chrono::duration<double>(Steady::now() - start).count();
}

// One slot after the other. The UEs' packets are made before the time that is written down.
void run_slot(void* context, const std::atomic<bool>& stop) noexcept {
  const rt::RtExemption exempt;
  Test& test = *static_cast<Test*>(context);
  const Load& load = test.load;
  // More blocks of tb_ul than there are, to see how many it would take
  test.ues = std::make_unique<UlSource>(load.ues, UlSource::Options{.transport_blocks = 6000});
  std::vector<double> due(load.ues, 0);
  std::vector<std::pair<size_t, RlcRxSdu>> messages;
  messages.reserve(16'384);
  std::optional<RlcRxSdu> missing;
  const auto slots = static_cast<uint64_t>(load.seconds * 2000);
  uint64_t next = now_ns();
  for (uint64_t slot = 0; slot < slots && !stop; ++slot) {
    next += 500'000;
    messages.clear();
    const size_t good = load.ues - load.flooding;
    if (load.flooding != 0 && slot % 5 == 4) {
      for (size_t ue = good; ue < load.ues; ++ue) {
        test.ues->end_block(ue);
        for (size_t i = 0; i < load.flood_sdus; ++i) {
          messages.emplace_back(ue, make(*test.ues, ue, load.flood_bytes));
        }
      }
    }
    for (size_t ue = 0; ue < good; ++ue) {
      for (due[ue] += (ue == 0 ? load.ul_per_ms : load.voice_per_ms) / 2; due[ue] >= 1; --due[ue]) {
        messages.emplace_back(ue, make(*test.ues, ue, ue == 0 ? 1400 : 100));
      }
    }
    if (load.run != 0 && slot >= slots / 4 && slot < slots / 2) {
      // The first of the run is kept back, the others come behind it: 472 a slot (2.7).
      if (!missing) {
        missing = make(*test.ues, 0, load.run_bytes);
      }
      const size_t so_far = (slot - slots / 4) * kRunInSlot;
      for (size_t i = so_far; i < std::min(so_far + kRunInSlot, load.run); ++i) {
        messages.emplace_back(0, make(*test.ues, 0, load.run_bytes));
      }
    } else if (missing) {
      messages.insert(messages.begin(), {0, *std::exchange(missing, std::nullopt)});
      for (int i = 0; i < 400; ++i) {
        messages.insert(messages.begin() + 1, {0, make(*test.ues, 0, load.run_bytes)});
      }
      std::reverse(messages.begin() + 1, messages.begin() + 401);
    }
    test.ues->held();
    timespec until{.tv_sec = static_cast<time_t>(next / 1'000'000'000),
                   .tv_nsec = static_cast<long>(next % 1'000'000'000)};
    clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &until, nullptr);
    std::vector<TimedPdcp::Times>& times = test.rig->times.times;
    for (auto& [ue, message] : messages) {
      if (test.rings.ul_sdu.free_slots() == 0) {
        BufferPtr::adopt(message.sdu);
        ++test.ring_full;
        continue;
      }
      times[ue].write(now_ns());
      GSTACK_ASSERT(test.rings.ul_sdu.try_push(message));
      ++test.ul_sent;
    }
    // RLC sends and gets everything in the slot.
    std::array<std::optional<RlcStatus>, kMaxUe> delivered{};
    bool wrote = !messages.empty();
    for (RlcSdu sdu{}; test.rings.dl_sdu.try_pop(sdu);) {
      BufferPtr::adopt(sdu.sdu);
      delivered[static_cast<size_t>(sdu.bearer.ue.index)] = {
          .type = RlcStatus::Type::Delivered, .bearer = sdu.bearer, .value = sdu.pdcp_sn};
    }
    for (const auto& status : delivered) {
      if (status) {
        GSTACK_ASSERT(test.rings.rlc_status.try_push(*status));
        wrote = true;
      }
    }
    if (wrote) {
      test.wake->notify();
    }
  }
  test.slot_done = true;
}

void run_upf(void* context, const std::atomic<bool>& stop) noexcept {
  const rt::RtExemption exempt;
  Test& test = *static_cast<Test*>(context);
  const Load& load = test.load;
  Peer peer;
  hold_all(peer);
  std::vector<Bytes> datagrams;
  for (size_t ue = 0; ue < load.ues; ++ue) {
    datagrams.push_back(dl_g_pdu(teid_of(key(ue)), kQfi, pattern(ue == 0 ? 1400 : 100)));
  }
  std::vector<double> due(load.ues, 0);
  uint64_t next = now_ns();
  Bytes in(4096);
  test.to_upf_ns.reserve(1 << 20);
  while (!stop) {
    next += 250'000;
    for (size_t ue = 0; ue < load.ues; ++ue) {
      for (due[ue] += (ue == 0 ? load.dl_per_ms : load.voice_per_ms) / 4;
           due[ue] >= 1 && !test.slot_done; --due[ue]) {
        peer.send(datagrams[ue]);
      }
    }
    while (now_ns() < next) {
      const ssize_t size = recv(peer.fd(), in.data(), in.size(), MSG_DONTWAIT);
      if (size == 16 + 100) {
        uint64_t made = 0;
        std::memcpy(&made, &in[16], sizeof(made));
        test.to_upf_ns.push_back(static_cast<uint32_t>(now_ns() - made));
      } else if (size < 0) {
        const timespec pause{.tv_sec = 0, .tv_nsec = 20'000};
        nanosleep(&pause, nullptr);
      }
    }
  }
}

double percentile_us(std::vector<uint32_t>& ns, double share) {
  if (ns.empty()) {
    return 0;
  }
  const auto at = static_cast<size_t>(share * static_cast<double>(ns.size() - 1));
  std::nth_element(ns.begin(), ns.begin() + static_cast<std::ptrdiff_t>(at), ns.end());
  return ns[at] / 1000.0;
}

void run_load(benchmark::State& state, const Load& load) {
  enter_network_once();
  for (auto _ : state) {
    auto test = std::make_unique<Test>(load);
    const auto start = [&](const rt::ThreadSpec& spec, rt::Thread::Entry entry) {
      auto thread = rt::Thread::start(spec, entry, test.get());
      if (!thread) {
        std::fprintf(stderr, "%s: %s\n", spec.name.c_str(), thread.error().message.c_str());
        std::abort();
      }
      return std::move(thread).value();
    };
    metrics::Histogram& turns = metrics::histogram("up_turn_us");
    metrics::Counter& dropped = metrics::counter("up_dropped", "n3_queue");
    const uint64_t dropped_before = dropped.value();
    rt::Thread up = start(spec("ran-up", 10, 50), run_up);
    while (!test->up_ready) {
      std::this_thread::yield();
    }
    const auto before = turns.snapshot();
    rt::Thread upf = start(spec("upf", 3, 40), run_upf);
    rt::Thread slot = start(spec("ran-slot", 2, 80), run_slot);
    slot.join();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    upf.request_stop();
    upf.join();
    up.request_stop();
    test->wake->notify();
    up.join();

    std::vector<uint32_t> all;
    size_t read = 0;
    for (size_t ue = 0; ue < load.ues; ++ue) {
      const TimedPdcp::Times& times = test->rig->times.times[ue];
      read += times.n_read;
      if (ue != 0 || load.run == 0) {
        all.insert(all.end(), times.waited_ns.begin(), times.waited_ns.end());
      }
    }
    if (read != test->ul_sent) {
      state.SkipWithError("messages are missing");
    }
    const auto after = turns.snapshot();
    const auto worst = [&state](const char* name, double value) {
      double& counter = state.counters[name].value;
      counter = std::max(counter, value);
    };
    worst("wait_p50", percentile_us(all, 0.5));
    worst("wait_p99", percentile_us(all, 0.99));
    worst("wait_p99_9", percentile_us(all, 0.999));
    worst("wait_max", percentile_us(all, 1));
    worst("voice_to_upf_p99_9", percentile_us(test->to_upf_ns, 0.999));
    worst("voice_to_upf_max", percentile_us(test->to_upf_ns, 1));
    worst("messages", static_cast<double>(all.size()));
    worst("turn_max", static_cast<double>(after.max));
    worst("turns", static_cast<double>(after.count - before.count));
    worst("cpu_percent", test->cpu_share * 100);
    const UlSource::Held& blocks = test->ues->most_held();
    worst("blocks_tb", static_cast<double>(blocks.transport));
    worst("blocks_small", static_cast<double>(blocks.small));
    worst("blocks_large", static_cast<double>(blocks.large));
    worst("ring_full", static_cast<double>(test->ring_full));
    state.counters["dropped"].value += static_cast<double>(dropped.value() - dropped_before);
    // The rights in the rings go before the pools they are from.
    for (RlcSdu sdu{}; test->rings.dl_sdu.try_pop(sdu);) {
      BufferPtr::adopt(sdu.sdu);
    }
  }
}

// 40 MHz: 153.9 Mb/s in DL and 43.4 Mb/s in UL (ran-protocols.md 2.4, 2.13), with 16 calls
void ring_wait(benchmark::State& state) {
  run_load(state, {.ues = 17,
                   .dl_per_ms = 13.7,
                   .ul_per_ms = 3.9,
                   .voice_per_ms = 0.05,
                   .run = 0,
                   .seconds = 8});
}
BENCHMARK(ring_wait)->Iterations(1)->Unit(benchmark::kSecond);

// 17 UEs that are connected and silent
void silence(benchmark::State& state) {
  run_load(state,
           {.ues = 17, .dl_per_ms = 0, .ul_per_ms = 0, .voice_per_ms = 0, .run = 0, .seconds = 4});
}
BENCHMARK(silence)->Iterations(1)->Unit(benchmark::kSecond);

// One UE keeps the first of 22 000 small SDUs back and sends it when the others are there.
void burst(benchmark::State& state) {
  run_load(state, {.ues = 17,
                   .dl_per_ms = 13.7,
                   .ul_per_ms = 0,
                   .voice_per_ms = 0.5,
                   .run = 22'000,
                   .seconds = 0.4});
}
BENCHMARK(burst)->Iterations(8)->Unit(benchmark::kSecond);

// At the peak rate an SDU is missing for 80 ms; argument: bytes of an SDU, not the 100 of the
// calls.
void gap(benchmark::State& state) {
  const auto bytes = static_cast<size_t>(state.range(0));
  run_load(state, {.ues = 17,
                   .dl_per_ms = 13.7,
                   .ul_per_ms = 0,
                   .voice_per_ms = 0.5,
                   .run = 434'000 / bytes,
                   .seconds = 0.4,
                   .run_bytes = bytes});
}
BENCHMARK(gap)->Arg(101)->Arg(1400)->Iterations(4)->Unit(benchmark::kSecond);

// UL slots full of small SDUs (2.7), besides DL at the peak rate and calls. Arguments: UEs, SDUs of
// each in a slot, their bytes. The last one is real traffic at the peak rate.
void flood(benchmark::State& state) {
  run_load(state, {.ues = 17,
                   .dl_per_ms = 13.7,
                   .ul_per_ms = 0,
                   .voice_per_ms = 0.05,
                   .run = 0,
                   .seconds = 4,
                   .flooding = static_cast<size_t>(state.range(0)),
                   .flood_sdus = static_cast<size_t>(state.range(1)),
                   .flood_bytes = static_cast<size_t>(state.range(2))});
}
BENCHMARK(flood)
    ->Args({8, 87, 1})
    ->Args({1, 472, 1})
    ->Args({1, 190, 60})
    ->Iterations(1)
    ->Unit(benchmark::kSecond);

}  // namespace
}  // namespace gstack::ran
