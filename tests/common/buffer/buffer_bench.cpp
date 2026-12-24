// Cost of the data path building blocks. The arguments are CPU numbers of the i7-1355U: 2 is a
// performance core, 10 and 11 are efficiency cores that share an L2 cache.

#include <benchmark/benchmark.h>
#include <pthread.h>
#include <sched.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <memory>
#include <thread>
#include <utility>

#include "common/arch/arch.h"
#include "common/buffer/notifier.h"
#include "common/buffer/pool.h"
#include "common/buffer/spsc_ring.h"
#include "common/types.h"

namespace gstack {
namespace {

bool pin(int64_t cpu) {
  cpu_set_t set;
  CPU_ZERO(&set);
  CPU_SET(static_cast<size_t>(cpu), &set);
  return pthread_setaffinity_np(pthread_self(), sizeof(set), &set) == 0;
}

// Runs the benchmark thread on range(0) and gives the affinity back afterwards.
class Pinned {
 public:
  explicit Pinned(benchmark::State& state) {
    pthread_getaffinity_np(pthread_self(), sizeof(before_), &before_);
    if (!pin(state.range(0))) {
      state.SkipWithError("no such CPU");
    }
  }
  Pinned(const Pinned&) = delete;
  Pinned& operator=(const Pinned&) = delete;
  ~Pinned() { pthread_setaffinity_np(pthread_self(), sizeof(before_), &before_); }

 private:
  cpu_set_t before_{};
};

// Second thread on range(1). The constructor returns when it runs there: a new thread inherits the
// CPU of the benchmark thread, which spins and, with real-time priority, would never let it move.
class Partner {
 public:
  template <class Work>
  Partner(benchmark::State& state, Work work)
      : thread_([this, cpu = state.range(1), work] {
          pin(cpu);
          ready_.store(true, std::memory_order_release);
          work();
        }) {
    while (!ready_.load(std::memory_order_acquire)) {
      std::this_thread::yield();
    }
  }
  void join() { thread_.join(); }

 private:
  std::atomic<bool> ready_{false};
  std::thread thread_;
};

struct Pool {
  Pool(uint32_t block_bytes, uint32_t count)
      : memory(BufferPool::required_bytes(block_bytes, count)),
        pool(std::move(BufferPool::create("bench", block_bytes, count, memory).value())) {
    pool->bind_owner();
  }
  AlignedVector<std::byte> memory;
  std::unique_ptr<BufferPool> pool;
};

void acquire_release(benchmark::State& state) {
  const Pinned pinned(state);
  const Pool pool(2304, 1024);
  for (auto _ : state) {
    BufferPtr ptr = pool.pool->try_acquire();
    benchmark::DoNotOptimize(ptr);
  }
}
BENCHMARK(acquire_release)->Arg(2)->Arg(10);

void share_and_drop(benchmark::State& state) {
  const Pinned pinned(state);
  const Pool pool(2304, 4);
  const BufferPtr ptr = pool.pool->try_acquire();
  for (auto _ : state) {
    BufferPtr second = BufferPtr::adopt(ptr.share());
    benchmark::DoNotOptimize(second);
  }
}
BENCHMARK(share_and_drop)->Arg(2)->Arg(10);

void ring_push_pop_same_thread(benchmark::State& state) {
  const Pinned pinned(state);
  SpscRing<uint64_t, 64> ring;
  uint64_t value = 0;
  for (auto _ : state) {
    benchmark::DoNotOptimize(ring.try_push(value));
    benchmark::DoNotOptimize(ring.try_pop(value));
  }
}
BENCHMARK(ring_push_pop_same_thread)->Arg(2)->Arg(10);

void notify_without_waiter(benchmark::State& state) {
  const Pinned pinned(state);
  Notifier notifier;
  for (auto _ : state) {
    notifier.notify();
  }
}
BENCHMARK(notify_without_waiter)->Arg(2)->Arg(10);

void cpu_pairs(benchmark::internal::Benchmark* bench) {
  bench->ArgNames({"consumer", "producer"});
  bench->Args({2, 10})->Args({10, 2})->Args({10, 11})->UseRealTime();
}

template <size_t Bytes>
struct Item {
  std::array<uint64_t, Bytes / sizeof(uint64_t)> words{};
};

// Time per item with a producer that never waits.
template <size_t Bytes>
void ring_stream(benchmark::State& state) {
  const Pinned pinned(state);
  const auto ring = std::make_unique<SpscRing<Item<Bytes>, 64>>();
  std::atomic<bool> stop{false};
  Partner producer(state, [&] {
    Item<Bytes> item;
    while (!stop.load(std::memory_order_relaxed)) {
      item.words[0] += ring->try_push(item) ? 1U : 0U;
    }
  });
  Item<Bytes> item;
  for (auto _ : state) {
    while (!ring->try_pop(item)) {
    }
    benchmark::DoNotOptimize(item);
  }
  stop = true;
  producer.join();
}
BENCHMARK_TEMPLATE(ring_stream, 8)->Apply(cpu_pairs);
BENCHMARK_TEMPLATE(ring_stream, 64)->Apply(cpu_pairs);
BENCHMARK_TEMPLATE(ring_stream, 1024)->Apply(cpu_pairs);

// One iteration is a round trip through two empty rings: twice the one-way latency.
void ring_round_trip(benchmark::State& state) {
  constexpr uint64_t kStop = ~uint64_t{0};
  const Pinned pinned(state);
  SpscRing<uint64_t, 8> there;
  SpscRing<uint64_t, 8> back;
  Partner partner(state, [&] {
    uint64_t value = 0;
    do {
      while (!there.try_pop(value)) {
        arch::cpu_relax();
      }
      GSTACK_ASSERT(back.try_push(value));
    } while (value != kStop);
  });
  uint64_t value = 0;
  for (auto _ : state) {
    GSTACK_ASSERT(there.try_push(1));
    while (!back.try_pop(value)) {
      arch::cpu_relax();
    }
  }
  GSTACK_ASSERT(there.try_push(kStop));
  partner.join();
}
BENCHMARK(ring_round_trip)->Apply(cpu_pairs);

// Blocks travel to another thread, which drops them: exchange, compare-exchange and header misses.
void acquire_and_drop_elsewhere(benchmark::State& state) {
  const Pinned pinned(state);
  const Pool pool(2304, 256);
  SpscRing<BufferRef, 128> ring;
  std::atomic<bool> stop{false};
  Partner returner(state, [&] {
    BufferRef ref{};
    while (true) {
      const bool last = stop.load(std::memory_order_acquire);
      if (ring.try_pop(ref)) {
        BufferPtr::adopt(ref).reset();
      } else if (last) {
        return;
      }
    }
  });
  for (auto _ : state) {
    BufferPtr ptr = pool.pool->try_acquire();
    while (!ptr) {
      ptr = pool.pool->try_acquire();
    }
    const BufferRef ref = ptr.release();
    while (!ring.try_push(ref)) {
    }
  }
  stop.store(true, std::memory_order_release);
  returner.join();
}
BENCHMARK(acquire_and_drop_elsewhere)->Apply(cpu_pairs);

// Round trip between two threads that wait on Notifiers; spin_us = 0 always sleeps in the futex.
template <uint32_t SpinUs>
void notifier_round_trip(benchmark::State& state) {
  constexpr uint64_t kStop = ~uint64_t{0};
  const Pinned pinned(state);
  Notifier wake_there(SpinUs);
  Notifier wake_back(SpinUs);
  SpscRing<uint64_t, 8> there;
  SpscRing<uint64_t, 8> back;
  const auto receive = [](Notifier& notifier, SpscRing<uint64_t, 8>& ring) {
    uint64_t value = 0;
    while (true) {
      const uint32_t seen = notifier.prepare();
      if (ring.try_pop(value)) {
        return value;
      }
      notifier.wait(seen);
    }
  };
  Partner partner(state, [&] {
    uint64_t value = 0;
    do {
      value = receive(wake_there, there);
      GSTACK_ASSERT(back.try_push(value));
      wake_back.notify();
    } while (value != kStop);
  });
  for (auto _ : state) {
    GSTACK_ASSERT(there.try_push(1));
    wake_there.notify();
    receive(wake_back, back);
  }
  GSTACK_ASSERT(there.try_push(kStop));
  wake_there.notify();
  partner.join();
}
BENCHMARK_TEMPLATE(notifier_round_trip, 5)->Apply(cpu_pairs);
BENCHMARK_TEMPLATE(notifier_round_trip, 0)->Apply(cpu_pairs);

// How late wait_until() returns after a deadline that passes without a notification.
void notifier_deadline(benchmark::State& state) {
  const auto now_ns = [] {
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    return int64_t{now.tv_sec} * 1'000'000'000 + now.tv_nsec;
  };
  const Pinned pinned(state);
  Notifier notifier(0);
  for (auto _ : state) {
    const int64_t deadline = now_ns() + 200'000;
    benchmark::DoNotOptimize(notifier.wait_until(notifier.prepare(), deadline));
    state.SetIterationTime(static_cast<double>(now_ns() - deadline) * 1e-9);
  }
}
BENCHMARK(notifier_deadline)->Arg(2)->Arg(10)->UseManualTime();

}  // namespace
}  // namespace gstack
