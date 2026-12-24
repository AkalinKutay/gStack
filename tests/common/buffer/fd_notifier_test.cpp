#include "common/buffer/fd_notifier.h"

#include <fcntl.h>
#include <gtest/gtest.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <thread>
#include <utility>
#include <vector>

#include "common/buffer/spsc_ring.h"
#include "common/rt/guard.h"
#include "common/types.h"
#include "tests/common/rt_guard/require.h"

GSTACK_REQUIRE_RT_GUARD();

namespace {

// Called in the notifying thread right before its system call. Set before other threads start.
std::atomic<const std::function<void()>*> on_signal{nullptr};

}  // namespace

// The linker sends every eventfd_write of this program through here (--wrap in CMakeLists.txt).
// NOLINTBEGIN(bugprone-reserved-identifier)
extern "C" {
int __real_eventfd_write(int fd, eventfd_t value);
[[gnu::used]] int __wrap_eventfd_write(int fd, eventfd_t value) {
  if (const auto* const observer = on_signal.load(std::memory_order_acquire); observer != nullptr) {
    (*observer)();
  }
  return __real_eventfd_write(fd, value);
}
}
// NOLINTEND(bugprone-reserved-identifier)

namespace gstack {
namespace {

// Far beyond every scheduling delay: a wait that reaches it was never woken.
constexpr int kLostMs = 20'000;

class ObserveSignals {
 public:
  explicit ObserveSignals(std::function<void()> observer) : observer_(std::move(observer)) {
    on_signal.store(&observer_, std::memory_order_release);
  }
  ObserveSignals(const ObserveSignals&) = delete;
  ObserveSignals& operator=(const ObserveSignals&) = delete;
  ~ObserveSignals() { on_signal.store(nullptr, std::memory_order_release); }

 private:
  std::function<void()> observer_;
};

std::unique_ptr<FdNotifier> make_notifier() {
  auto created = FdNotifier::create();
  EXPECT_TRUE(created) << created.error().message;
  return std::move(created.value());
}

class Epoll {
 public:
  Epoll() : fd_(epoll_create1(EPOLL_CLOEXEC)) { EXPECT_GE(fd_, 0); }
  Epoll(const Epoll&) = delete;
  Epoll& operator=(const Epoll&) = delete;
  ~Epoll() { close(fd_); }

  void add(int fd) {
    epoll_event event{};
    event.events = EPOLLIN;
    event.data.fd = fd;
    EXPECT_EQ(epoll_ctl(fd_, EPOLL_CTL_ADD, fd, &event), 0);
  }
  // Number of readable descriptors; 0: timeout.
  int wait(int timeout_ms) {
    std::array<epoll_event, 4> events{};
    int ready = 0;
    do {
      ready = epoll_wait(fd_, events.data(), static_cast<int>(events.size()), timeout_ms);
    } while (ready < 0 && errno == EINTR);
    return ready;
  }

 private:
  int fd_;
};

// Runs the consumer loop of fd_notifier.h until ready() holds. Returns the number of lost wake-ups.
template <class Ready>
int wait_for(FdNotifier& notifier, Epoll& epoll, Ready ready) {
  int lost = 0;
  while (true) {
    const uint32_t seen = notifier.prepare();
    if (ready()) {
      return lost;
    }
    const bool sleep = notifier.arm(seen);
    if (epoll.wait(sleep ? kLostMs : 0) == 0 && sleep) {
      ++lost;
    }
    notifier.disarm();
  }
}

TEST(FdNotifier, DescriptorNeverBlocksAndEndsWithTheObject) {
  auto notifier = make_notifier();
  const int fd = notifier->fd();
  EXPECT_NE(fcntl(fd, F_GETFL) & O_NONBLOCK, 0);
  EXPECT_NE(fcntl(fd, F_GETFD) & FD_CLOEXEC, 0);
  notifier.reset();
  EXPECT_EQ(fcntl(fd, F_GETFD), -1);
}

TEST(FdNotifier, LosesNoWakeUpInPingPong) {
  constexpr int kRounds = 100'000;
  const auto to_pong = make_notifier();
  const auto to_ping = make_notifier();
  std::atomic<int> ping{0};
  std::atomic<int> pong{0};
  int lost_pings = 0;
  std::thread partner([&] {
    Epoll epoll;
    epoll.add(to_pong->fd());
    const rt::RtScope scope;
    for (int i = 1; i <= kRounds; ++i) {
      lost_pings +=
          wait_for(*to_pong, epoll, [&] { return ping.load(std::memory_order_relaxed) == i; });
      pong.store(i, std::memory_order_relaxed);
      to_ping->notify();
    }
  });
  Epoll epoll;
  epoll.add(to_ping->fd());
  int lost_pongs = 0;
  {
    const rt::RtScope scope;
    for (int i = 1; i <= kRounds; ++i) {
      ping.store(i, std::memory_order_relaxed);
      to_pong->notify();
      lost_pongs +=
          wait_for(*to_ping, epoll, [&] { return pong.load(std::memory_order_relaxed) == i; });
    }
  }
  partner.join();
  EXPECT_EQ(lost_pings, 0);
  EXPECT_EQ(lost_pongs, 0);
}

// What the class is for: one thread behind two rings and a socket.
TEST(FdNotifier, ServesRingsAndASocket) {
  constexpr uint32_t kItems = 50'000;
  constexpr size_t kRings = 2;
  const auto notifier = make_notifier();
  const auto rings = std::make_unique<std::array<SpscRing<uint32_t, 8>, kRings>>();
  std::array<int, 2> sockets{};
  ASSERT_EQ(socketpair(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK, 0, sockets.data()), 0);

  std::vector<std::thread> producers;
  producers.reserve(kRings + 1);
  for (auto& ring : *rings) {
    producers.emplace_back([&ring, &notifier] {
      const rt::RtScope scope;
      for (uint32_t i = 0; i < kItems; ++i) {
        while (!ring.try_push(i)) {
          std::this_thread::yield();
        }
        notifier->notify();
      }
    });
  }
  producers.emplace_back([&] {
    for (uint32_t i = 0; i < kItems; ++i) {
      while (send(sockets[1], &i, sizeof(i), 0) < 0) {
        std::this_thread::yield();
      }
    }
  });

  Epoll epoll;
  epoll.add(notifier->fd());
  epoll.add(sockets[0]);
  std::array<uint32_t, kRings + 1> next{};
  int wrong = 0;
  const auto take = [&](size_t source, uint32_t value) {
    wrong += value == next[source] ? 0 : 1;
    ++next[source];
  };
  const auto drain = [&] {
    uint32_t value = 0;
    for (size_t r = 0; r < kRings; ++r) {
      while ((*rings)[r].try_pop(value)) {
        take(r, value);
      }
    }
    while (recv(sockets[0], &value, sizeof(value), 0) == sizeof(value)) {
      take(kRings, value);
    }
    return std::all_of(next.begin(), next.end(), [](uint32_t n) { return n == kItems; });
  };
  EXPECT_EQ(wait_for(*notifier, epoll, drain), 0);
  EXPECT_EQ(wrong, 0);
  for (std::thread& producer : producers) {
    producer.join();
  }
  close(sockets[0]);
  close(sockets[1]);
}

// notify() is on the path of every message: the system call is only for an armed consumer.
TEST(FdNotifier, MakesNoSystemCallWithoutArmedConsumer) {
  std::atomic<int> signals{0};
  const ObserveSignals observe([&] { ++signals; });
  const auto notifier = make_notifier();
  Epoll epoll;
  epoll.add(notifier->fd());
  const auto notify_often = [&] {
    const rt::RtScope scope;
    for (int i = 0; i < 1000; ++i) {
      notifier->notify();
    }
  };
  notify_often();
  EXPECT_EQ(signals.load(), 0) << "new object";
  EXPECT_EQ(epoll.wait(0), 0);

  EXPECT_TRUE(notifier->arm(notifier->prepare()));
  EXPECT_EQ(epoll.wait(1), 0);
  notifier->disarm();
  notify_often();
  EXPECT_EQ(signals.load(), 0) << "after a timeout";

  EXPECT_TRUE(notifier->arm(notifier->prepare()));
  notifier->notify();
  EXPECT_EQ(signals.load(), 1);
  EXPECT_EQ(epoll.wait(kLostMs), 1);
  notifier->disarm();
  EXPECT_EQ(epoll.wait(0), 0) << "disarm() must empty the descriptor";
  notify_often();
  EXPECT_EQ(signals.load(), 1) << "after a wake-up";
}

TEST(FdNotifier, NotificationBeforeArmPreventsTheSleep) {
  const auto notifier = make_notifier();
  const uint32_t seen = notifier->prepare();
  notifier->notify();
  EXPECT_FALSE(notifier->arm(seen));
  notifier->disarm();
  EXPECT_NE(notifier->prepare(), seen);
  EXPECT_TRUE(notifier->arm(notifier->prepare()));
  notifier->disarm();
}

// The eventfd counter is at its maximum (eventfd(2)): the write fails instead of blocking, and the
// descriptor is readable anyway.
TEST(FdNotifier, FullCounterIsHarmless) {
  const auto notifier = make_notifier();
  Epoll epoll;
  epoll.add(notifier->fd());
  EXPECT_TRUE(notifier->arm(notifier->prepare()));
  ASSERT_EQ(eventfd_write(notifier->fd(), std::numeric_limits<uint64_t>::max() - 1), 0);
  ASSERT_EQ(eventfd_write(notifier->fd(), 1), -1);
  ASSERT_EQ(errno, EAGAIN);
  notifier->notify();
  EXPECT_EQ(epoll.wait(kLostMs), 1);
  notifier->disarm();
  EXPECT_EQ(epoll.wait(0), 0);
}

void wait_until_set(const std::atomic<bool>& flag) {
  while (!flag.load()) {
    std::this_thread::sleep_for(std::chrono::microseconds(100));
  }
}

// A low-priority notifier is preempted right before its system call. The next notification, from
// another thread, must wake the consumer at once and not leave it to the preempted one. The late
// signal then costs one empty turn of the consumer, not more.
TEST(FdNotifier, PreemptedNotifierDelaysNobody) {
  static thread_local bool preempted = false;
  std::atomic<bool> stalled{false};
  std::atomic<bool> resume{false};
  const ObserveSignals observe([&] {
    if (preempted) {
      stalled = true;
      wait_until_set(resume);
    }
  });
  const auto notifier = make_notifier();
  Epoll epoll;
  epoll.add(notifier->fd());

  ASSERT_TRUE(notifier->arm(notifier->prepare()));
  std::thread low_priority([&] {
    preempted = true;
    notifier->notify();
  });
  wait_until_set(stalled);
  EXPECT_EQ(epoll.wait(0), 0) << "the signal of the preempted notifier is still missing";
  notifier->notify();
  EXPECT_EQ(epoll.wait(kLostMs), 1) << "the consumer waits for the preempted notifier";
  notifier->disarm();

  const uint32_t seen = notifier->prepare();
  resume = true;
  low_priority.join();
  EXPECT_TRUE(notifier->arm(seen)) << "the late signal is no news";
  EXPECT_EQ(epoll.wait(kLostMs), 1);
  notifier->disarm();
  EXPECT_TRUE(notifier->arm(notifier->prepare()));
  EXPECT_EQ(epoll.wait(0), 0) << "it must not wake the consumer again";
  notifier->disarm();
}

TEST(FdNotifierDeathTest, SecondConsumerIsFatal) {
  const auto notifier = make_notifier();
  EXPECT_DEATH(
      {
        static_cast<void>(notifier->arm(notifier->prepare()));
        static_cast<void>(notifier->arm(notifier->prepare()));
      },
      "one consumer");
}

TEST(FdNotifierDeathTest, DisarmWithoutArmIsFatal) {
  const auto notifier = make_notifier();
  EXPECT_DEATH(notifier->disarm(), "disarm.. without arm");
  static_cast<void>(notifier->arm(notifier->prepare()));
  notifier->disarm();
  EXPECT_DEATH(notifier->disarm(), "disarm.. without arm") << "twice";
}

// Its write would go to the file that gets the number of the descriptor next.
TEST(FdNotifierDeathTest, DestructionDuringNotifyIsFatal) {
  auto notifier = make_notifier();
  const ObserveSignals observe([&] { notifier.reset(); });
  static_cast<void>(notifier->arm(notifier->prepare()));
  EXPECT_DEATH(notifier->notify(), "destroyed during notify");
  notifier->disarm();
}

TEST(FdNotifier, DoesNotShareItsLine) {
  EXPECT_EQ(alignof(FdNotifier), kCacheLine);
  EXPECT_EQ(sizeof(FdNotifier), kCacheLine);
}

}  // namespace
}  // namespace gstack
