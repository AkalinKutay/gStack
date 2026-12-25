// What the UM entity can cost ran-slot in one slot (ran-protocols.md 11: 300 us in the worst case).
// Every benchmark is one step with the largest work that data, window and transport block allow;
// max_us is its longest run. The caches hold other data before each run, as they do when ran-up has
// written the blocks and other threads have run in between.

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

namespace {

using namespace gstack;
using namespace gstack::ran;

constexpr size_t kBlockBytes = 14'081;  // largest transport block (ran-protocols.md 9.1)
constexpr uint32_t kMaxSubPdus = 472;   // of one transport block (ran-protocols.md 2.7)
constexpr BearerId kBearer{{UeIndex{0}, 0}, 4, 0};

RlcConfig config(uint8_t sn_bits) {
  return {.mode = RlcConfig::Mode::Um,
          .sn_bits = sn_bits,
          .t_poll_retransmit_ms = 0,
          .poll_pdu = 0,
          .poll_byte = 0,
          .max_retx_threshold = 0,
          .t_reassembly_ms = 35,
          .t_status_prohibit_ms = 0,
          .discard_ms = 100};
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
  Bench(uint8_t sn_bits, uint32_t entities)
      : factory_({.entities = 1,
                  .um_entities = entities,
                  .am_window = 64,
                  .dl_sdus = 4096,
                  .assembly_blocks = 256,
                  .assembly_large_blocks = 256},
                 *small_, *large_) {
    for (uint32_t i = 0; i < entities; ++i) {
      rlc.push_back(factory_.open(kBearer, config(sn_bits), sink_));
    }
  }

  void push(uint32_t n, uint32_t bytes) {
    for (uint32_t i = 0; i < n; ++i) {
      BufferPtr block = data_->try_acquire();
      GSTACK_ASSERT(block);
      block.set_window(128, bytes);
      rlc[0]->push_sdu(
          {.bearer = kBearer, .sdu = block.release(), .pdcp_sn = pdcp_sn_++, .arrival_us = 0});
    }
  }
  size_t send_block() {
    size_t used = 0;
    while (used + 2 < kBlockBytes) {  // MAC subheader
      const size_t size =
          rlc[0]->pull_pdu(std::span(out_).subspan(used + 2, kBlockBytes - used - 2), slot);
      if (size == 0) {
        break;
      }
      used += size + 2;
    }
    return used;
  }
  void tick(int slots = 1) {
    for (int i = 0; i < slots; ++i) {
      slot = slot + 1;
      rlc[0]->tick(slot);
    }
  }
  void cool() {
    for (size_t i = 0; i < noise_.size(); i += 8) {
      noise_[i] += i;
    }
    benchmark::ClobberMemory();
  }

  SlotPoint slot = slot_point(0);

 private:
  Pool data_{2304, 4096}, small_{2304, 256}, large_{9344, 256};
  Sink sink_;
  RlcFactory factory_;
  std::vector<uint8_t> out_ = std::vector<uint8_t>(kBlockBytes);
  std::vector<uint64_t> noise_ = std::vector<uint64_t>(24U << 17);  // 24 MB
  uint32_t pdcp_sn_ = 0;

 public:
  Pool ul{16384, 8};
  std::vector<IRlcEntity*> rlc;
};

// A DL transport block. Argument: bytes of an SDU
void BM_TransportBlock(benchmark::State& state) {
  Bench bench(12, 1);
  const auto sdu_bytes = static_cast<uint32_t>(state.range(0));
  Timing timing(state);
  for ([[maybe_unused]] auto _ : state) {
    bench.push(static_cast<uint32_t>(kBlockBytes / sdu_bytes) + 2, sdu_bytes);
    bench.cool();
    timing.run([&] { benchmark::DoNotOptimize(bench.send_block()); });
    while (bench.send_block() != 0) {
    }
    bench.tick(3);
  }
}
BENCHMARK(BM_TransportBlock)
    ->Arg(1400)
    ->Arg(60)
    ->UseManualTime()
    ->Iterations(100)
    ->Unit(benchmark::kMicrosecond);

// ran-up has filled RLC up to the 77 kB of ran-protocols.md 4.2 with SDUs of 40 bytes, and MAC has
// not served the bearer for longer than the discardTimer.
void BM_DiscardOfAll(benchmark::State& state) {
  constexpr uint32_t kSdus = 77'000 / 40;
  Bench bench(6, 1);
  Timing timing(state);
  for ([[maybe_unused]] auto _ : state) {
    bench.push(kSdus, 40);
    bench.cool();
    uint32_t n = 0;
    timing.run([&] { n = bench.rlc[0]->discard_expired(1'000'000); });
    GSTACK_ASSERT(n == kSdus);
    bench.tick(10);
  }
}
BENCHMARK(BM_DiscardOfAll)->UseManualTime()->Iterations(100)->Unit(benchmark::kMicrosecond);

// Every UM bearer that the gNB can have, with nothing to do.
void BM_IdleTicks(benchmark::State& state) {
  Bench bench(12, static_cast<uint32_t>(kMaxUe * kMaxDrb));
  Timing timing(state);
  for ([[maybe_unused]] auto _ : state) {
    bench.cool();
    bench.slot = bench.slot + 1;
    timing.run([&] {
      for (IRlcEntity* rlc : bench.rlc) {
        rlc->tick(bench.slot);
        benchmark::DoNotOptimize(rlc->discard_expired(0));
        benchmark::DoNotOptimize(rlc->pending_bytes(bench.slot));
      }
    });
  }
}
BENCHMARK(BM_IdleTicks)->UseManualTime()->Iterations(100)->Unit(benchmark::kMicrosecond);

// A UL transport block with as many subPDUs as MAC reads. Argument, what they are:
//   0: whole SDUs
//   1: segments of 64 SDUs, each with a hole in the middle of the ranges
//   2: segments of one more SDU each: one of the 64 before it goes
//   3: segments that are 1000 SNs ahead each: the window moves over all of them
//   4: segments that need a large block, 64 SDUs, first all in small ones
void BM_ReceivedBlock(benchmark::State& state) {
  Bench bench(12, 1);
  IRlcEntity& rlc = *bench.rlc[0];
  uint32_t sn = 0, n = 0;
  Timing timing(state);
  for ([[maybe_unused]] auto _ : state) {
    const BufferPtr block = bench.ul->try_acquire();
    uint8_t* const base = block.bytes().data();
    std::vector<std::pair<uint32_t, uint32_t>> pdus;
    const uint32_t size = kBlockBytes / kMaxSubPdus - 2;
    for (uint32_t i = 0; i < kMaxSubPdus; ++i, ++n) {
      const uint32_t at = i * (size + 2) + 2;
      uint32_t so = 0;
      switch (state.range(0)) {
        case 0:
          break;
        case 1:
          sn = i % 64;
          so = 1 + 40 * (i / 64) + (n / 64 % 2 == 0 ? 0 : 1);
          break;
        case 2:
          sn = n % 4096;
          so = 1;
          break;
        case 3:
          sn = n * 1000 % 4096;
          so = 1;
          break;
        default:
          sn = i % 64 + (n / kMaxSubPdus % 2) * 2048;
          so = i < 64 ? 1 : 2300 + 40 * (i / 64);
          break;
      }
      base[at] = 0;
      if (state.range(0) != 0) {
        base[at] = static_cast<uint8_t>(0xC0 | sn >> 8);
        base[at + 1] = static_cast<uint8_t>(sn);
        base[at + 2] = static_cast<uint8_t>(so >> 8);
        base[at + 3] = static_cast<uint8_t>(so);
      }
      pdus.emplace_back(at, size);
    }
    bench.slot = bench.slot + 1;
    bench.cool();
    timing.run([&] {
      for (const auto& [at, bytes] : pdus) {
        rlc.on_pdu(BufferView(block, at, bytes), bench.slot);
      }
    });
  }
}
BENCHMARK(BM_ReceivedBlock)
    ->DenseRange(0, 4)
    ->UseManualTime()
    ->Iterations(200)
    ->Unit(benchmark::kMicrosecond);

// t-Reassembly runs out for 64 SDUs in parts.
void BM_ReassemblyExpiry(benchmark::State& state) {
  Bench bench(12, 1);
  IRlcEntity& rlc = *bench.rlc[0];
  uint32_t sn = 0;
  Timing timing(state);
  for ([[maybe_unused]] auto _ : state) {
    const BufferPtr block = bench.ul->try_acquire();
    for (uint32_t i = 0; i < 64; ++i, ++sn) {
      uint8_t* const pdu = block.bytes().data();
      pdu[0] = static_cast<uint8_t>(0xC0 | (sn % 4096) >> 8);
      pdu[1] = static_cast<uint8_t>(sn);
      pdu[2] = 0;
      pdu[3] = 1;
      rlc.on_pdu(BufferView(block, 0, 20), bench.slot);
    }
    // Twice: it was started by the first segment, for the SDU of it only.
    bench.tick(139);
    bench.slot = bench.slot + 1;
    bench.cool();
    timing.run([&] { rlc.tick(bench.slot); });
  }
}
BENCHMARK(BM_ReassemblyExpiry)->UseManualTime()->Iterations(100)->Unit(benchmark::kMicrosecond);

}  // namespace
