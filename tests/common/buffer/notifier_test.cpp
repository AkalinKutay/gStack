#include "common/buffer/notifier.h"

#include <gtest/gtest.h>
#include <pthread.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <memory>
#include <thread>
#include <vector>

#include "common/arch/arch.h"
#include "common/buffer/spsc_ring.h"
#include "common/rt/guard.h"
#include "common/types.h"
#include "tests/common/buffer/system_calls.h"

namespace gstack {
namespace {

constexpr int64_t kMillisecond = 1'000'000;
// Far beyond every scheduling delay: a wait that reaches it was never woken.
constexpr int64_t kLost = 20'000 * kMillisecond;

// On the heap: g++ 11 misaligns over-aligned locals under ASan's detect_stack_use_after_return.
std::unique_ptr<Notifier> make_notifier(uint32_t spin_us) {
  return std::make_unique<Notifier>(spin_us);
}

int64_t clock_ns(clockid_t clock) {
  timespec now{};
  clock_gettime(clock, &now);
  return int64_t{now.tv_sec} * 1'000'000'000 + now.tv_nsec;
}
int64_t now_ns() { return clock_ns(CLOCK_MONOTONIC); }
// Time this thread has run. A busy machine makes a wait longer, but not this.
int64_t cpu_ns() { return clock_ns(CLOCK_THREAD_CPUTIME_ID); }

// Not the least: that is an attempt in which the thread was preempted while it polled.
int64_t median(std::vector<int64_t> values) {
  const auto middle = values.begin() + static_cast<std::ptrdiff_t>(values.size() / 2);
  std::nth_element(values.begin(), middle, values.end());
  return *middle;
}

// Waits until ready() holds. Returns the number of lost wake-ups.
template <class Ready>
int wait_for(Notifier& notifier, Ready ready) {
  int lost = 0;
  while (true) {
    const uint32_t seen = notifier.prepare();
    if (ready()) {
      return lost;
    }
    if (!notifier.wait_until(seen, now_ns() + kLost)) {
      ++lost;
    }
  }
}

void ping_pong(uint32_t spin_us) {
  constexpr int kRounds = 200'000;
  const auto to_pong = make_notifier(spin_us);
  const auto to_ping = make_notifier(spin_us);
  std::atomic<int> ping{0};
  std::atomic<int> pong{0};
  int lost_pings = 0;
  std::thread partner([&] {
    const rt::RtScope scope;
    for (int i = 1; i <= kRounds; ++i) {
      lost_pings += wait_for(*to_pong, [&] { return ping.load(std::memory_order_relaxed) == i; });
      pong.store(i, std::memory_order_relaxed);
      to_ping->notify();
    }
  });
  int lost_pongs = 0;
  {
    const rt::RtScope scope;
    for (int i = 1; i <= kRounds; ++i) {
      ping.store(i, std::memory_order_relaxed);
      to_pong->notify();
      lost_pongs += wait_for(*to_ping, [&] { return pong.load(std::memory_order_relaxed) == i; });
    }
  }
  partner.join();
  EXPECT_EQ(lost_pings, 0);
  EXPECT_EQ(lost_pongs, 0);
}

TEST(Notifier, LosesNoWakeUpInPingPong) { ping_pong(5); }
TEST(Notifier, LosesNoWakeUpWithoutPolling) { ping_pong(0); }

TEST(Notifier, WakesThreeWaiters) {
  constexpr int kRounds = 50'000;
  constexpr int kWaiters = 3;
  const auto go = make_notifier(5);
  const auto back = make_notifier(5);
  std::atomic<int> round{0};
  std::atomic<int> done{0};
  std::atomic<int> lost{0};
  std::vector<std::thread> waiters;
  waiters.reserve(kWaiters);
  for (int w = 0; w < kWaiters; ++w) {
    waiters.emplace_back([&] {
      for (int i = 1; i <= kRounds; ++i) {
        lost += wait_for(*go, [&] { return round.load(std::memory_order_relaxed) >= i; });
        if (done.fetch_add(1, std::memory_order_relaxed) + 1 == i * kWaiters) {
          back->notify();
        }
      }
    });
  }
  for (int i = 1; i <= kRounds; ++i) {
    round.store(i, std::memory_order_relaxed);
    go->notify();
    lost += wait_for(*back, [&] { return done.load(std::memory_order_relaxed) == i * kWaiters; });
  }
  for (std::thread& waiter : waiters) {
    waiter.join();
  }
  EXPECT_EQ(lost.load(), 0);
}

// One consumer behind several rings, as SerialExecutor uses it.
TEST(Notifier, ServesSeveralRings) {
  constexpr uint32_t kItems = 100'000;
  constexpr size_t kProducers = 3;
  const auto notifier = make_notifier(0);
  const auto owned_rings = std::make_unique<std::array<SpscRing<uint32_t, 8>, kProducers>>();
  auto& rings = *owned_rings;
  std::vector<std::thread> producers;
  producers.reserve(kProducers);
  for (auto& ring : rings) {
    producers.emplace_back([&ring, &notifier] {
      for (uint32_t i = 0; i < kItems; ++i) {
        while (!ring.try_push(i)) {
          std::this_thread::yield();
        }
        notifier->notify();
      }
    });
  }
  std::array<uint32_t, kProducers> next{};
  int wrong = 0;
  const auto drain = [&] {
    bool complete = true;
    for (size_t r = 0; r < kProducers; ++r) {
      uint32_t value = 0;
      while (rings[r].try_pop(value)) {
        wrong += value == next[r] ? 0 : 1;
        ++next[r];
      }
      complete = complete && next[r] == kItems;
    }
    return complete;
  };
  EXPECT_EQ(wait_for(*notifier, drain), 0);
  EXPECT_EQ(wrong, 0);
  for (std::thread& producer : producers) {
    producer.join();
  }
}

TEST(Notifier, NotificationBeforeWaitIsNotForgotten) {
  const auto notifier = make_notifier(5);
  const uint32_t seen = notifier->prepare();
  notifier->notify();
  notifier->wait(seen);
  EXPECT_TRUE(notifier->wait_until(seen, now_ns() + kLost));
  EXPECT_NE(notifier->prepare(), seen);
}

// Never early, and false without a notification. How late depends on the scheduler: buffer_bench
// measures it. A notifier that could poll longer than the deadline allows must not do so, or it
// would run for all of spin_us.
TEST(Notifier, WaitUntilEndsAtTheDeadline) {
  constexpr int64_t kDelay = kMillisecond / 5;
  for (const uint32_t spin_us : {0U, 5U, 20'000U}) {
    const auto notifier = make_notifier(spin_us);
    std::vector<int64_t> ran;
    for (int i = 0; i < 100; ++i) {
      const int64_t deadline = now_ns() + kDelay;
      const int64_t start = cpu_ns();
      EXPECT_FALSE(notifier->wait_until(notifier->prepare(), deadline));
      ran.push_back(cpu_ns() - start);
      EXPECT_GE(now_ns(), deadline);
    }
    EXPECT_LT(median(ran), kMillisecond) << "spin_us " << spin_us;
  }
}

// The time until the first system call is the polling time. Never shorter by the counter that the
// notifier reads; another clock may disagree, qemu moves the counter in steps of 1 us. Nor does the
// thread run much longer.
TEST(Notifier, PollsForTheConfiguredTime) {
  uint64_t sleeps_at = 0;
  int64_t ran_until = 0;
  const test::ObserveFutex observe({.on_wake = {}, .on_wait = [&] {
                                      sleeps_at = arch::ticks();
                                      ran_until = cpu_ns();
                                      return true;
                                    }});
  for (const int64_t spin_us : {0, 5, 200}) {
    const auto notifier = make_notifier(static_cast<uint32_t>(spin_us));
    std::vector<int64_t> ran;
    for (int i = 0; i < 200; ++i) {
      const uint32_t seen = notifier->prepare();
      const int64_t deadline = now_ns() + kLost;
      const int64_t ran_before = cpu_ns();
      const uint64_t start = arch::ticks();
      sleeps_at = start;
      EXPECT_FALSE(notifier->wait_until(seen, deadline));
      // The notifier counts in whole ticks per microsecond: 62 of the 62.5 in qemu.
      EXPECT_GE(arch::ticks_to_ns(sleeps_at - start), spin_us * 990);
      ran.push_back(ran_until - ran_before);
    }
    EXPECT_LT(median(ran), spin_us * 1000 + 100'000);
  }
}

// notify() is on the path of every message: the system call is only for a sleeping consumer.
TEST(Notifier, MakesNoSystemCallWithoutSleeper) {
  std::atomic<int> wakes{0};
  std::atomic<int> waits{0};
  const test::ObserveFutex observe({.on_wake = [&] { ++wakes; },
                                    .on_wait =
                                        [&] {
                                          ++waits;
                                          return false;
                                        }});
  const auto notifier = make_notifier(0);
  const auto notify_often = [&] {
    for (int i = 0; i < 1000; ++i) {
      notifier->notify();
    }
  };
  notify_often();
  EXPECT_EQ(wakes.load(), 0) << "new object";

  EXPECT_FALSE(notifier->wait_until(notifier->prepare(), now_ns() + 1000));
  notify_often();
  EXPECT_EQ(wakes.load(), 0) << "after a timeout";

  waits = 0;
  const uint32_t seen = notifier->prepare();
  std::thread consumer([&] { notifier->wait(seen); });
  while (waits.load() == 0) {
    std::this_thread::yield();
  }
  notifier->notify();
  consumer.join();
  EXPECT_EQ(wakes.load(), 1);
  notify_often();
  EXPECT_EQ(wakes.load(), 1) << "after a wake-up";
}

// The notification arrives between the end of the sleep and the return.
TEST(Notifier, ReportsNotificationThatComesWithTheDeadline) {
  const auto notifier = make_notifier(0);
  const test::ObserveFutex observe({.on_wake = {}, .on_wait = [&] {
                                      notifier->notify();
                                      return true;
                                    }});
  EXPECT_TRUE(notifier->wait_until(notifier->prepare(), now_ns() + kLost));
}

// Not std::atomic::wait, which makes futex calls of its own.
void wait_until_set(const std::atomic<bool>& flag) {
  while (!flag.load()) {
    std::this_thread::sleep_for(std::chrono::microseconds(100));
  }
}

// A low-priority notifier is preempted right before its system call. The next notification, from
// another thread, must wake the consumer at once and not leave it to the preempted one.
TEST(Notifier, PreemptedNotifierDelaysNobody) {
  static thread_local bool preempted = false;
  std::atomic<bool> stalled{false};
  std::atomic<bool> resume{false};
  std::atomic<bool> sleeping{false};
  const test::ObserveFutex observe({.on_wake =
                                        [&] {
                                          if (preempted) {
                                            stalled = true;
                                            wait_until_set(resume);
                                          }
                                        },
                                    .on_wait =
                                        [&] {
                                          sleeping = true;
                                          return false;
                                        }});
  const auto notifier = make_notifier(0);
  std::atomic<bool> urgent{false};
  std::atomic<bool> received{false};
  std::thread consumer([&] {
    EXPECT_EQ(wait_for(*notifier, [&] { return urgent.load(); }), 0);
    received = true;
  });
  wait_until_set(sleeping);
  std::thread low_priority([&] {
    preempted = true;
    notifier->notify();
  });
  wait_until_set(stalled);

  // The consumer may be awake for a moment without having found work; it sleeps again soon.
  std::this_thread::sleep_for(std::chrono::milliseconds(10));
  urgent = true;
  notifier->notify();
  const int64_t limit = now_ns() + kLost / 2;
  while (!received.load() && now_ns() < limit) {
    std::this_thread::sleep_for(std::chrono::microseconds(100));
  }
  EXPECT_TRUE(received.load()) << "the consumer waits for the preempted notifier";
  resume = true;
  low_priority.join();
  consumer.join();
}

TEST(Notifier, PastDeadlineOnlyReportsTheState) {
  const auto notifier = make_notifier(5);
  const uint32_t seen = notifier->prepare();
  EXPECT_FALSE(notifier->wait_until(seen, 0));
  EXPECT_FALSE(notifier->wait_until(seen, INT64_MIN));
  EXPECT_FALSE(notifier->wait_until(seen, now_ns()));
  notifier->notify();
  EXPECT_TRUE(notifier->wait_until(seen, 0));
}

TEST(Notifier, WorksAfterATimeout) {
  const auto notifier = make_notifier(0);
  EXPECT_FALSE(notifier->wait_until(notifier->prepare(), now_ns() + 1000));
  const uint32_t seen = notifier->prepare();
  std::thread producer([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    notifier->notify();
  });
  EXPECT_TRUE(notifier->wait_until(seen, now_ns() + kLost));
  producer.join();
}

// A signal ends the system call, not the wait.
TEST(Notifier, SignalsDoNotEndTheWait) {
  struct sigaction action {};
  struct sigaction previous {};
  action.sa_handler = [](int) {};  // without SA_RESTART
  ASSERT_EQ(sigaction(SIGUSR1, &action, &previous), 0);
  const auto notifier = make_notifier(0);
  std::atomic<bool> notified{false};
  std::atomic<bool> early{false};
  const uint32_t seen = notifier->prepare();
  std::thread waiter([&] {
    notifier->wait(seen);
    early = !notified.load();
  });
  for (int i = 0; i < 20; ++i) {
    pthread_kill(waiter.native_handle(), SIGUSR1);
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  notified = true;
  notifier->notify();
  waiter.join();
  EXPECT_FALSE(early.load());
  sigaction(SIGUSR1, &previous, nullptr);
}

TEST(Notifier, DoesNotShareItsLine) {
  EXPECT_EQ(alignof(Notifier), kCacheLine);
  EXPECT_EQ(sizeof(Notifier), kCacheLine);
}

}  // namespace
}  // namespace gstack
