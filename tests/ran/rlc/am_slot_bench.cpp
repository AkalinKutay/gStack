// What the AM entity can cost ran-slot in one slot (ran-protocols.md 11: 300 us in the worst case).
// Every benchmark is one step with the largest work that data, window and transport block allow;
// max_us is its longest run. "cold": the caches hold other data before each run, as they do when
// ran-up has written the blocks and other threads have run in between.

#include <benchmark/benchmark.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "common/buffer/pool.h"
#include "common/types.h"
#include "ran/rlc/rlc_factory.h"
#include "tests/bench/iterations.h"

namespace {

using namespace gstack;
using namespace gstack::ran;

constexpr uint32_t kWindow = 8192;
constexpr size_t kBlockBytes = 14'081;  // largest transport block (ran-protocols.md 9.1)
constexpr BearerId kBearer{{UeIndex{0}, 0}, 4, 0};

RlcConfig config() {
  return {.mode = RlcConfig::Mode::Am,
          .sn_bits = 18,
          .t_poll_retransmit_ms = 45,
          .poll_pdu = 64,
          .poll_byte = 500'000,
          .max_retx_threshold = 32,
          .t_reassembly_ms = 35,
          .t_status_prohibit_ms = 0,
          .discard_ms = kInf16};
}

class Pool {
 public:
  Pool(uint32_t block_bytes, uint32_t count)
      : memory_(BufferPool::required_bytes(block_bytes, count)),
        pool_(std::move(BufferPool::create("bench", block_bytes, count, memory_).value())) {
    pool_->bind_owner();
  }
  BufferPool& operator*() { return *pool_; }
  BufferPool* operator->() { return pool_.get(); }

 private:
  AlignedVector<std::byte> memory_;
  std::unique_ptr<BufferPool> pool_;
};

struct Sink final : IRlcSink {
  bool on_sdu(const RlcRxSdu& sdu) noexcept override {
    BufferPtr::adopt(sdu.sdu);
    return true;
  }
  bool on_status(const RlcStatus& status) noexcept override {
    uint32_t value = status.value;
    benchmark::DoNotOptimize(value);
    return true;
  }
  void on_max_retx(const BearerId&) noexcept override {}
};

// The time of the thread: a benchmark that is not SCHED_FIFO gets interrupted for milliseconds.
double now_s() {
  timespec time{};
  clock_gettime(CLOCK_THREAD_CPUTIME_ID, &time);
  return static_cast<double>(time.tv_sec) + static_cast<double>(time.tv_nsec) * 1e-9;
}

class Timing {
 public:
  explicit Timing(benchmark::State& state) : state_(state) {}
  ~Timing() { state_.counters["max_us"] = max_ * 1e6; }
  template <class Step>
  void run(Step&& step) {
    const double start = now_s();
    step();
    const double seconds = now_s() - start;
    state_.SetIterationTime(seconds);
    max_ = std::max(max_, seconds);
  }

 private:
  benchmark::State& state_;
  double max_ = 0;
};

class Bench {
 public:
  explicit Bench(uint32_t entities = 1)
      : factory_({.entities = entities,
                  .am_window = kWindow,
                  .dl_sdus = 16384,
                  .assembly_blocks = 256,
                  .assembly_large_blocks = 8},
                 *small_, *large_) {
    for (uint32_t i = 0; i < entities; ++i) {
      rlc.push_back(factory_.open(kBearer, config(), sink_));
    }
  }

  void push(IRlcEntity& entity, uint32_t n, uint32_t bytes) {
    for (uint32_t i = 0; i < n; ++i) {
      BufferPtr block = data_->try_acquire();
      GSTACK_ASSERT(block);
      block.set_window(128, bytes);
      entity.push_sdu(
          {.bearer = kBearer, .sdu = block.release(), .pdcp_sn = pdcp_sn_++, .arrival_us = 0});
    }
  }
  // Fills transport blocks until nothing is left.
  void send_all(IRlcEntity& entity) {
    while (send_block(entity) != 0) {
    }
  }
  size_t send_block(IRlcEntity& entity) {
    size_t used = 0;
    while (used + 2 < kBlockBytes) {  // MAC subheader
      const size_t size =
          entity.pull_pdu(std::span(out_).subspan(used + 2, kBlockBytes - used - 2), slot);
      if (size == 0) {
        break;
      }
      used += size + 2;
    }
    return used;
  }
  // Rights are dropped in portions, in one slot each.
  void settle() {
    for (int i = 0; i < 80; ++i) {
      slot = slot + 1;
      rlc[0]->tick(slot);
    }
  }
  static BufferPtr copy(Pool& pool, const std::vector<uint8_t>& bytes) {
    BufferPtr block = pool->try_acquire();
    std::copy(bytes.begin(), bytes.end(), block.bytes().begin());
    block.set_window(0, static_cast<uint32_t>(bytes.size()));
    return block;
  }
  void receive(IRlcEntity& entity, const std::vector<uint8_t>& pdu) {
    const BufferPtr block = copy(ul_, pdu);
    entity.on_pdu(BufferView(block, 0, static_cast<uint32_t>(pdu.size())), slot);
  }
  void cool() {
    for (size_t i = 0; i < noise_.size(); i += 8) {
      noise_[i] += i;
    }
    benchmark::ClobberMemory();
  }

  SlotPoint slot = slot_point(0);

 private:
  Pool data_{2304, 16384}, small_{2304, 256}, large_{9344, 8};
  Sink sink_;
  RlcFactory factory_;
  std::vector<uint8_t> out_ = std::vector<uint8_t>(kBlockBytes);
  std::vector<uint64_t> noise_ = std::vector<uint64_t>(24U << 17);  // 24 MB
  uint32_t pdcp_sn_ = 0;

 public:
  Pool ul_{16384, 8};
  std::vector<IRlcEntity*> rlc;
};

std::vector<uint8_t> status(uint32_t ack_sn, const std::vector<rlc::Nack>& nacks) {
  std::vector<uint8_t> pdu(16384);
  rlc::StatusWriter writer(pdu, 18);
  for (const rlc::Nack& nack : nacks) {
    GSTACK_ASSERT(writer.add(nack));
  }
  pdu.resize(writer.finish(ack_sn & 0x3FFFF));
  return pdu;
}
rlc::Nack lost(uint32_t sn, uint16_t n) {
  return {.sn = sn & 0x3FFFF, .range = n, .partial = false, .so_start = 0, .so_end = 0};
}

void transport_block(benchmark::State& state, bool cold) {
  Bench bench;
  IRlcEntity& rlc = *bench.rlc[0];
  const auto sdu_bytes = static_cast<uint32_t>(state.range(0));
  const auto n = static_cast<uint32_t>(2 * kBlockBytes / sdu_bytes + 2);
  uint32_t sent = 0;
  Timing timing(state);
  for ([[maybe_unused]] auto _ : state) {
    bench.push(rlc, n, sdu_bytes);
    sent += n;
    if (cold) {
      bench.cool();
    }
    timing.run([&] { benchmark::DoNotOptimize(bench.send_block(rlc)); });
    bench.send_all(rlc);
    bench.receive(rlc, status(sent, {}));
    bench.settle();
  }
}
void BM_TransportBlock(benchmark::State& state) { transport_block(state, false); }
void BM_TransportBlockCold(benchmark::State& state) { transport_block(state, true); }
BENCHMARK(BM_TransportBlock)->Arg(1400)->Arg(60)->UseManualTime()->Unit(benchmark::kMicrosecond);
BENCHMARK(BM_TransportBlockCold)
    ->Arg(1400)
    ->Arg(60)
    ->UseManualTime()
    ->Iterations(100)
    ->Unit(benchmark::kMicrosecond);

// One STATUS PDU about a full window. 0: all SDUs have arrived, 1: none, 2: every other one,
// 3: every SDU lost its middle, as many as a transport block can report.
void BM_StatusPduForFullWindow(benchmark::State& state) {
  Bench bench;
  IRlcEntity& rlc = *bench.rlc[0];
  uint32_t base = 0;
  Timing timing(state);
  for ([[maybe_unused]] auto _ : state) {
    bench.push(rlc, kWindow, 60);
    bench.send_all(rlc);
    std::vector<rlc::Nack> nacks;
    for (uint32_t i = 0; i < kWindow;) {
      if (state.range(0) == 1) {
        const uint32_t n = std::min(255U, kWindow - i);
        nacks.push_back(lost(base + i, static_cast<uint16_t>(n)));
        i += n;
      } else if (state.range(0) == 2) {
        nacks.push_back(lost(base + i, 1));
        i += 2;
      } else if (state.range(0) == 3 && nacks.size() * 7 + 10 < kBlockBytes) {
        nacks.push_back({.sn = (base + i) & 0x3FFFF,
                         .range = 1,
                         .partial = true,
                         .so_start = 20,
                         .so_end = 39});
        ++i;
      } else {
        break;
      }
    }
    const std::vector<uint8_t> pdu = status(base + kWindow, nacks);
    const BufferPtr block = Bench::copy(bench.ul_, pdu);
    const BufferView view(block, 0, static_cast<uint32_t>(pdu.size()));
    bench.slot = bench.slot + 1;
    bench.cool();
    timing.run([&] { rlc.on_pdu(view, bench.slot); });
    bench.send_all(rlc);
    bench.slot = bench.slot + 1;
    bench.receive(rlc, status(base + kWindow, {}));
    base += kWindow;
    bench.settle();
  }
}
BENCHMARK(BM_StatusPduForFullWindow)
    ->DenseRange(0, 3)
    ->UseManualTime()
    ->Iterations(100)
    ->Unit(benchmark::kMicrosecond);

// The most STATUS PDUs that count in a slot, on all bearers of a UE, about all SDUs that pkt_up can
// hold. Arguments: bearers; 0: nothing has arrived, 1: all but the first SDU of each bearer.
void BM_StatusPdusOfAUe(benchmark::State& state) {
  const auto bearers = static_cast<uint32_t>(state.range(0));
  const uint32_t each = 16384 / bearers;
  Bench bench(bearers);
  uint32_t base = 0;
  Timing timing(state);
  for ([[maybe_unused]] auto _ : state) {
    for (IRlcEntity* rlc : bench.rlc) {
      bench.push(*rlc, each, 60);
      bench.send_all(*rlc);
    }
    std::vector<rlc::Nack> nacks;
    for (uint32_t i = 0; i < (state.range(1) == 0 ? each : 1); i += 255) {
      nacks.push_back(lost(
          base + i, static_cast<uint16_t>(state.range(1) == 0 ? std::min(255U, each - i) : 1)));
    }
    const std::vector<uint8_t> pdu = status(base + each, nacks);
    const BufferPtr block = Bench::copy(bench.ul_, pdu);
    const BufferView view(block, 0, static_cast<uint32_t>(pdu.size()));
    bench.slot = bench.slot + 1;
    bench.cool();
    timing.run([&] {
      for (uint32_t i = 0; i < rlc::AmEntity::kMaxStatusPdusPerSlot; ++i) {
        for (IRlcEntity* rlc : bench.rlc) {
          rlc->on_pdu(view, bench.slot);
        }
      }
    });
    bench.slot = bench.slot + 1;
    for (IRlcEntity* rlc : bench.rlc) {
      bench.send_all(*rlc);
      bench.receive(*rlc, status(base + each, {}));
    }
    base += each;
    bench.settle();
  }
}
BENCHMARK(BM_StatusPdusOfAUe)
    ->ArgsProduct({{2, 16}, {0, 1}})
    ->UseManualTime()
    ->Iterations(60)
    ->Unit(benchmark::kMicrosecond);

// The slot behind it: a transport block of retransmissions.
void BM_RetransmissionBlockCold(benchmark::State& state) {
  Bench bench;
  IRlcEntity& rlc = *bench.rlc[0];
  uint32_t base = 0;
  Timing timing(state);
  for ([[maybe_unused]] auto _ : state) {
    bench.push(rlc, kWindow, static_cast<uint32_t>(state.range(0)));
    bench.send_all(rlc);
    std::vector<rlc::Nack> nacks;
    for (uint32_t i = 1; i < kWindow; i += 2) {
      nacks.push_back(lost(base + i, 1));
    }
    bench.slot = bench.slot + 1;
    bench.receive(rlc, status(base + kWindow, nacks));
    bench.cool();
    timing.run([&] { benchmark::DoNotOptimize(bench.send_block(rlc)); });
    bench.send_all(rlc);
    bench.slot = bench.slot + 1;
    bench.receive(rlc, status(base + kWindow, {}));
    base += kWindow;
    bench.settle();
  }
}
BENCHMARK(BM_RetransmissionBlockCold)
    ->Arg(1400)
    ->Arg(60)
    ->UseManualTime()
    ->Iterations(100)
    ->Unit(benchmark::kMicrosecond);

// As many rights as one slot drops.
void BM_TickThatDropsRights(benchmark::State& state) {
  Bench bench;
  IRlcEntity& rlc = *bench.rlc[0];
  uint32_t sent = 0;
  Timing timing(state);
  for ([[maybe_unused]] auto _ : state) {
    bench.push(rlc, 256, 60);
    sent += 256;
    bench.send_all(rlc);
    bench.slot = bench.slot + 1;
    bench.receive(rlc, status(sent, {}));
    bench.cool();
    timing.run([&] { rlc.tick(bench.slot); });
  }
}
BENCHMARK(BM_TickThatDropsRights)->UseManualTime()->Iterations(200)->Unit(benchmark::kMicrosecond);

// All bearers of a UE at once, each with its share of the 16384 blocks of pkt_up.
void BM_ReestablishUe(benchmark::State& state) {
  constexpr uint32_t kBearers = kMaxLc, kEach = 16384 / kBearers;
  Bench bench(kBearers);
  uint16_t epoch = 0;
  Timing timing(state);
  for ([[maybe_unused]] auto _ : state) {
    for (IRlcEntity* rlc : bench.rlc) {
      bench.push(*rlc, kEach, 60);
      bench.send_all(*rlc);
    }
    ++epoch;
    bench.cool();
    timing.run([&] {
      for (IRlcEntity* rlc : bench.rlc) {
        rlc->reestablish(epoch);
      }
    });
    bench.settle();
  }
}
BENCHMARK(BM_ReestablishUe)->UseManualTime()->Iterations(50)->Unit(benchmark::kMicrosecond);

// Every bearer that the gNB can have, with nothing to do.
void BM_IdleTicks(benchmark::State& state) {
  Bench bench(static_cast<uint32_t>(state.range(0)));
  Timing timing(state);
  for ([[maybe_unused]] auto _ : state) {
    bench.cool();
    bench.slot = bench.slot + 1;
    timing.run([&] {
      for (IRlcEntity* rlc : bench.rlc) {
        rlc->tick(bench.slot);
        benchmark::DoNotOptimize(rlc->pending_bytes(bench.slot));
      }
    });
  }
}
BENCHMARK(BM_IdleTicks)
    ->Arg(4 * kMaxUe)
    ->Arg(kMaxUe* kMaxLc)
    ->UseManualTime()
    ->Iterations(100)
    ->Unit(benchmark::kMicrosecond);

// All bearers of a UE owe a STATUS PDU, and what is missing has changed on each: the slot from the
// tick to the end of the transport block. Arguments: bearers; of the SDUs up to 131071 every n-th
// one has arrived, 0: only the last one, 1: all but the first 1000.
void BM_ReportsOfAUe(benchmark::State& state) {
  Bench bench(static_cast<uint32_t>(state.range(0)));
  const auto step = static_cast<uint32_t>(state.range(1));
  constexpr uint32_t kLast = 131'071;
  const auto receive = [&](IRlcEntity& rlc, uint32_t sn, bool poll) {
    bench.receive(rlc, {static_cast<uint8_t>((poll ? 0xC0 : 0x80) | sn >> 16),
                        static_cast<uint8_t>(sn >> 8), static_cast<uint8_t>(sn), 1});
  };
  for (IRlcEntity* rlc : bench.rlc) {
    for (uint32_t sn = step == 1 ? 1000 : step - 1; step != 0 && sn < kLast; sn += step) {
      receive(*rlc, sn, false);
    }
    receive(*rlc, kLast, false);
  }
  const auto tick = [&] {
    bench.slot = bench.slot + 1;
    for (IRlcEntity* rlc : bench.rlc) {
      rlc->tick(bench.slot);
    }
  };
  for (int i = 0; i < 141; ++i) {  // t-Reassembly, twice
    tick();
  }
  std::vector<uint8_t> out(kBlockBytes);
  uint32_t sn = step == 1 ? 999 : kLast - 1;  // one that is missing
  uint64_t bytes = 0;
  Timing timing(state);
  for ([[maybe_unused]] auto _ : state) {
    for (IRlcEntity* rlc : bench.rlc) {
      receive(*rlc, sn, false);
      receive(*rlc, kLast, true);
    }
    sn -= std::max(step, 1U);
    bench.cool();
    timing.run([&] {
      tick();
      for (IRlcEntity* rlc : bench.rlc) {
        benchmark::DoNotOptimize(rlc->pending_bytes(bench.slot));
      }
      size_t used = 0;
      for (IRlcEntity* rlc : bench.rlc) {
        while (used + 2 < kBlockBytes) {
          const size_t size = rlc->pull_pdu(std::span(out).subspan(used + 2), bench.slot);
          if (size == 0) {
            break;
          }
          used += size + 2;
        }
      }
      bytes += used;
    });
  }
  state.counters["bytes"] =
      static_cast<double>(bytes) / static_cast<double>(bench::iterations(state));
}
BENCHMARK(BM_ReportsOfAUe)
    ->ArgsProduct({{1, 16, kMaxLc}, {0, 1, 2, 256}})
    ->UseManualTime()
    ->Iterations(200)
    ->Unit(benchmark::kMicrosecond);

// A transport block of whole SDUs, or of segments with one byte each from a peer that means harm:
// every SDU gets a hole in the middle of its ranges.
void BM_ReceivedBlock(benchmark::State& state) {
  Bench bench;
  IRlcEntity& rlc = *bench.rlc[0];
  uint32_t sn = 0, so = 0;
  Timing timing(state);
  for ([[maybe_unused]] auto _ : state) {
    const BufferPtr block = bench.ul_->try_acquire();
    std::vector<std::pair<uint32_t, uint32_t>> pdus;
    uint8_t* const base = block.bytes().data();
    for (uint32_t at = 0;;) {
      const bool whole = state.range(0) != 0;
      const uint32_t size = whole ? 3 + static_cast<uint32_t>(state.range(0)) : 6;
      if (at + 2 + size > kBlockBytes) {
        break;
      }
      const uint32_t number = whole ? sn : so % 64;
      base[at] = static_cast<uint8_t>((whole ? 0x80 : 0xB0) | number >> 16);
      base[at + 1] = static_cast<uint8_t>(number >> 8);
      base[at + 2] = static_cast<uint8_t>(number);
      if (!whole) {
        const uint32_t offset = 2 + 2 * (so / 64 % 1000);
        base[at + 3] = static_cast<uint8_t>(offset >> 8);
        base[at + 4] = static_cast<uint8_t>(offset);
      }
      pdus.emplace_back(at, size);
      at += 2 + size;
      sn = (sn + 1) & 0x3FFFF;
      ++so;
    }
    bench.slot = bench.slot + 1;
    timing.run([&] {
      for (const auto& [at, size] : pdus) {
        rlc.on_pdu(BufferView(block, at, size), bench.slot);
      }
    });
    state.counters["pdus"] = static_cast<double>(pdus.size());
  }
}
BENCHMARK(BM_ReceivedBlock)
    ->Arg(1400)
    ->Arg(60)
    ->Arg(0)
    ->UseManualTime()
    ->Iterations(2000)
    ->Unit(benchmark::kMicrosecond);

}  // namespace
