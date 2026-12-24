// Cost of FdNotifier. The arguments are CPU numbers of the i7-1355U: 2 is a performance core, 10 an
// efficiency core. The futex counterpart is notifier_round_trip<0> in buffer_bench.cpp.

#include <benchmark/benchmark.h>
#include <pthread.h>
#include <sched.h>
#include <sys/epoll.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <thread>
#include <utility>

#include "common/buffer/fd_notifier.h"
#include "common/buffer/spsc_ring.h"
#include "common/types.h"

namespace gstack {
namespace {

bool run_on(int64_t cpu) {
  cpu_set_t set;
  CPU_ZERO(&set);
  CPU_SET(static_cast<size_t>(cpu), &set);
  return pthread_setaffinity_np(pthread_self(), sizeof(set), &set) == 0;
}

// A notifier in an epoll set of its own.
struct Waiter {
  Waiter() : notifier(std::move(FdNotifier::create().value())), epoll(epoll_create1(0)) {
    epoll_event event{};
    event.events = EPOLLIN;
    GSTACK_ASSERT(epoll_ctl(epoll, EPOLL_CTL_ADD, notifier->fd(), &event) == 0);
  }
  Waiter(const Waiter&) = delete;
  Waiter& operator=(const Waiter&) = delete;
  ~Waiter() { close(epoll); }

  void sleep(uint32_t seen) const {
    epoll_event event{};
    const bool wait = notifier->arm(seen);
    epoll_wait(epoll, &event, 1, wait ? -1 : 0);
    notifier->disarm();
  }

  std::unique_ptr<FdNotifier> notifier;
  int epoll;
};

template <class Work>
void on_cpu(benchmark::State& state, Work work) {
  cpu_set_t before;
  pthread_getaffinity_np(pthread_self(), sizeof(before), &before);
  if (run_on(state.range(0))) {
    work();
  } else {
    state.SkipWithError("no such CPU");
  }
  pthread_setaffinity_np(pthread_self(), sizeof(before), &before);
}

void fd_notify_without_consumer(benchmark::State& state) {
  on_cpu(state, [&] {
    const Waiter waiter;
    for (auto _ : state) {
      waiter.notifier->notify();
    }
  });
}
BENCHMARK(fd_notify_without_consumer)->Arg(2)->Arg(10);

// The consumer is armed but already awake: the system call without waking a thread.
void fd_notify_armed_consumer(benchmark::State& state) {
  on_cpu(state, [&] {
    const Waiter waiter;
    static_cast<void>(waiter.notifier->arm(waiter.notifier->prepare()));
    for (auto _ : state) {
      waiter.notifier->notify();
    }
    waiter.notifier->disarm();
  });
}
BENCHMARK(fd_notify_armed_consumer)->Arg(2)->Arg(10);

// The consumer sleeps in epoll_wait on another CPU: what the wake-up costs the notifying thread.
void fd_notify_sleeping_consumer(benchmark::State& state) {
  on_cpu(state, [&] {
    using Clock = std::chrono::steady_clock;
    constexpr auto kFallAsleep = std::chrono::microseconds(50);
    const Waiter waiter;
    std::atomic<uint64_t> turns{0};
    std::atomic<bool> stop{false};
    std::thread consumer([&] {
      run_on(state.range(1));
      while (!stop.load(std::memory_order_relaxed)) {
        const uint32_t seen = waiter.notifier->prepare();
        turns.fetch_add(1, std::memory_order_release);
        waiter.sleep(seen);
      }
    });
    uint64_t turn = 0;
    for (auto _ : state) {
      while (turns.load(std::memory_order_acquire) == turn) {
        std::this_thread::yield();
      }
      turn = turns.load(std::memory_order_acquire);
      const Clock::time_point asleep = Clock::now() + kFallAsleep;
      while (Clock::now() < asleep) {
      }
      const Clock::time_point start = Clock::now();
      waiter.notifier->notify();
      state.SetIterationTime(std::chrono::duration<double>(Clock::now() - start).count());
    }
    stop.store(true, std::memory_order_relaxed);
    waiter.notifier->notify();
    consumer.join();
  });
}
BENCHMARK(fd_notify_sleeping_consumer)->Args({2, 10})->Args({10, 2})->UseManualTime();

// What the consumer pays per turn if there is news: arm, epoll_wait without sleeping, disarm.
void fd_consumer_turn(benchmark::State& state) {
  on_cpu(state, [&] {
    const Waiter waiter;
    for (auto _ : state) {
      const uint32_t seen = waiter.notifier->prepare();
      waiter.notifier->notify();
      waiter.sleep(seen);
    }
  });
}
BENCHMARK(fd_consumer_turn)->Arg(2)->Arg(10);

// One iteration is a round trip between two threads that sleep in epoll_wait: two wake-ups.
void fd_notifier_round_trip(benchmark::State& state) {
  on_cpu(state, [&] {
    constexpr uint64_t kStop = ~uint64_t{0};
    const Waiter there;
    const Waiter back;
    const auto rings = std::make_unique<std::pair<SpscRing<uint64_t, 8>, SpscRing<uint64_t, 8>>>();
    const auto receive = [](const Waiter& waiter, SpscRing<uint64_t, 8>& ring) {
      uint64_t value = 0;
      while (true) {
        const uint32_t seen = waiter.notifier->prepare();
        if (ring.try_pop(value)) {
          return value;
        }
        waiter.sleep(seen);
      }
    };
    // A new thread inherits the CPU of this one, which must not spin before the partner has moved.
    std::atomic<bool> ready{false};
    std::thread partner([&] {
      run_on(state.range(1));
      ready.store(true, std::memory_order_release);
      uint64_t value = 0;
      do {
        value = receive(there, rings->first);
        GSTACK_ASSERT(rings->second.try_push(value));
        back.notifier->notify();
      } while (value != kStop);
    });
    while (!ready.load(std::memory_order_acquire)) {
      std::this_thread::yield();
    }
    for (auto _ : state) {
      GSTACK_ASSERT(rings->first.try_push(1));
      there.notifier->notify();
      receive(back, rings->second);
    }
    GSTACK_ASSERT(rings->first.try_push(kStop));
    there.notifier->notify();
    partner.join();
  });
}
BENCHMARK(fd_notifier_round_trip)->Args({2, 10})->Args({10, 2})->UseRealTime();

}  // namespace
}  // namespace gstack
