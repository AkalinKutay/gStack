#include "common/buffer/spsc_ring.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <random>
#include <span>
#include <thread>

#include "common/rt/guard.h"
#include "common/types.h"

namespace gstack {
namespace {

// Reference: the same interface with a mutex and a deque.
template <class T, size_t N>
class LockedRing {
 public:
  bool try_push(const T& value) {
    const std::scoped_lock lock(mutex_);
    if (items_.size() == N) {
      return false;
    }
    items_.push_back(value);
    return true;
  }
  std::optional<T> try_pop() {
    const std::scoped_lock lock(mutex_);
    if (items_.empty()) {
      return std::nullopt;
    }
    const T value = items_.front();
    items_.pop_front();
    return value;
  }
  size_t size() {
    const std::scoped_lock lock(mutex_);
    return items_.size();
  }

 private:
  std::mutex mutex_;
  std::deque<T> items_;
};

template <size_t N>
void compare_with_locked_ring(uint64_t seed) {
  SCOPED_TRACE(testing::Message() << "N = " << N << ", seed " << seed);
  std::mt19937_64 random(seed);
  auto ring = std::make_unique<SpscRing<uint64_t, N>>();
  LockedRing<uint64_t, N> model;
  unsigned push_percent = 50;
  for (int step = 0; step < 50'000; ++step) {
    if (step % 1000 == 0) {  // phases that fill, drain and hover
      push_percent = std::array{20U, 50U, 80U}[random() % 3];
    }
    if (random() % 100 < push_percent) {
      const uint64_t value = random();
      ASSERT_EQ(ring->try_push(value), model.try_push(value)) << "step " << step;
    } else {
      uint64_t value = 0;
      const std::optional<uint64_t> expected = model.try_pop();
      ASSERT_EQ(ring->try_pop(value), expected.has_value()) << "step " << step;
      ASSERT_EQ(value, expected.value_or(0)) << "step " << step;
    }
    if (random() % 4 == 0) {
      ASSERT_EQ(ring->size(), model.size()) << "step " << step;
      ASSERT_EQ(ring->free_slots(), N - model.size()) << "step " << step;
    }
  }
}

TEST(SpscRing, MatchesLockedRingStepByStep) {
  for (uint64_t seed = 1; seed <= 4; ++seed) {
    compare_with_locked_ring<1>(seed);
    compare_with_locked_ring<2>(seed);
    compare_with_locked_ring<8>(seed);
    compare_with_locked_ring<512>(seed);
  }
}

// Rings live on the heap: g++ 11 misaligns over-aligned locals under ASan's
// detect_stack_use_after_return.
TEST(SpscRing, AllSlotsAreUsable) {
  const auto owned = std::make_unique<SpscRing<int, 4>>();
  auto& ring = *owned;
  EXPECT_EQ(ring.free_slots(), 4U);
  EXPECT_EQ(ring.size(), 0U);
  for (int i = 0; i < 4; ++i) {
    EXPECT_TRUE(ring.try_push(i));
  }
  EXPECT_FALSE(ring.try_push(4));
  EXPECT_EQ(ring.free_slots(), 0U);
  EXPECT_EQ(ring.size(), 4U);
  int value = -1;
  for (int i = 0; i < 4; ++i) {
    ASSERT_TRUE(ring.try_pop(value));
    EXPECT_EQ(value, i);
  }
  EXPECT_FALSE(ring.try_pop(value));
  EXPECT_EQ(value, 3) << "a failed pop must not touch the output";
  EXPECT_EQ(ring.free_slots(), 4U);
}

// Messages are StaticVectors with unused elements; types without default constructor are allowed.
TEST(SpscRing, APeekLeavesTheItem) {
  SpscRing<uint64_t, 2> ring;
  uint64_t value = 7;
  EXPECT_FALSE(ring.try_peek(value));
  EXPECT_EQ(value, 7U);
  ASSERT_TRUE(ring.try_push(1));
  ASSERT_TRUE(ring.try_push(2));
  for (int i = 0; i < 2; ++i) {
    ASSERT_TRUE(ring.try_peek(value));
    EXPECT_EQ(value, 1U);
  }
  EXPECT_EQ(ring.free_slots(), 0U);
  ASSERT_TRUE(ring.try_pop(value));
  EXPECT_EQ(value, 1U);
  EXPECT_EQ(ring.free_slots(), 1U);
  ASSERT_TRUE(ring.try_peek(value));
  EXPECT_EQ(value, 2U);
}

TEST(SpscRing, CarriesMessages) {
  struct Message {
    explicit Message(uint32_t id) noexcept : slot(id) {}
    uint32_t slot;
    StaticVector<uint16_t, 100> pdus;
  };
  const auto owned = std::make_unique<SpscRing<Message, 2>>();
  auto& ring = *owned;
  Message sent(7);
  sent.pdus.push_back(11);
  sent.pdus.push_back(12);
  ASSERT_TRUE(ring.try_push(sent));
  Message received(0);
  ASSERT_TRUE(ring.try_pop(received));
  EXPECT_EQ(received.slot, 7U);
  ASSERT_EQ(received.pdus.size(), 2U);
  EXPECT_EQ(received.pdus[0], 11);
  EXPECT_EQ(received.pdus[1], 12);
}

// The bytes of the ring that hold this octet.
template <class Ring>
size_t count_octets(const Ring& ring, std::byte octet) {
  const std::span<const std::byte> memory = std::as_bytes(std::span(&ring, 1));
  return static_cast<size_t>(std::count(memory.begin(), memory.end(), octet));
}

// Keys go through rings; they must not stay there until the slot is used again.
TEST(SpscRing, AWipedPopLeavesNothingInTheSlot) {
  using Message = std::array<uint8_t, 150>;
  constexpr uint8_t kSecret = 0xA5;
  const auto owned = std::make_unique<SpscRing<Message, 4>>();
  auto& ring = *owned;
  Message secret;
  secret.fill(kSecret);
  Message received{};
  EXPECT_FALSE(ring.try_pop_wiped(received));
  for (int round = 0; round < 10; ++round) {
    ASSERT_TRUE(ring.try_push(secret));
    ASSERT_TRUE(ring.try_push(secret));
    ASSERT_EQ(count_octets(ring, std::byte{kSecret}), 300U);
    ASSERT_TRUE(ring.try_pop_wiped(received));
    EXPECT_EQ(received, secret);
    EXPECT_EQ(count_octets(ring, std::byte{kSecret}), 150U) << "of the message that is still there";
    ASSERT_TRUE(ring.try_pop_wiped(received));
    EXPECT_EQ(count_octets(ring, std::byte{kSecret}), 0U);
    EXPECT_EQ(ring.size(), 0U);
    EXPECT_EQ(ring.free_slots(), 4U);
  }
}

// The producer's index, the consumer's index and the slots start on lines of their own.
TEST(SpscRing, SeparatesTheTwoSides) {
  using Ring = SpscRing<uint8_t, 8>;
  EXPECT_EQ(alignof(Ring), kCacheLine);
  EXPECT_EQ(sizeof(Ring), 3 * kCacheLine);
}

// Untouched slots would cost a page fault in the first push of a real-time thread.
TEST(SpscRing, TouchesItsMemoryAtConstruction) {
  using Ring = SpscRing<uint64_t, 64>;
  AlignedVector<std::byte> memory(sizeof(Ring), std::byte{0xFF});
  const auto* const ring = new (memory.data()) Ring;
  std::atomic_signal_fence(std::memory_order_seq_cst);
  EXPECT_EQ(std::count(memory.end() - 64 * sizeof(uint64_t), memory.end(), std::byte{0}),
            64 * sizeof(uint64_t));
  EXPECT_EQ(static_cast<const void*>(ring), memory.data());
}

template <size_t N, class Item, class Make, class Check>
void stream(uint64_t count, Make make, Check check) {
  auto ring = std::make_unique<SpscRing<Item, N>>();
  std::thread producer([&] {
    const rt::RtScope scope;
    for (uint64_t i = 0; i < count; ++i) {
      const Item item = make(i);
      while (!ring->try_push(item)) {
        std::this_thread::yield();
      }
    }
  });
  Item item{};
  uint64_t received = 0;
  {
    const rt::RtScope scope;
    for (bool good = true; good && received < count; received += good ? 1U : 0U) {
      while (!ring->try_pop(item)) {
        std::this_thread::yield();
      }
      good = check(item, received);
    }
  }
  EXPECT_EQ(received, count) << "this item is wrong";
  while (ring->try_pop(item)) {  // lets the producer finish after a failure
  }
  producer.join();
  EXPECT_EQ(ring->size(), 0U);
}

TEST(SpscRing, KeepsOrderBetweenThreads) {
  const auto same = [](uint64_t item, uint64_t i) { return item == i; };
  const auto identity = [](uint64_t i) { return i; };
  stream<1, uint64_t>(50'000, identity, same);
  stream<2, uint64_t>(200'000, identity, same);
  stream<512, uint64_t>(1'000'000, identity, same);
}

TEST(SpscRing, ItemsArriveComplete) {
  using Item = std::array<uint64_t, 40>;
  stream<4, Item>(
      200'000,
      [](uint64_t i) {
        Item item;
        item.fill(i);
        return item;
      },
      [](const Item& item, uint64_t i) {
        return std::all_of(item.begin(), item.end(), [i](uint64_t word) { return word == i; });
      });
}

// Both sides rely on the counts alone.
TEST(SpscRing, CountsHoldBetweenThreads) {
  constexpr uint64_t kCount = 300'000;
  const auto owned = std::make_unique<SpscRing<uint64_t, 16>>();
  auto& ring = *owned;
  std::thread producer([&] {
    const rt::RtScope scope;
    for (uint64_t next = 0; next < kCount;) {
      const uint64_t burst = std::min<uint64_t>(ring.free_slots(), kCount - next);
      for (uint64_t i = 0; i < burst; ++i) {
        GSTACK_ASSERT(ring.try_push(next++));
      }
      if (burst == 0) {
        std::this_thread::yield();
      }
    }
  });
  {
    const rt::RtScope scope;
    for (uint64_t next = 0; next < kCount;) {
      const size_t available = ring.size();
      for (size_t i = 0; i < available; ++i) {
        uint64_t value = 0;
        GSTACK_ASSERT(ring.try_pop(value));
        GSTACK_ASSERT(value == next++);
      }
      if (available == 0) {
        std::this_thread::yield();
      }
    }
  }
  producer.join();
}

}  // namespace
}  // namespace gstack
