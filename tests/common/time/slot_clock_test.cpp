#include "common/time/slot_clock.h"

#include <gtest/gtest.h>
#include <time.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <memory>
#include <random>
#include <thread>
#include <vector>

namespace gstack {
namespace {

constexpr uint32_t kRates[] = {23'040'000, 46'080'000};
constexpr int64_t kSecond = 1'000'000'000;
constexpr int64_t kTenYears = 315'360'000;  // in seconds

int64_t monotonic_ns() {
  timespec ts{};
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return int64_t{ts.tv_sec} * kSecond + ts.tv_nsec;
}

int64_t floor_div(int64_t a, int64_t b) { return a / b - (a % b < 0 ? 1 : 0); }

// Whole seconds and the rest separately: 64 bits are enough, no reduced fraction is involved.
int64_t reference_ns(SampleTime t, int64_t fs) {
  const int64_t seconds = floor_div(t, fs);
  return seconds * kSecond + (t - seconds * fs) * kSecond / fs;
}

SampleTime reference_samples(int64_t ns, int64_t fs) {
  const int64_t seconds = floor_div(ns, kSecond);
  return seconds * fs + (ns - seconds * kSecond) * fs / kSecond;
}

// On the heap: the ASan of g++ 11 aligns locals to 32 bytes only while it looks for use after
// return, and SlotClock needs 64.
std::unique_ptr<SlotClock> make_clock(SlotClock::Mode mode, uint32_t fs,
                                      int64_t delivery_delay_ns = 0) {
  return std::make_unique<SlotClock>(mode, fs, fs / 2000, delivery_delay_ns);
}

void sleep_until(int64_t mono_ns) {
  timespec wake{};
  wake.tv_sec = mono_ns / kSecond;
  wake.tv_nsec = mono_ns % kSecond;
  clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &wake, nullptr);
}

TEST(SampleRatio, HandComputedValues) {
  const SampleRatio fast(46'080'000);  // 3125 / 144 = 21.70 ns per sample
  EXPECT_EQ(fast.to_ns(0), 0);
  EXPECT_EQ(fast.to_ns(1), 21);
  EXPECT_EQ(fast.to_ns(-1), -22);
  EXPECT_EQ(fast.to_ns(144), 3125);
  EXPECT_EQ(fast.to_ns(-144), -3125);
  EXPECT_EQ(fast.to_ns(23'040), 500'000);
  EXPECT_EQ(fast.to_ns(-600), -13'021);  // N_TA,offset: 13 020.83 ns
  EXPECT_EQ(fast.to_samples(500'000), 23'040);
  EXPECT_EQ(fast.to_samples(499'999), 23'039);
  EXPECT_EQ(fast.to_samples(-1), -1);

  const SampleRatio slow(23'040'000);  // 3125 / 72 = 43.40 ns per sample
  EXPECT_EQ(slow.to_ns(1), 43);
  EXPECT_EQ(slow.to_ns(-1), -44);
  EXPECT_EQ(slow.to_ns(72), 3125);
  EXPECT_EQ(slow.to_ns(11'520), 500'000);
  EXPECT_EQ(slow.to_ns(-300), -13'021);
  EXPECT_EQ(slow.to_samples(500'000), 11'520);
  EXPECT_EQ(slow.to_samples(499'999), 11'519);
}

TEST(SampleRatio, WholeSecondsStayExactForTenYears) {
  for (const uint32_t fs : kRates) {
    const SampleRatio ratio(fs);
    // t * 10^9 leaves 64 bits after 200 s at 46.08 MS/s.
    for (const int64_t seconds : {int64_t{199}, int64_t{201}, int64_t{86'400}, kTenYears}) {
      EXPECT_EQ(ratio.to_ns(seconds * fs), seconds * kSecond);
      EXPECT_EQ(ratio.to_ns(-seconds * fs), -seconds * kSecond);
      EXPECT_EQ(ratio.to_samples(seconds * kSecond), seconds * fs);
      EXPECT_EQ(ratio.to_samples(-seconds * kSecond), -seconds * fs);
    }
  }
}

TEST(SampleRatio, MatchesSecondwiseReference) {
  std::mt19937_64 rng(1);
  // Rates without a common factor with 10^9 have the largest products.
  for (const uint32_t fs : {23'040'000U, 46'080'000U, 30'720'000U, 61'439'999U, 4'294'967'291U}) {
    const SampleRatio ratio(fs);
    std::uniform_int_distribution<int64_t> samples(-kTenYears * fs, kTenYears * fs);
    std::uniform_int_distribution<int64_t> times(-kTenYears * kSecond, kTenYears * kSecond);
    int64_t errors = 0;
    for (int i = 0; i < 200'000; ++i) {
      const SampleTime t = samples(rng);
      const int64_t ns = times(rng);
      errors += ratio.to_ns(t) == reference_ns(t, fs) ? 0 : 1;
      errors += ratio.to_samples(ns) == reference_samples(ns, fs) ? 0 : 1;
    }
    EXPECT_EQ(errors, 0) << fs;
  }
}

TEST(OffsetFilter, KeepsTheSmallestOffsetOfOneSecond) {
  constexpr int64_t kMs = 1'000'000;
  OffsetFilter filter;
  EXPECT_EQ(filter.add(0, 100), 100);
  EXPECT_EQ(filter.add(130 * kMs, 300), 100);
  EXPECT_EQ(filter.add(990 * kMs, 500), 100);
  EXPECT_EQ(filter.add(1000 * kMs, 500), 300);
  EXPECT_EQ(filter.add(1130 * kMs, 500), 500);
  EXPECT_EQ(filter.add(1131 * kMs, -7), -7);    // a smaller one counts at once
  EXPECT_EQ(filter.add(9000 * kMs, 900), 900);  // nothing arrived for more than a second
}

TEST(OffsetFilter, FollowsDriftThroughDelayedDelivery) {
  constexpr int64_t kPacketNs = 55'556;
  std::mt19937_64 rng(2);
  std::uniform_int_distribution<int64_t> late(0, 2'000'000);
  for (const int64_t drift_ppm : {-50, 50}) {
    OffsetFilter filter;
    int64_t worst_early = 0, worst_late = 0;
    for (int64_t n = 0; n < 200'000; ++n) {
      const int64_t now = n * kPacketNs;
      const int64_t ideal = now * drift_ppm / 1'000'000;
      const int64_t delay = n % 16 == 0 ? 0 : late(rng);
      const int64_t error = filter.add(now, ideal + delay) - ideal;
      worst_early = std::min(worst_early, error);
      worst_late = std::max(worst_late, error);
    }
    // 50 ppm move the offset by 50 us in the one-second window and by 45 ns in 16 packets.
    EXPECT_GE(worst_early, -50'001) << drift_ppm;
    EXPECT_LE(worst_late, 46) << drift_ppm;
  }
}

TEST(SlotClock, SteppedModeFollowsOnlyTheSamples) {
  for (const uint32_t fs : kRates) {
    const uint32_t slot_samples = fs / 2000;
    // Samples are on air when they are observed: a delivery delay does not count here.
    const auto owner = make_clock(SlotClock::Mode::stepped, fs, 27'000);
    SlotClock& clock = *owner;
    EXPECT_EQ(clock.now_ns(), 0);
    EXPECT_EQ(clock.sample_now(), 0);

    clock.observe(int64_t{7} * slot_samples);
    EXPECT_EQ(clock.now_ns(), 3'500'000);
    EXPECT_EQ(clock.sample_now(), int64_t{7} * slot_samples);
    EXPECT_EQ(clock.slot_start_ns(7), 3'500'000);
    EXPECT_EQ(clock.mono_at(clock.sample_now()), clock.now_ns());

    // A packet end inside a slot has no whole nanosecond, the sample count is exact all the same.
    clock.observe(2560);
    EXPECT_EQ(clock.sample_now(), 2560);
    EXPECT_EQ(clock.now_ns(), reference_ns(2560, fs));

    clock.observe(-1);
    EXPECT_EQ(clock.sample_now(), -1);
    EXPECT_EQ(clock.now_ns(), reference_ns(-1, fs));
  }
}

TEST(SlotClock, SlotStartsAreMultiplesOf500Microseconds) {
  for (const uint32_t fs : kRates) {
    const auto clock = make_clock(SlotClock::Mode::stepped, fs);
    for (const int64_t slot :
         {int64_t{-1}, int64_t{0}, int64_t{1}, int64_t{20'971'520}, kTenYears * 2000}) {
      EXPECT_EQ(clock->slot_start_ns(slot), slot * 500'000);
    }
  }
}

TEST(SlotClock, RealtimeStartsAtConstruction) {
  const int64_t before = monotonic_ns();
  const auto clock = make_clock(SlotClock::Mode::realtime, 23'040'000);
  const int64_t after = monotonic_ns();
  EXPECT_GE(clock->mono_at(0), before);
  EXPECT_LE(clock->mono_at(0), after);
}

TEST(SlotClock, RealtimeMapsAirTimeToMonotonic) {
  constexpr uint32_t kFs = 46'080'000, kSlot = 23'040;
  constexpr int64_t kDelay = 300'000;
  const auto owner = make_clock(SlotClock::Mode::realtime, kFs, kDelay);
  SlotClock& clock = *owner;
  const int64_t air_start = monotonic_ns();
  for (int64_t slot = 1; slot <= 40; ++slot) {
    const int64_t air_end = air_start + slot * 500'000;
    sleep_until(air_end + kDelay);
    clock.observe(slot * kSlot);
    const int64_t observed = monotonic_ns();
    // No packet comes sooner than the delivery delay after its air time, so the estimate is never
    // early; nor is it later than the packet that was just seen allows.
    EXPECT_GE(clock.slot_start_ns(slot), air_end);
    EXPECT_LE(clock.slot_start_ns(slot), observed - kDelay);

    const int64_t offset = clock.mono_at(0);
    const int64_t before = clock.now_ns();
    const SampleTime now = clock.sample_now();
    const int64_t after = clock.now_ns();
    EXPECT_GE(now, reference_samples(before - offset, kFs));
    EXPECT_LE(now, reference_samples(after - offset, kFs));
  }
}

TEST(SlotClock, RealtimeSampleNowIsTheSampleOnAir) {
  // One sample lasts 500 us, so that the two clock readings around the call almost always leave
  // one possible answer.
  constexpr uint32_t kFs = 2'000;
  const auto clock = make_clock(SlotClock::Mode::realtime, kFs);
  clock->observe(12'345);
  const int64_t offset = clock->mono_at(0);
  int exact = 0;
  for (int i = 0; i < 1000; ++i) {
    const SampleTime first = reference_samples(clock->now_ns() - offset, kFs);
    const SampleTime now = clock->sample_now();
    const SampleTime last = reference_samples(clock->now_ns() - offset, kFs);
    EXPECT_GE(now, first);
    EXPECT_LE(now, last);
    exact += first == last ? 1 : 0;
  }
  EXPECT_GT(exact, 0);
}

TEST(SlotClock, RealtimeForgetsAnOffsetAfterOneSecond) {
  constexpr uint32_t kFs = 46'080'000;
  constexpr int64_t kShift = 100'000'000;
  const auto clock = make_clock(SlotClock::Mode::realtime, kFs);
  clock->observe(0);
  const int64_t first = clock->mono_at(0);
  // From here on the device clock is 100 ms behind the host.
  clock->observe(-int64_t{kFs / 10});
  EXPECT_EQ(clock->mono_at(0), first);
  sleep_until(first + 1'100'000'000);
  const int64_t before = monotonic_ns();
  clock->observe(int64_t{kFs} - kFs / 10);
  EXPECT_GE(clock->mono_at(0), before - kSecond + kShift);
}

TEST(SlotClock, ReadersSeeOnlyPublishedValues) {
  constexpr uint32_t kFs = 46'080'000, kSlot = 23'040;
  constexpr int kReaders = 3;
  constexpr int64_t kChangesPerReader = 5'000;
  const auto stepped_owner = make_clock(SlotClock::Mode::stepped, kFs);
  SlotClock& stepped = *stepped_owner;
  const int64_t air_start = monotonic_ns();
  const auto realtime_owner = make_clock(SlotClock::Mode::realtime, kFs);
  SlotClock& realtime = *realtime_owner;
  std::atomic<int> satisfied{0};
  std::atomic<bool> stop{false};
  std::atomic<int64_t> errors{0};
  std::vector<std::thread> readers;
  readers.reserve(kReaders);
  for (int r = 0; r < kReaders; ++r) {
    readers.emplace_back([&] {
      SampleTime last = 0;
      int64_t changes = 0;
      while (!stop.load(std::memory_order_acquire)) {
        const SampleTime now = stepped.sample_now();
        if (now < last || now % kSlot != 0) errors.fetch_add(1);
        if (now != last && ++changes == kChangesPerReader) satisfied.fetch_add(1);
        last = now;
        if (realtime.mono_at(0) < air_start) errors.fetch_add(1);
      }
    });
  }
  int64_t slot = 0;
  while (satisfied.load() < kReaders) {
    ++slot;
    stepped.observe(slot * kSlot);
    realtime.observe(realtime.sample_now() - slot % 7);  // delays that differ
  }
  stop.store(true, std::memory_order_release);
  for (std::thread& reader : readers) reader.join();
  EXPECT_EQ(errors.load(), 0);
  EXPECT_EQ(stepped.sample_now(), slot * kSlot);
}

TEST(SlotClockDeathTest, SlotMustLast500Microseconds) {
  EXPECT_DEATH(std::make_unique<SlotClock>(SlotClock::Mode::stepped, 46'080'000, 11'520, 0),
               "slot_samples");
}

TEST(SlotClockDeathTest, DeliveryDelayIsNotNegative) {
  EXPECT_DEATH(make_clock(SlotClock::Mode::realtime, 46'080'000, -1), "delivery_delay_ns");
}

}  // namespace
}  // namespace gstack
