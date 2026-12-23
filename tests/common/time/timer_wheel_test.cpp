#include "common/time/timer_wheel.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <random>
#include <type_traits>
#include <utility>
#include <vector>

#include "common/time/slot_clock.h"

namespace gstack {
namespace {

static_assert(!std::is_copy_constructible_v<TimerWheel> && !std::is_copy_assignable_v<TimerWheel>);
static_assert(!std::is_move_constructible_v<TimerWheel> && !std::is_move_assignable_v<TimerWheel>);

// 2^32 restarts of one timer take minutes; the step that skips 0 is checked by itself.
static_assert(detail::next_generation(1) == 2);
static_assert(detail::next_generation(UINT32_MAX - 1) == UINT32_MAX);
static_assert(detail::next_generation(UINT32_MAX) == 1);

constexpr int64_t kNever = std::numeric_limits<int64_t>::max();
constexpr int64_t kMs = 1'000'000, kSecond = 1'000 * kMs, kHour = 3'600 * kSecond;

void record(void* ctx, uint32_t arg) noexcept {
  static_cast<std::vector<uint32_t>*>(ctx)->push_back(arg);
}

using Fired = std::vector<uint32_t>;

TEST(TimerWheel, FiresOnTheFirstTickAtOrAfterTheDelay) {
  Fired fired;
  TimerWheel wheel(8, 1 * kMs, 5 * kMs);
  EXPECT_NE(wheel.start(3 * kMs, record, &fired, 1).generation, 0U);
  EXPECT_NE(wheel.start(3 * kMs + 1, record, &fired, 2).generation, 0U);
  EXPECT_EQ(wheel.next_expiry_ns(), 8 * kMs);
  wheel.advance(8 * kMs - 1);
  EXPECT_EQ(fired, Fired{});
  wheel.advance(8 * kMs);
  EXPECT_EQ(fired, Fired{1});
  EXPECT_EQ(wheel.next_expiry_ns(), 9 * kMs);
  wheel.advance(9 * kMs - 1);
  EXPECT_EQ(fired, Fired{1});
  wheel.advance(9 * kMs);
  EXPECT_EQ(fired, (Fired{1, 2}));
  EXPECT_EQ(wheel.next_expiry_ns(), kNever);
}

TEST(TimerWheel, DelayCountsFromTheLastAdvance) {
  Fired fired;
  TimerWheel wheel(1, 1 * kMs, 0);
  wheel.advance(10 * kMs + 400'000);
  ASSERT_NE(wheel.start(2 * kMs, record, &fired, 1).generation, 0U);
  EXPECT_EQ(wheel.next_expiry_ns(), 13 * kMs);  // 12.4 ms, rounded up to a tick
}

TEST(TimerWheel, OneAdvanceFiresInExpiryOrderAndEqualTicksInStartOrder) {
  Fired fired;
  TimerWheel wheel(16, 1 * kMs, 0);
  // Ticks on both sides of every level boundary (64, 4096, 262 144, 16 777 216).
  const std::vector<int64_t> ticks = {16'777'217, 63,   262'144, 1,  4096, 16'777'216, 64,
                                      262'143,    4095, 64,      65, 129,  16'777'215, 4097};
  for (uint32_t i = 0; i < ticks.size(); ++i) {
    ASSERT_NE(wheel.start(ticks[i] * kMs, record, &fired, i).generation, 0U);
  }
  Fired expected(ticks.size());
  for (uint32_t i = 0; i < expected.size(); ++i) expected[i] = i;
  std::stable_sort(expected.begin(), expected.end(),
                   [&](uint32_t a, uint32_t b) { return ticks[a] < ticks[b]; });
  wheel.advance(5 * kHour);
  EXPECT_EQ(fired, expected);
}

TEST(TimerWheel, EqualTicksKeepStartOrderAcrossLevels) {
  Fired fired;
  TimerWheel wheel(4, 1 * kMs, 0);
  ASSERT_NE(wheel.start(5000 * kMs, record, &fired, 1).generation, 0U);  // level 2
  wheel.advance(4100 * kMs);
  ASSERT_NE(wheel.start(900 * kMs, record, &fired, 2).generation, 0U);  // level 1
  wheel.advance(4999 * kMs);
  ASSERT_NE(wheel.start(1 * kMs, record, &fired, 3).generation, 0U);  // level 0
  wheel.advance(5000 * kMs);
  EXPECT_EQ(fired, (Fired{1, 2, 3}));
}

TEST(TimerWheel, DelaysBeyondTheSpanFireOnTime) {
  // 64^4 ticks of 500 us are 2.33 hours.
  Fired fired;
  TimerWheel wheel(4, 500'000, 0);
  ASSERT_NE(wheel.start(1000 * kHour + 1, record, &fired, 2).generation, 0U);
  ASSERT_NE(wheel.start(3 * kHour, record, &fired, 1).generation, 0U);
  EXPECT_EQ(wheel.next_expiry_ns(), 3 * kHour);
  wheel.advance(3 * kHour - 1);
  EXPECT_EQ(fired, Fired{});
  wheel.advance(3 * kHour);
  EXPECT_EQ(fired, Fired{1});
  EXPECT_EQ(wheel.next_expiry_ns(), 1000 * kHour + 500'000);
  wheel.advance(1000 * kHour);
  EXPECT_EQ(fired, Fired{1});
  wheel.advance(1001 * kHour);
  EXPECT_EQ(fired, (Fired{1, 2}));
}

TEST(TimerWheel, LongestDelayNeverFiresAndDoesNotOverflow) {
  Fired fired;
  TimerWheel wheel(2, 1, 5);
  const TimerWheel::Handle handle = wheel.start(kNever, record, &fired, 1);
  ASSERT_NE(handle.generation, 0U);
  EXPECT_EQ(wheel.next_expiry_ns(), kNever);
  wheel.advance(kNever);
  EXPECT_EQ(fired, Fired{});
  EXPECT_TRUE(wheel.cancel(handle));
}

TEST(TimerWheel, CancelReportsWhetherTheTimerWasRunning) {
  Fired fired;
  TimerWheel wheel(2, 1 * kMs, 0);
  const TimerWheel::Handle first = wheel.start(1 * kMs, record, &fired, 1);
  EXPECT_TRUE(wheel.cancel(first));
  EXPECT_FALSE(wheel.cancel(first));
  EXPECT_FALSE(wheel.cancel({}));
  EXPECT_FALSE(wheel.cancel({99, 1}));
  EXPECT_FALSE(wheel.cancel({first.index, first.generation + 1}));  // the next one, not started

  // The same storage with a new timer: the old handle must not reach it.
  const TimerWheel::Handle second = wheel.start(1 * kMs, record, &fired, 2);
  EXPECT_EQ(second.index, first.index);
  EXPECT_FALSE(wheel.cancel(first));
  wheel.advance(1 * kMs);
  EXPECT_EQ(fired, Fired{2});
  EXPECT_FALSE(wheel.cancel(second));
}

TEST(TimerWheel, StartFailsOnlyWhileFull) {
  Fired fired;
  TimerWheel wheel(2, 1 * kMs, 0);
  const TimerWheel::Handle first = wheel.start(1 * kMs, record, &fired, 1);
  ASSERT_NE(wheel.start(1 * kMs, record, &fired, 2).generation, 0U);
  EXPECT_EQ(wheel.start(1 * kMs, record, &fired, 3).generation, 0U);
  EXPECT_TRUE(wheel.cancel(first));
  EXPECT_NE(wheel.start(1 * kMs, record, &fired, 4).generation, 0U);
  wheel.advance(1 * kMs);
  EXPECT_EQ(fired, (Fired{2, 4}));

  TimerWheel empty(0, 1 * kMs, 0);
  EXPECT_EQ(empty.start(1 * kMs, record, &fired, 5).generation, 0U);
}

TEST(TimerWheel, TimeDoesNotGoBack) {
  Fired fired;
  TimerWheel wheel(1, 1 * kMs, 0);
  wheel.advance(10 * kMs);
  wheel.advance(3 * kMs);
  ASSERT_NE(wheel.start(1 * kMs, record, &fired, 1).generation, 0U);
  EXPECT_EQ(wheel.next_expiry_ns(), 11 * kMs);
}

struct Periodic {
  TimerWheel* wheel = nullptr;
  int64_t delay_ns = 0;
  int count = 0, failed = 0;
  static void fire(void* ctx, uint32_t arg) noexcept {
    auto& self = *static_cast<Periodic*>(ctx);
    ++self.count;
    if (self.wheel->start(self.delay_ns, fire, ctx, arg).generation == 0) ++self.failed;
  }
};

TEST(TimerWheel, RestartWithoutDelayFiresOncePerAdvance) {
  TimerWheel wheel(1, 1 * kMs, 0);
  Periodic periodic{&wheel, 0};
  ASSERT_NE(wheel.start(0, Periodic::fire, &periodic, 0).generation, 0U);
  wheel.advance(0);
  EXPECT_EQ(periodic.count, 0);
  wheel.advance(1 * kMs);
  EXPECT_EQ(periodic.count, 1);
  wheel.advance(100 * kMs);
  EXPECT_EQ(periodic.count, 2);
  EXPECT_EQ(periodic.failed, 0);
}

struct Killer {
  TimerWheel* wheel = nullptr;
  TimerWheel::Handle self{}, sibling{};
  bool self_running = true, sibling_running = false;
  static void fire(void* ctx, uint32_t) noexcept {
    auto& k = *static_cast<Killer*>(ctx);
    k.self_running = k.wheel->cancel(k.self);
    k.sibling_running = k.wheel->cancel(k.sibling);
  }
};

TEST(TimerWheel, CallbackCancelsATimerOfTheSameTick) {
  Fired fired;
  TimerWheel wheel(3, 1 * kMs, 0);
  Killer killer{&wheel};
  killer.self = wheel.start(2 * kMs, Killer::fire, &killer, 0);
  killer.sibling = wheel.start(2 * kMs, record, &fired, 1);
  ASSERT_NE(wheel.start(2 * kMs, record, &fired, 2).generation, 0U);
  wheel.advance(2 * kMs);
  EXPECT_FALSE(killer.self_running);
  EXPECT_TRUE(killer.sibling_running);
  EXPECT_EQ(fired, Fired{2});
}

// core-network.md 2.7: T3560 is 6 s, four retransmissions, abort on the fifth expiry.
struct Procedure {
  TimerWheel* wheel = nullptr;
  int64_t now_ns = 0;
  std::vector<int64_t> retransmissions_ns{};
  int64_t aborted_ns = 0;
  static void expired(void* ctx, uint32_t count) noexcept {
    auto& p = *static_cast<Procedure*>(ctx);
    if (count == 5) {
      p.aborted_ns = p.now_ns;
      return;
    }
    p.retransmissions_ns.push_back(p.now_ns);
    if (p.wheel->start(6 * kSecond, expired, ctx, count + 1).generation == 0) p.aborted_ns = -1;
  }
};

TEST(TimerWheel, RunsNasRetransmissionFromSampleTime) {
  constexpr uint32_t kSlot = 11'520;
  // On the heap for the same reason as in slot_clock_test.cpp.
  const auto owner = std::make_unique<SlotClock>(SlotClock::Mode::stepped, 23'040'000, kSlot, 0);
  SlotClock& clock = *owner;
  TimerWheel wheel(1, 1 * kMs, clock.now_ns());
  Procedure procedure{&wheel};
  ASSERT_NE(wheel.start(6 * kSecond, Procedure::expired, &procedure, 1).generation, 0U);
  for (int64_t slot = 1; slot <= 70'000; ++slot) {
    clock.observe(slot_start_sample(slot, kSlot));
    procedure.now_ns = clock.now_ns();
    wheel.advance(procedure.now_ns);
  }
  EXPECT_EQ(procedure.retransmissions_ns,
            (std::vector<int64_t>{6 * kSecond, 12 * kSecond, 18 * kSecond, 24 * kSecond}));
  EXPECT_EQ(procedure.aborted_ns, 30 * kSecond);
}

// The same operations on the wheel and on a sorted list; callbacks start and cancel as well.
class ModelRun {
 public:
  ModelRun(uint64_t seed, int64_t tick_ns, int64_t start_ns)
      : rng_(seed),
        tick_ns_(tick_ns),
        start_ns_(start_ns),
        now_ns_(start_ns),
        wheel_(kCapacity, tick_ns, start_ns),
        handles_(size_t{4} * kCapacity) {}

  int64_t run(int operations) {
    for (int i = 0; i < operations; ++i) {
      const uint64_t kind = rng_() % 10;
      if (kind < 5) {
        start();
      } else if (kind < 7) {
        cancel();
      } else {
        advance();
      }
      check(wheel_.next_expiry_ns() == (model_.empty() ? kNever : model_.begin()->first.first));
    }
    return errors_;
  }

  int64_t fired() const { return fired_; }
  int64_t cancelled() const { return cancelled_; }
  int64_t rejected() const { return rejected_; }

 private:
  static constexpr uint32_t kCapacity = 300;
  using Key = std::pair<int64_t, uint64_t>;  // expiry in ns, start sequence
  struct Started {
    TimerWheel::Handle handle{};
    Key key{};
  };

  void check(bool ok) { errors_ += ok ? 0 : 1; }

  // Every order of magnitude is equally likely, so that all levels are used.
  int64_t random_ns(uint64_t max_bits) {
    const uint64_t half_ticks = rng_() >> (63 - rng_() % max_bits);
    return static_cast<int64_t>(half_ticks) * tick_ns_ / 2;
  }

  void start() {
    const int64_t delay = rng_() % 50 == 0 ? -5 : random_ns(28);
    const auto id = static_cast<uint32_t>(rng_() % handles_.size());
    const TimerWheel::Handle handle = wheel_.start(delay, fire, this, id);
    if (model_.size() == kCapacity) {
      check(handle.generation == 0);
      ++rejected_;
      return;
    }
    check(handle.generation != 0);
    // The first tick boundary that lies in the future and not before the end of the delay.
    const int64_t due = now_ns_ + std::max<int64_t>(delay, 0);
    int64_t expiry = due + (tick_ns_ - (due - start_ns_) % tick_ns_) % tick_ns_;
    if (expiry <= now_ns_) expiry += tick_ns_;
    const Key key{expiry, ++sequence_};
    model_.emplace(key, id);
    handles_[id] = {handle, key};  // may forget a running timer, which then has to expire
  }

  void cancel() {
    const Started& started = handles_[rng_() % handles_.size()];
    const bool running = model_.erase(started.key) == 1;
    check(wheel_.cancel(started.handle) == running);
    cancelled_ += running ? 1 : 0;
  }

  void advance() {
    now_ns_ += rng_() % 200 == 0 ? random_ns(27) : random_ns(16);
    wheel_.advance(now_ns_);
    check(model_.empty() || model_.begin()->first.first > now_ns_);
  }

  static void fire(void* ctx, uint32_t id) noexcept {
    auto& self = *static_cast<ModelRun*>(ctx);
    ++self.fired_;
    const auto first = self.model_.begin();
    if (first == self.model_.end()) {
      self.check(false);
      return;
    }
    self.check(first->second == id && first->first.first <= self.now_ns_);
    self.model_.erase(first);
    const uint64_t kind = self.rng_() % 8;
    if (kind == 0) self.start();
    if (kind == 1) self.cancel();
  }

  std::mt19937_64 rng_;
  const int64_t tick_ns_, start_ns_;
  int64_t now_ns_;
  TimerWheel wheel_;
  std::map<Key, uint32_t> model_;
  std::vector<Started> handles_;
  uint64_t sequence_ = 0;
  int64_t errors_ = 0, fired_ = 0, cancelled_ = 0, rejected_ = 0;
};

TEST(TimerWheel, MatchesSortedListOverAMillionOperations) {
  struct Case {
    int64_t tick_ns, start_ns;
  };
  // Slot tick from sample time, 1 ms tick from CLOCK_MONOTONIC, odd values.
  constexpr Case kCases[] = {{500'000, 0}, {1'000'000, 123'456'789'012'345}, {7, -1001}};
  uint64_t seed = 1;
  for (const Case& c : kCases) {
    ModelRun run(seed++, c.tick_ns, c.start_ns);
    EXPECT_EQ(run.run(1'000'000), 0) << c.tick_ns;
    // The run is only worth something if every path was taken often.
    EXPECT_GT(run.fired(), 50'000) << c.tick_ns;
    EXPECT_GT(run.cancelled(), 10'000) << c.tick_ns;
    EXPECT_GT(run.rejected(), 1'000) << c.tick_ns;
  }
}

void advance_again(void* ctx, uint32_t) noexcept {
  static_cast<TimerWheel*>(ctx)->advance(100 * kMs);
}

TEST(TimerWheelDeathTest, AdvanceIsNotReentrant) {
  TimerWheel wheel(1, 1 * kMs, 0);
  ASSERT_NE(wheel.start(1 * kMs, advance_again, &wheel, 0).generation, 0U);
  EXPECT_DEATH(wheel.advance(1 * kMs), "advancing_");
}

}  // namespace
}  // namespace gstack
