#include "common/buffer/pool.h"

#include <gtest/gtest.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <numeric>
#include <random>
#include <span>
#include <thread>
#include <utility>
#include <vector>

#include "common/buffer/buffer_ptr.h"
#include "common/buffer/detail/block_protocol.h"
#include "common/buffer/detail/sync.h"
#include "common/buffer/spsc_ring.h"
#include "common/rt/guard.h"
#include "common/types.h"
#include "tests/common/rt_guard/require.h"

// For all files of common_buffer_test.
GSTACK_REQUIRE_RT_GUARD();

namespace gstack {
namespace {

struct Pool {
  Pool(uint32_t block_bytes, uint32_t count)
      : memory(BufferPool::required_bytes(block_bytes, count)),
        pool(std::move(BufferPool::create("test", block_bytes, count, memory).value())) {}
  BufferPool* operator->() const { return pool.get(); }

  AlignedVector<std::byte> memory;
  std::unique_ptr<BufferPool> pool;
};

Pool owned_pool(uint32_t block_bytes, uint32_t count) {
  Pool pool(block_bytes, count);
  pool->bind_owner();
  return pool;
}

BufferBlock* block_of(BufferPtr& ptr) {
  const BufferRef ref = ptr.release();
  ptr = BufferPtr::adopt(ref);
  return ref.block;
}

// Runs functions on a second thread, one at a time, and waits for them.
class OtherThread {
 public:
  OtherThread() : thread_([this] { loop(); }) {}
  ~OtherThread() {
    run(nullptr);
    thread_.join();
  }
  void run(std::function<void()> work) {
    std::unique_lock lock(mutex_);
    work_ = std::move(work);
    pending_ = true;
    changed_.notify_all();
    changed_.wait(lock, [this] { return !pending_; });
  }

 private:
  void loop() {
    std::unique_lock lock(mutex_);
    for (bool stop = false; !stop;) {
      changed_.wait(lock, [this] { return pending_; });
      stop = work_ == nullptr;
      if (!stop) {
        work_();
        work_ = nullptr;
      }
      pending_ = false;
      changed_.notify_all();
    }
  }

  std::mutex mutex_;
  std::condition_variable changed_;
  std::function<void()> work_;
  bool pending_ = false;
  std::thread thread_;
};

TEST(BufferPool, SizesIncludeHeadersAndPadding) {
  EXPECT_EQ(BufferPool::required_bytes(2304, 16384), size_t{16384} * (64 + 2304));
  EXPECT_EQ(BufferPool::required_bytes(1, 1), 128U);
  EXPECT_EQ(BufferPool::required_bytes(64, 3), 3U * 128);
  EXPECT_EQ(BufferPool::required_bytes(65, 3), 3U * 192);
  constexpr uint32_t kMax = std::numeric_limits<uint32_t>::max();
  EXPECT_EQ(BufferPool::required_bytes(kMax, kMax), std::numeric_limits<size_t>::max());
}

TEST(BufferPool, CreateRejectsUnusableMemory) {
  AlignedVector<std::byte> memory(BufferPool::required_bytes(100, 4));
  const std::span<std::byte> all(memory);
  EXPECT_TRUE(BufferPool::create("exact", 100, 4, all));
  const auto code = [](const auto& result) {
    return result ? Errc::internal : result.error().code;
  };
  EXPECT_EQ(code(BufferPool::create("small", 100, 4, all.first(all.size() - 1))),
            Errc::invalid_argument);
  EXPECT_EQ(code(BufferPool::create("shifted", 100, 3, all.subspan(8))), Errc::invalid_argument);
  EXPECT_EQ(code(BufferPool::create("none", 100, 0, all)), Errc::invalid_argument);
  EXPECT_EQ(code(BufferPool::create("empty", 0, 4, all)), Errc::invalid_argument);
  constexpr uint32_t kMax = std::numeric_limits<uint32_t>::max();
  EXPECT_EQ(code(BufferPool::create("huge", kMax, kMax, all)), Errc::invalid_argument);
}

// Blocks lie inside the region, do not overlap, and payload never shares a line with a header.
TEST(BufferPool, BlocksAreSeparate) {
  constexpr uint32_t kCount = 7;
  constexpr uint32_t kBytes = 100;
  const Pool pool = owned_pool(kBytes, kCount);
  EXPECT_EQ(pool->memory().data(), pool.memory.data());
  EXPECT_EQ(pool->memory().size(), pool.memory.size());
  std::vector<BufferPtr> held;
  std::map<uintptr_t, uintptr_t> ranges;
  for (uint32_t i = 0; i < kCount; ++i) {
    held.push_back(pool->try_acquire());
    ASSERT_TRUE(held.back());
    const std::span<uint8_t> bytes = held.back().bytes();
    ASSERT_EQ(bytes.size(), kBytes);
    const auto payload = reinterpret_cast<uintptr_t>(bytes.data());
    const auto header = reinterpret_cast<uintptr_t>(block_of(held.back()));
    EXPECT_EQ(payload % kCacheLine, 0U);
    EXPECT_EQ(header + kCacheLine, payload);
    ranges[header] = payload + kBytes;
    std::fill(bytes.begin(), bytes.end(), static_cast<uint8_t>(i));
  }
  EXPECT_EQ(ranges.size(), kCount);
  EXPECT_EQ(static_cast<const void*>(block_of(held[0])), pool.memory.data()) << "lowest first";
  auto end = reinterpret_cast<uintptr_t>(pool.memory.data());
  for (const auto& [from, to] : ranges) {
    EXPECT_GE(from, end);
    end = to;
  }
  EXPECT_LE(end, reinterpret_cast<uintptr_t>(pool.memory.data() + pool.memory.size()));
  for (uint32_t i = 0; i < kCount; ++i) {
    const std::span<uint8_t> bytes = held[i].bytes();
    EXPECT_EQ(std::count(bytes.begin(), bytes.end(), i), kBytes);
  }
}

TEST(BufferPool, EmptyPoolGivesEmptyPointer) {
  const Pool pool = owned_pool(16, 2);
  BufferPtr a = pool->try_acquire();
  BufferPtr b = pool->try_acquire();
  EXPECT_FALSE(pool->try_acquire());
  EXPECT_FALSE(pool->try_acquire());
  a.reset();
  EXPECT_FALSE(a);
  EXPECT_TRUE(pool->try_acquire());  // returned by the owner itself
  OtherThread other;
  other.run([&] { b.reset(); });
  a = pool->try_acquire();
  b = pool->try_acquire();
  EXPECT_TRUE(a);
  EXPECT_TRUE(b) << "block returned by another thread";
  EXPECT_FALSE(pool->try_acquire());
}

// The owner's returns bypass the shared stack, so it gets the block back that is still cached.
TEST(BufferPool, OwnerReusesItsLastBlock) {
  const Pool pool = owned_pool(16, 3);
  BufferPtr ptr = pool->try_acquire();
  const BufferBlock* const block = block_of(ptr);
  ptr.reset();
  ptr = pool->try_acquire();
  EXPECT_EQ(block_of(ptr), block);
}

// The owner's list and the stack that all other threads write to are on different lines.
TEST(BufferPool, SeparatesOwnerAndReturners) {
  using Lists = detail::FreeBlocks<BufferBlock, detail::StdSync>;
  EXPECT_EQ(alignof(Lists), kCacheLine);
  EXPECT_EQ(sizeof(Lists), 2 * kCacheLine);
}

TEST(BufferPtr, WindowMovesWithTheRight) {
  const Pool pool = owned_pool(256, 1);
  BufferPtr ptr = pool->try_acquire();
  std::iota(ptr.bytes().begin(), ptr.bytes().end(), uint8_t{0});
  ptr.set_window(128, 100);
  BufferPtr moved(std::move(ptr));
  EXPECT_FALSE(ptr);  // NOLINT(bugprone-use-after-move): the empty state is specified
  ASSERT_EQ(moved.bytes().size(), 100U);
  EXPECT_EQ(moved.bytes()[0], 128);
  BufferPtr second = BufferPtr::adopt(moved.share());
  moved.set_window(0, 256);  // absolute, and only for this right
  EXPECT_EQ(moved.bytes()[0], 0);
  EXPECT_EQ(second.bytes()[0], 128);
  moved.reset();
  EXPECT_FALSE(pool->try_acquire()) << "the second right still holds the block";
  second = BufferPtr();
  EXPECT_TRUE(pool->try_acquire());
}

// Looking at the place of the window takes no right and gives none away.
TEST(BufferPtr, TellsWhereItsWindowLies) {
  const Pool pool = owned_pool(256, 1);
  BufferPtr ptr = pool->try_acquire();
  EXPECT_EQ(ptr.offset(), 0U);
  ASSERT_NE(ptr.block(), nullptr);
  EXPECT_EQ(ptr.block()->capacity, 256U);
  EXPECT_EQ(ptr.block()->pool, pool.pool.get());
  ptr.set_window(128, 100);
  EXPECT_EQ(ptr.offset(), 128U);
  const BufferPtr second = BufferPtr::adopt(ptr.share());
  EXPECT_EQ(second.block(), ptr.block());
  EXPECT_EQ(second.offset(), 128U);
  EXPECT_EQ(ptr.block()->refs.load(), 2U);
  EXPECT_EQ(BufferPtr().block(), nullptr);
}

// Every operation on blocks belongs to the real-time path (platform.md 8.2).
TEST(BufferPool, KeepsTheRealTimeRules) {
  const Pool pool = owned_pool(256, 2);
  OtherThread other;
  size_t sum = 0;
  BufferRef returned{};
  {
    const rt::RtScope scope;
    BufferPtr ptr = pool->try_acquire();
    returned = pool->try_acquire().release();
    sum += pool->try_acquire() ? 1U : 0U;  // empty pool
    ptr.set_window(16, 64);
    BufferPtr second = BufferPtr::adopt(ptr.share());
    BufferView view(second, 8, 32);
    const BufferView part = view.subview(4, 4);
    view = part;
    second = std::move(ptr);
    sum += second.bytes().size() + view.bytes().size();
  }
  other.run([&] {
    const rt::RtScope scope;
    BufferPtr::adopt(returned).reset();
  });
  EXPECT_EQ(sum, 68U);
}

TEST(BufferPtr, EmptyRightsAreHarmless) {
  BufferPtr empty;
  empty.reset();
  BufferPtr adopted = BufferPtr::adopt(empty.release());
  EXPECT_FALSE(adopted);
  adopted = std::move(empty);
  EXPECT_FALSE(adopted);
}

TEST(BufferView, HoldsTheBlock) {
  const Pool pool = owned_pool(256, 1);
  BufferPtr ptr = pool->try_acquire();
  std::iota(ptr.bytes().begin(), ptr.bytes().end(), uint8_t{0});
  ptr.set_window(10, 200);
  std::unique_ptr<BufferView> part;
  {
    const BufferView view(ptr, 5, 50);
    EXPECT_EQ(view.bytes()[0], 15);
    EXPECT_EQ(view.bytes().size(), 50U);
    part = std::make_unique<BufferView>(view.subview(20, 30));
  }
  ptr.reset();
  EXPECT_FALSE(pool->try_acquire());
  EXPECT_EQ(part->bytes()[0], 35);
  EXPECT_EQ(part->bytes().size(), 30U);
  BufferView copy(*part);
  const BufferView& self = copy;
  copy = self;
  part.reset();
  EXPECT_EQ(copy.bytes()[0], 35);
  EXPECT_FALSE(pool->try_acquire());
}

// The only right must not be dropped on the way, or the block would be free and in use at once.
TEST(BufferView, SelfAssignmentKeepsTheLastRight) {
  const Pool pool = owned_pool(16, 1);
  BufferView view(pool->try_acquire(), 0, 16);
  view.bytes()[0] = 42;
  const BufferView& self = view;
  view = self;
  EXPECT_FALSE(pool->try_acquire()) << "the block is still held";
  EXPECT_EQ(view.bytes()[0], 42);
}

TEST(BufferView, AssignmentDropsTheOldBlock) {
  const Pool pool = owned_pool(16, 2);
  BufferView first(pool->try_acquire(), 0, 16);
  const BufferView second(pool->try_acquire(), 4, 8);
  EXPECT_FALSE(pool->try_acquire());
  first = second;
  EXPECT_EQ(first.bytes().data(), second.bytes().data());
  EXPECT_TRUE(pool->try_acquire());
}

TEST(BufferView, SharesItsWindowAndARight) {
  const Pool pool = owned_pool(256, 1);
  BufferPtr ptr = pool->try_acquire();
  BufferBlock* const block = block_of(ptr);
  std::iota(ptr.bytes().begin(), ptr.bytes().end(), uint8_t{0});
  ptr.set_window(10, 200);
  BufferRef first{};
  BufferRef second{};
  {
    const BufferView view(ptr, 5, 50);
    const BufferView part = view.subview(20, 30);
    ptr.reset();
    first = view.share();
    second = part.share();
    EXPECT_EQ(block->refs.load(), 4U);
    EXPECT_EQ(view.bytes()[0], 15) << "the view keeps its own right";
  }
  EXPECT_EQ(first.block, block);
  EXPECT_EQ(first.offset, 15U);
  EXPECT_EQ(first.len, 50U);
  EXPECT_EQ(second.block, block);
  EXPECT_EQ(second.offset, 35U);
  EXPECT_EQ(second.len, 30U);

  OtherThread one;
  OtherThread two;
  EXPECT_FALSE(pool->try_acquire());
  one.run([&] { EXPECT_EQ(BufferPtr::adopt(first).bytes()[0], 15); });
  EXPECT_FALSE(pool->try_acquire()) << "the second right still holds the block";
  two.run([&] { EXPECT_EQ(BufferPtr::adopt(second).bytes()[0], 35); });
  ptr = pool->try_acquire();
  EXPECT_TRUE(ptr);
  EXPECT_FALSE(pool->try_acquire()) << "the block came back more than once";
}

// Two threads race for the last right of every block, and both rights come from views. The owner
// overwrites each block it gets back: one that is free too early shows up as a wrong payload.
TEST(BufferView, SharedRightsReturnEveryBlockOnce) {
  constexpr uint64_t kRounds = 50'000;
  constexpr uint32_t kCount = 8;
  constexpr uint32_t kHalf = 32;
  const Pool pool = owned_pool(2 * kHalf, kCount);
  const auto owned_rings = std::make_unique<std::array<SpscRing<BufferRef, 16>, 2>>();
  auto& rings = *owned_rings;
  std::atomic<uint64_t> wrong{0};
  const auto content = [](uint64_t round, size_t half) {
    return static_cast<uint8_t>(2 * round + half);
  };
  std::vector<std::thread> receivers;
  receivers.reserve(rings.size());
  for (size_t half = 0; half < rings.size(); ++half) {
    receivers.emplace_back([&, half] {
      const rt::RtScope scope;
      for (uint64_t round = 0; round < kRounds; ++round) {
        BufferRef ref{};
        while (!rings[half].try_pop(ref)) {
          std::this_thread::yield();
        }
        const BufferPtr ptr = BufferPtr::adopt(ref);
        const std::span<const uint8_t> bytes = ptr.bytes();
        if (std::count(bytes.begin(), bytes.end(), content(round, half)) != kHalf) {
          wrong.fetch_add(1, std::memory_order_relaxed);
        }
      }
    });
  }
  {
    const rt::RtScope scope;
    for (uint64_t round = 0; round < kRounds; ++round) {
      BufferPtr ptr = pool->try_acquire();
      while (!ptr) {
        std::this_thread::yield();
        ptr = pool->try_acquire();
      }
      std::array<BufferRef, 2> refs{};
      for (size_t half = 0; half < refs.size(); ++half) {
        const BufferView view(ptr, static_cast<uint32_t>(half) * kHalf, kHalf);
        const std::span<uint8_t> bytes = view.bytes();
        std::fill(bytes.begin(), bytes.end(), content(round, half));
        refs[half] = view.share();
      }
      ptr.reset();  // before the hand-over, so that the last right always ends on a receiver
      for (size_t half = 0; half < refs.size(); ++half) {
        while (!rings[half].try_push(refs[half])) {
          std::this_thread::yield();
        }
      }
    }
  }
  for (std::thread& receiver : receivers) {
    receiver.join();
  }
  EXPECT_EQ(wrong.load(), 0U);
  std::vector<BufferPtr> all;
  for (uint32_t i = 0; i < kCount; ++i) {
    all.push_back(pool->try_acquire());
    EXPECT_TRUE(all.back()) << "block " << i << " is missing";
  }
  EXPECT_FALSE(pool->try_acquire()) << "a block came back more than once";
}

// Reference for the counts and contents: every operation again on plain data under one lock.
class LockedPoolModel {
 public:
  struct Entry {
    uint32_t refs = 0;
    std::vector<uint8_t> payload;
  };
  explicit LockedPoolModel(uint32_t count) : free_(count) {}

  bool acquire(BufferBlock* block, std::vector<uint8_t> payload) {
    const std::scoped_lock lock(mutex_);
    if (free_ == 0 || live_.contains(block)) {
      return false;
    }
    --free_;
    live_[block] = {1, std::move(payload)};
    return true;
  }
  void add(BufferBlock* block) {
    const std::scoped_lock lock(mutex_);
    ++live_.at(block).refs;
  }
  void drop(BufferBlock* block) {
    const std::scoped_lock lock(mutex_);
    if (--live_.at(block).refs == 0) {
      live_.erase(block);
      ++free_;
    }
  }
  uint32_t free_blocks() {
    const std::scoped_lock lock(mutex_);
    return free_;
  }
  bool matches(BufferBlock* block, std::span<const uint8_t> window) {
    const std::scoped_lock lock(mutex_);
    const Entry& entry = live_.at(block);
    const auto offset = static_cast<size_t>(window.data() - block->data());
    return entry.refs == block->refs.load() && offset + window.size() <= entry.payload.size() &&
           std::equal(window.begin(), window.end(),
                      entry.payload.begin() + static_cast<ptrdiff_t>(offset));
  }

 private:
  std::mutex mutex_;
  uint32_t free_;
  std::map<BufferBlock*, Entry> live_;
};

void compare_with_locked_model(uint64_t seed) {
  SCOPED_TRACE(testing::Message() << "seed " << seed);
  constexpr uint32_t kCount = 6;
  constexpr uint32_t kBytes = 90;
  struct Pointer {
    BufferPtr ptr;
    BufferBlock* block;
  };
  struct View {
    BufferView view;
    BufferBlock* block;
  };
  const Pool pool = owned_pool(kBytes, kCount);
  LockedPoolModel model(kCount);
  OtherThread other;
  std::mt19937_64 random(seed);
  std::vector<Pointer> pointers;
  std::vector<BufferRef> in_flight;
  std::vector<View> views;
  const auto below = [&](size_t n) { return static_cast<uint32_t>(random() % n); };
  // Half of the rights end on another thread, so blocks come back through both paths.
  const auto anywhere = [&](const std::function<void()>& work) {
    if (below(2) == 0) {
      other.run(work);
    } else {
      work();
    }
  };
  const auto part = [&](size_t len) {
    const uint32_t offset = below(len + 1);
    return std::pair{offset, below(len - offset + 1)};
  };
  // Order of the remaining elements does not matter.
  const auto take_out = [&](auto& from) {
    std::swap(from[below(from.size())], from.back());
    auto element = std::move(from.back());
    from.pop_back();
    return element;
  };

  for (int step = 0; step < 20'000; ++step) {
    switch (below(9)) {
      case 0:
      case 1: {
        BufferPtr ptr = pool->try_acquire();
        ASSERT_EQ(static_cast<bool>(ptr), model.free_blocks() != 0) << "step " << step;
        if (ptr) {
          std::vector<uint8_t> payload(kBytes);
          std::generate(payload.begin(), payload.end(),
                        [&] { return static_cast<uint8_t>(random()); });
          std::copy(payload.begin(), payload.end(), ptr.bytes().begin());
          BufferBlock* const block = block_of(ptr);
          ASSERT_TRUE(model.acquire(block, std::move(payload))) << "block in use, step " << step;
          pointers.push_back({std::move(ptr), block});
        }
        break;
      }
      case 2:
        if (!pointers.empty()) {
          const Pointer& p = pointers[below(pointers.size())];
          in_flight.push_back(p.ptr.share());
          model.add(p.block);
        }
        break;
      case 3:
        if (!pointers.empty()) {
          in_flight.push_back(take_out(pointers).ptr.release());
        }
        break;
      case 4:
        if (!in_flight.empty()) {
          const BufferRef ref = take_out(in_flight);
          pointers.push_back({BufferPtr::adopt(ref), ref.block});
        }
        break;
      case 5:
        if (!pointers.empty()) {
          Pointer p = take_out(pointers);
          anywhere([&] { p.ptr.reset(); });
          model.drop(p.block);
        }
        break;
      case 6:
        if (!pointers.empty()) {
          Pointer& p = pointers[below(pointers.size())];
          const auto [offset, len] = part(kBytes);
          p.ptr.set_window(offset, len);
        }
        break;
      case 7:
        if (!pointers.empty() && views.size() < 20) {
          const Pointer& p = pointers[below(pointers.size())];
          const auto [offset, len] = part(p.ptr.bytes().size());
          views.push_back({BufferView(p.ptr, offset, len), p.block});
          model.add(p.block);
          const View& last = views.back();
          const auto [sub_offset, sub_len] = part(len);
          views.push_back({last.view.subview(sub_offset, sub_len), p.block});
          model.add(p.block);
        }
        break;
      default:
        if (!views.empty()) {
          BufferBlock* block = nullptr;
          {
            auto last = std::make_unique<View>(take_out(views));
            block = last->block;
            anywhere([&] { last.reset(); });
          }
          model.drop(block);
        }
        break;
    }
    for (const Pointer& p : pointers) {
      ASSERT_TRUE(model.matches(p.block, p.ptr.bytes())) << "step " << step;
    }
    for (const View& v : views) {
      ASSERT_TRUE(model.matches(v.block, v.view.bytes())) << "step " << step;
    }
  }
  for (const BufferRef& ref : in_flight) {
    pointers.push_back({BufferPtr::adopt(ref), ref.block});
  }
}

TEST(BufferPool, MatchesLockedModelStepByStep) {
  for (uint64_t seed = 1; seed <= 5; ++seed) {
    compare_with_locked_model(seed);
  }
}

// One owner, four threads that read, check and return blocks. The owner overwrites every block it
// gets back: a block that is free too early shows up as a wrong payload.
TEST(BufferPool, SurvivesConcurrentReturns) {
  constexpr size_t kReturners = 4;
  constexpr uint64_t kBlocks = 200'000;
  constexpr uint32_t kWords = 16;
  Pool pool(kWords * sizeof(uint64_t), 64);
  const auto owned_rings = std::make_unique<std::array<SpscRing<BufferRef, 16>, kReturners>>();
  auto& rings = *owned_rings;
  std::atomic<bool> done{false};
  std::atomic<uint64_t> received{0};
  std::atomic<uint64_t> wrong{0};
  const auto check = [&](const BufferPtr& ptr) {
    std::array<uint64_t, kWords> words{};
    std::memcpy(words.data(), ptr.bytes().data(), sizeof(words));
    if (std::any_of(words.begin(), words.end(), [&](uint64_t w) { return w != words[0]; })) {
      wrong.fetch_add(1, std::memory_order_relaxed);
    }
  };
  std::vector<std::thread> returners;
  returners.reserve(kReturners);
  for (auto& ring : rings) {
    returners.emplace_back([&] {
      const rt::RtScope scope;
      BufferRef ref{};
      while (true) {
        const bool last = done.load(std::memory_order_acquire);
        if (ring.try_pop(ref)) {
          const BufferPtr ptr = BufferPtr::adopt(ref);
          check(ptr);
          received.fetch_add(1, std::memory_order_relaxed);
        } else if (last) {
          return;
        } else {
          std::this_thread::yield();
        }
      }
    });
  }
  uint64_t sent = 0;
  std::thread owner([&] {
    const rt::RtScope scope;
    pool->bind_owner();
    for (uint64_t i = 0; i < kBlocks; ++i) {
      BufferPtr ptr = pool->try_acquire();
      while (!ptr) {
        std::this_thread::yield();
        ptr = pool->try_acquire();
      }
      std::array<uint64_t, kWords> words{};
      words.fill(i);
      std::memcpy(ptr.bytes().data(), words.data(), sizeof(words));
      // Every block goes to two threads; one of the three holders is the last.
      for (size_t r = i % kReturners, n = 0; n < 2; ++n, r = (r + 1) % kReturners) {
        const BufferRef ref = ptr.share();
        if (rings[r].try_push(ref)) {
          ++sent;
        } else {
          BufferPtr::adopt(ref).reset();
        }
      }
      check(ptr);
    }
    done.store(true, std::memory_order_release);
  });
  owner.join();
  for (std::thread& returner : returners) {
    returner.join();
  }
  EXPECT_EQ(wrong.load(), 0U);
  EXPECT_EQ(received.load(), sent);
  EXPECT_GT(sent, 0U);
}  // the pool's destructor checks that all 64 blocks came back

using BufferDeathTest = testing::Test;

TEST(BufferDeathTest, MissingBlockIsFatal) {
  EXPECT_DEATH(
      {
        const Pool pool = owned_pool(16, 3);
        const BufferRef leaked = pool->try_acquire().release();
        static_cast<void>(leaked);
      },
      "buffer pool test destroyed with 2 of 3 blocks");
}

TEST(BufferDeathTest, DroppingTwiceIsFatal) {
  EXPECT_DEATH(
      {
        const Pool pool = owned_pool(16, 2);
        const BufferRef ref = pool->try_acquire().release();
        BufferPtr::adopt(ref).reset();
        BufferPtr::adopt(ref).reset();
      },
      GSTACK_BUFFER_CHECK ? "right was dropped" : "right dropped twice");
}

// give_back() is public: a block that is returned twice makes a cycle in the free list.
TEST(BufferDeathTest, ReturningTwiceIsFatal) {
  EXPECT_DEATH(
      {
        alarm(60);  // an endless walk through the cycle is a failure, not a hanging test
        const Pool pool = owned_pool(16, 2);
        BufferBlock* const block = pool->try_acquire().release().block;
        pool->give_back(block);
        pool->give_back(block);
      },
      "buffer pool test destroyed with 3 of 2 blocks");
}

TEST(BufferDeathTest, BlocksReturnToTheirPool) {
  EXPECT_DEATH(
      {
        const Pool pool = owned_pool(16, 1);
        const Pool other = owned_pool(16, 1);
        other->give_back(pool->try_acquire().release().block);
      },
      "block->pool == this");
}

// The system gives the pthread_t and the stack of an ended thread to the next one.
TEST(BufferDeathTest, NewThreadDoesNotInheritOwnership) {
  EXPECT_DEATH(
      {
        const Pool pool(16, 2);
        std::thread([&] { pool->bind_owner(); }).join();
        std::thread([&] { static_cast<void>(pool->try_acquire()); }).join();
      },
      "owner_");
}

TEST(BufferDeathTest, OnlyTheOwnerAcquires) {
  EXPECT_DEATH(
      {
        const Pool pool = owned_pool(16, 2);
        std::thread([&] { static_cast<void>(pool->try_acquire()); }).join();
      },
      "owner_");
  EXPECT_DEATH(
      {
        const Pool pool(16, 2);
        static_cast<void>(pool->try_acquire());
      },
      "owner_");
  EXPECT_DEATH(
      {
        const Pool pool = owned_pool(16, 2);
        pool->bind_owner();
      },
      "called twice");
}

TEST(BufferDeathTest, WindowsStayInside) {
  const Pool pool = owned_pool(100, 1);
  BufferPtr ptr = pool->try_acquire();
  constexpr uint32_t kMax = std::numeric_limits<uint32_t>::max();
  EXPECT_DEATH(ptr.set_window(0, 101), "capacity");
  EXPECT_DEATH(ptr.set_window(101, 0), "capacity");
  EXPECT_DEATH(ptr.set_window(50, kMax), "capacity");
  ptr.set_window(10, 50);
  EXPECT_DEATH(BufferView(ptr, 1, 50), "ref.len");
  EXPECT_DEATH(BufferView(ptr, kMax, 1), "ref.len");
  const BufferView view(ptr, 10, 40);
  EXPECT_DEATH(static_cast<void>(view.subview(0, 41)), "ref.len");
}

TEST(BufferDeathTest, EmptyPointerHasNothingToShare) {
  const BufferPtr empty;
  EXPECT_DEATH(static_cast<void>(empty.share()), "nullptr");
  EXPECT_DEATH(static_cast<void>(empty.bytes()), "nullptr");
}

#if GSTACK_BUFFER_CHECK
// Each statement ends without destructors: only the call under test may find the stale right.
template <class Use>
void use_and_exit(Use use) {
  static_cast<void>(use());
  std::_Exit(0);
}

// platform.md 4.1: a stale right is found even after the block has a new holder.
TEST(BufferDeathTest, StaleRightsAreFatal) {
  const Pool pool = owned_pool(16, 1);
  BufferPtr first = pool->try_acquire();
  const BufferRef stale = first.release();
  BufferPtr::adopt(stale).reset();
  EXPECT_DEATH(use_and_exit([&] { return BufferPtr::adopt(stale).release(); }), "right was dropped")
      << "block is free";
  const BufferPtr next = pool->try_acquire();
  EXPECT_DEATH(use_and_exit([&] { return BufferPtr::adopt(stale).release(); }), "right was dropped")
      << "block has a new holder";
}

// The same for holders whose right somebody else dropped.
TEST(BufferDeathTest, HoldersOfStaleRightsAreFatal) {
  const auto with_stale_holders = [](auto use) {
    const Pool pool = owned_pool(16, 1);
    const BufferRef right = pool->try_acquire().release();
    const BufferPtr ptr = BufferPtr::adopt(right);
    const BufferView view(ptr, 0, 8);
    BufferPtr::adopt(right).reset();
    BufferPtr::adopt(right).reset();
    const BufferPtr next = pool->try_acquire();  // the counter is 1 again
    use_and_exit([&] { return use(ptr, view); });
  };
  EXPECT_DEATH(with_stale_holders(
                   [](const BufferPtr& ptr, const BufferView&) { return ptr.bytes().size(); }),
               "right was dropped");
  EXPECT_DEATH(
      with_stale_holders([](const BufferPtr& ptr, const BufferView&) { return ptr.share().len; }),
      "right was dropped");
  EXPECT_DEATH(with_stale_holders(
                   [](const BufferPtr&, const BufferView& view) { return view.bytes().size(); }),
               "right was dropped");
  EXPECT_DEATH(with_stale_holders(
                   [](const BufferPtr&, const BufferView& view) { return new BufferView(view); }),
               "right was dropped");
  EXPECT_DEATH(
      with_stale_holders([](const BufferPtr&, const BufferView& view) { return view.share().len; }),
      "right was dropped");
}
#endif

}  // namespace
}  // namespace gstack
