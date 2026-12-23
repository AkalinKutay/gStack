// The functions of common/buffer, common/time, common/crypto and common/arch that real-time
// threads call, each inside an RtScope. With rt_guard (dev, release, coverage) a heap access or a
// blocking call in one of them aborts the test. Results are only checked as far as
// needed to see that the code really ran; the modules have their own tests.

#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <memory>
#include <span>
#include <thread>
#include <utility>
#include <variant>

#include "common/arch/arch.h"
#include "common/buffer/buffer_ptr.h"
#include "common/buffer/notifier.h"
#include "common/buffer/pool.h"
#include "common/buffer/spsc_ring.h"
#include "common/crypto/cipher.h"
#include "common/crypto/integrity.h"
#include "common/crypto/secret.h"
#include "common/rt/guard.h"
#include "common/time/slot_clock.h"
#include "common/time/slot_point.h"
#include "common/time/timer_wheel.h"
#include "common/types.h"
#include "tests/common/rt_guard/require.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::rt {
namespace {

int64_t monotonic_ns() noexcept {
  timespec now{};
  clock_gettime(CLOCK_MONOTONIC, &now);
  return int64_t{now.tv_sec} * 1'000'000'000 + now.tv_nsec;
}

// One thread takes blocks and sends them through a ring, the other one returns them: the path of
// every buffer between L1 and L2.
TEST(RtPath, PoolRingAndNotifier) {
  constexpr uint32_t kBlocks = 16, kRounds = 20'000;
  AlignedVector<std::byte> memory(BufferPool::required_bytes(256, kBlocks));
  auto created = BufferPool::create("rt_path", 256, kBlocks, memory);
  ASSERT_TRUE(created);
  BufferPool& pool = *created.value();
  SpscRing<BufferRef, 8> ring;
  Notifier filled(5), drained(0);
  std::atomic<uint32_t> received{0};

  std::thread consumer([&] {
    const RtScope scope;
    uint32_t count = 0;
    while (count < kRounds) {
      const uint32_t seen = filled.prepare();
      BufferRef ref{};
      bool worked = false;
      while (ring.try_pop(ref)) {
        const BufferPtr buffer = BufferPtr::adopt(ref);
        const BufferView view(buffer, 1, 2);
        const BufferView copy = view.subview(1, 1);
        if (copy.bytes()[0] == static_cast<uint8_t>(count)) {
          received.fetch_add(1, std::memory_order_relaxed);
        }
        ++count;
        worked = true;
      }
      if (worked) {
        drained.notify();
      } else {
        filled.wait(seen);
      }
    }
  });
  std::thread owner([&] {
    const RtScope scope;
    pool.bind_owner();
    for (uint32_t i = 0; i < kRounds;) {
      const uint32_t seen = drained.prepare();
      BufferPtr buffer = ring.free_slots() != 0 ? pool.try_acquire() : BufferPtr();
      if (!buffer) {
        drained.wait_until(seen, monotonic_ns() + 1'000'000);
        continue;
      }
      buffer.set_window(0, 4);
      buffer.bytes()[2] = static_cast<uint8_t>(i);
      BufferPtr second = BufferPtr::adopt(buffer.share());
      buffer.reset();
      if (ring.try_push(second.release())) {
        ++i;
        filled.notify();
      }
    }
  });
  owner.join();
  consumer.join();
  EXPECT_EQ(received.load(), kRounds);
}

TEST(RtPath, EmptyPool) {
  AlignedVector<std::byte> memory(BufferPool::required_bytes(64, 2));
  auto created = BufferPool::create("rt_path", 64, 2, memory);
  ASSERT_TRUE(created);
  bool empty = false;
  {
    const RtScope scope;
    created.value()->bind_owner();
    const BufferPtr a = created.value()->try_acquire();
    const BufferPtr b = created.value()->try_acquire();
    empty = a && b && !created.value()->try_acquire();
  }
  EXPECT_TRUE(empty);
}

TEST(RtPath, SlotClock) {
  for (const SlotClock::Mode mode : {SlotClock::Mode::realtime, SlotClock::Mode::stepped}) {
    constexpr uint32_t kRate = 23'040'000, kSlotSamples = 11'520;
    SlotClock clock(mode, kRate, kSlotSamples, 27'000);
    int64_t distance = 0;
    {
      const RtScope scope;
      for (int64_t slot = 1; slot <= 5000; ++slot) {
        clock.observe(slot_start_sample(slot, kSlotSamples));
      }
      const int64_t slot = slot_count_at(clock.sample_now(), kSlotSamples);
      const SlotPoint point = slot_point(slot) + 1;
      distance = clock.mono_at(kSlotSamples) - clock.slot_start_ns(0) +
                 slot_distance(point, slot_point(slot)) + (clock.now_ns() != 0 ? 1 : 0);
    }
    EXPECT_GE(distance, 500'000);
  }
}

TEST(RtPath, TimerWheel) {
  constexpr uint32_t kTimers = 64;
  constexpr int64_t kTick = 500'000;
  TimerWheel wheel(kTimers, kTick, 0);
  uint32_t fired = 0;
  const auto count = [](void* ctx, uint32_t) noexcept { ++*static_cast<uint32_t*>(ctx); };
  uint32_t started = 0, cancelled = 0;
  bool full = false;
  {
    const RtScope scope;
    int64_t now = 0;
    for (uint32_t round = 0; round < 100; ++round) {
      std::array<TimerWheel::Handle, kTimers> handles;
      for (uint32_t i = 0; i < kTimers; ++i) {
        // Spread over all levels, so that advance() also moves timers down.
        handles[i] = wheel.start(kTick << (i % 20), count, &fired, i);
        started += handles[i].generation != 0 ? 1U : 0U;
      }
      full = wheel.start(kTick, count, &fired, 0).generation == 0;
      for (uint32_t i = 0; i < kTimers; i += 2) {
        cancelled += wheel.cancel(handles[i]) ? 1U : 0U;
      }
      now += kTick << 20;
      wheel.advance(now);
    }
  }
  EXPECT_TRUE(full);
  EXPECT_EQ(started, 100 * kTimers);
  EXPECT_EQ(cancelled, started / 2);
  EXPECT_EQ(fired, started - cancelled);
}

// Runs once per GSTACK_SIMD value; the lengths reach the head, the vector loop and the tail.
TEST(RtPath, Crypto) {
  constexpr std::array<uint8_t, 16> kKeyBytes{1, 2,  3,  4,  5,  6,  7,  8,
                                              9, 10, 11, 12, 13, 14, 15, 16};
  constexpr std::array<size_t, 8> kLengths{0, 1, 15, 16, 17, 100, 1500, 9000};
  const crypto::Key128 key{std::span<const uint8_t, 16>(kKeyBytes)};
  AlignedVector<uint8_t> data(9000, uint8_t{0x5A});
  bool restored = true, macs_equal = true;
  {
    const RtScope scope;
    for (const auto algorithm : {crypto::CipherAlgorithm::kNea0, crypto::CipherAlgorithm::kNea1,
                                 crypto::CipherAlgorithm::kNea2}) {
      const crypto::AnyCipher cipher = crypto::make_cipher(algorithm, key);
      for (const size_t length : kLengths) {
        const std::span<uint8_t> part(data.data(), length);
        for (int pass = 0; pass < 2; ++pass) {
          std::visit([&](const auto& c) noexcept { c.crypt(7, 3, 1, part); }, cipher);
        }
        for (const uint8_t byte : part) {
          restored = restored && byte == 0x5A;
        }
      }
    }
    for (const auto algorithm :
         {crypto::IntegrityAlgorithm::kNia0, crypto::IntegrityAlgorithm::kNia1,
          crypto::IntegrityAlgorithm::kNia2}) {
      const crypto::AnyIntegrity integrity = crypto::make_integrity(algorithm, key);
      for (const size_t length : kLengths) {
        const std::span<const uint8_t> part(data.data(), length);
        const crypto::MacJob job{7, 3, 1, part};
        const crypto::MacJob jobs[4] = {job, job, job, job};
        uint32_t macs[4] = {};
        std::visit(
            [&](const auto& i) noexcept {
              i.mac4(jobs, macs);
              for (const uint32_t mac : macs) {
                macs_equal = macs_equal && crypto::ct_equal(mac, i.mac(7, 3, 1, part));
              }
            },
            integrity);
      }
    }
  }
  EXPECT_TRUE(restored);
  EXPECT_TRUE(macs_equal);
}

TEST(RtPath, Ticks) {
  int64_t ns = 0;
  {
    const RtScope scope;
    const uint64_t start = arch::ticks();
    while (ns < 1000) {
      arch::cpu_relax();
      ns = arch::ticks_to_ns(arch::ticks() - start);
    }
  }
  EXPECT_GE(ns, 1000);
}

}  // namespace
}  // namespace gstack::rt
