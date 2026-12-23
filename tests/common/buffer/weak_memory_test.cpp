// The explorer itself, checked with the standard litmus tests. Expected results come from the
// C++20 rules cited at each test, not from the explorer.

#include "tests/common/buffer/weak_memory.h"

#include <gtest/gtest.h>

#include <atomic>
#include <cstdint>
#include <set>

namespace gstack::weak {
namespace {

constexpr auto kRelaxed = std::memory_order_relaxed;
constexpr auto kAcquire = std::memory_order_acquire;
constexpr auto kRelease = std::memory_order_release;
constexpr auto kAcqRel = std::memory_order_acq_rel;

struct Litmus {
  Atomic<uint32_t> x{0};
  Atomic<uint32_t> y{0};
  Plain<uint32_t> data{0};
  Plain<uint32_t> r0{0};
  Plain<uint32_t> r1{0};
  Plain<uint32_t> r2{0};
  Plain<uint32_t> r3{0};
};

uint64_t registers(Litmus& w) { return w.r0 * 1000U + w.r1 * 100U + w.r2 * 10U + w.r3; }

using Outcomes = std::set<uint64_t>;

// Message passing: y is the flag for x.
template <std::memory_order Store, std::memory_order Load>
Result message_passing() {
  return explore(Program<Litmus>{{[](Litmus& w) {
                                    w.x.store(1, kRelaxed);
                                    w.y.store(1, Store);
                                  },
                                  [](Litmus& w) {
                                    w.r0 = w.y.load(Load);
                                    w.r1 = w.x.load(kRelaxed);
                                  }},
                                 registers});
}

TEST(WeakMemory, MessagePassingNeedsReleaseAndAcquire) {
  const Outcomes ordered = {0, 100, 1100};
  const Outcomes stale = {0, 100, 1000, 1100};  // flag seen, data missing
  EXPECT_EQ((message_passing<kRelease, kAcquire>().outcomes), ordered);
  EXPECT_EQ((message_passing<kRelaxed, kAcquire>().outcomes), stale);
  EXPECT_EQ((message_passing<kRelease, kRelaxed>().outcomes), stale);
}

// [intro.races]: an atomic store hides a plain write only through a synchronizes-with edge.
template <std::memory_order Store, std::memory_order Load>
Result guarded_data() {
  return explore(Program<Litmus>{{[](Litmus& w) {
                                    w.data = 7;
                                    w.y.store(1, Store);
                                  },
                                  [](Litmus& w) {
                                    if (w.y.load(Load) == 1) {
                                      require(w.data == 7, "stale data");
                                    }
                                  }}});
}

TEST(WeakMemory, ReportsDataRaces) {
  EXPECT_EQ((guarded_data<kRelease, kAcquire>().failure), "");
  EXPECT_NE((guarded_data<kRelaxed, kAcquire>().failure).find("data race"), std::string::npos);
  EXPECT_NE((guarded_data<kRelease, kRelaxed>().failure).find("data race"), std::string::npos);
}

// Store buffering: release and acquire do not order a store with a later load of another object.
TEST(WeakMemory, StoreBufferingIsAllowed) {
  const Result result = explore(Program<Litmus>{{[](Litmus& w) {
                                                   w.x.store(1, kRelease);
                                                   w.r0 = w.y.load(kAcquire);
                                                 },
                                                 [](Litmus& w) {
                                                   w.y.store(1, kRelease);
                                                   w.r1 = w.x.load(kAcquire);
                                                 }},
                                                registers});
  EXPECT_EQ(result.outcomes, (Outcomes{0, 100, 1000, 1100}));
}

// 2+2W: each thread's first store may end up last in the modification order of its object.
TEST(WeakMemory, StoresMayBeInsertedBeforeExistingOnes) {
  const auto finish = [](Litmus& w) -> uint64_t {
    return w.x.load(kRelaxed) * 10U + w.y.load(kRelaxed);
  };
  const Result result = explore(Program<Litmus>{{[](Litmus& w) {
                                                   w.x.store(1, kRelaxed);
                                                   w.y.store(2, kRelaxed);
                                                 },
                                                 [](Litmus& w) {
                                                   w.y.store(1, kRelaxed);
                                                   w.x.store(2, kRelaxed);
                                                 }},
                                                finish});
  EXPECT_EQ(result.outcomes, (Outcomes{11, 12, 21, 22}));
}

// [intro.races] read-read coherence: a later load never returns an older value.
TEST(WeakMemory, LoadsOfOneObjectAreCoherent) {
  const Result result = explore(Program<Litmus>{{[](Litmus& w) {
                                                   w.x.store(1, kRelaxed);
                                                   w.x.store(2, kRelaxed);
                                                 },
                                                 [](Litmus& w) {
                                                   w.r0 = w.x.load(kRelaxed);
                                                   w.r1 = w.x.load(kRelaxed);
                                                 }},
                                                registers});
  EXPECT_EQ(result.outcomes, (Outcomes{0, 100, 200, 1100, 1200, 2200}));
}

// IRIW: without seq_cst two readers may see independent stores in opposite order (1010).
TEST(WeakMemory, IndependentReadersMayDisagree) {
  const Result result = explore(Program<Litmus>{
      {[](Litmus& w) { w.x.store(1, kRelease); }, [](Litmus& w) { w.y.store(1, kRelease); },
       [](Litmus& w) {
         w.r0 = w.x.load(kAcquire);
         w.r1 = w.y.load(kAcquire);
       },
       [](Litmus& w) {
         w.r2 = w.y.load(kAcquire);
         w.r3 = w.x.load(kAcquire);
       }},
      registers});
  EXPECT_EQ(result.outcomes.size(), 16U);
  EXPECT_TRUE(result.outcomes.contains(1010));
}

// WRC: happens-before is transitive over a third thread.
TEST(WeakMemory, HappensBeforeIsTransitive) {
  const Result result = explore(Program<Litmus>{{[](Litmus& w) {
                                                   w.data = 7;
                                                   w.x.store(1, kRelease);
                                                 },
                                                 [](Litmus& w) {
                                                   if (w.x.load(kAcquire) == 1) {
                                                     w.y.store(1, kRelease);
                                                   }
                                                 },
                                                 [](Litmus& w) {
                                                   if (w.y.load(kAcquire) == 1) {
                                                     require(w.data == 7, "stale data");
                                                   }
                                                 }}});
  EXPECT_EQ(result.failure, "");
}

// [intro.races]/5: read-modify-writes continue a release sequence, also with relaxed order ...
TEST(WeakMemory, ReadModifyWriteContinuesReleaseSequence) {
  const Result result = explore(Program<Litmus>{{[](Litmus& w) {
                                                   w.data = 7;
                                                   w.x.store(1, kRelease);
                                                 },
                                                 [](Litmus& w) { w.x.fetch_add(1, kRelaxed); },
                                                 [](Litmus& w) {
                                                   if (w.x.load(kAcquire) == 2) {
                                                     require(w.data == 7, "stale data");
                                                   }
                                                 }}});
  EXPECT_EQ(result.failure, "");
}

// ... but since C++20 a plain store of the same thread does not.
TEST(WeakMemory, StoreEndsReleaseSequence) {
  const Result result = explore(Program<Litmus>{{[](Litmus& w) {
                                                   w.data = 7;
                                                   w.x.store(1, kRelease);
                                                   w.x.store(2, kRelaxed);
                                                 },
                                                 [](Litmus& w) {
                                                   if (w.x.load(kAcquire) == 2) {
                                                     require(w.data == 7, "stale data");
                                                   }
                                                 }}});
  EXPECT_NE(result.failure.find("data race"), std::string::npos);
}

// [atomics.order]/10: a read-modify-write reads the last value before its own store.
TEST(WeakMemory, ReadModifyWritesLoseNothing) {
  const auto add = [](Litmus& w) { w.x.fetch_add(1, kRelaxed); };
  const auto exchange = [](Litmus& w) {
    uint32_t seen = 0;
    while (!w.x.compare_exchange_weak(seen, seen + 1, kAcqRel, kRelaxed)) {
    }
  };
  const Result result = explore(Program<Litmus>{
      {add, add, exchange}, [](Litmus& w) -> uint64_t { return w.x.load(kRelaxed); }});
  EXPECT_EQ(result.failure, "");
  EXPECT_EQ(result.outcomes, Outcomes{3});
}

struct FutexWorld {
  Atomic<uint64_t> word{0};
};
constexpr uint64_t kUpper = uint64_t{1} << 32;

// futex(2): the comparison and going to sleep are one step for the other futex operations.
TEST(WeakMemory, FutexComparesAndBlocksAtomically) {
  const auto sleeper = [](FutexWorld& w) {
    while (w.word.load(kRelaxed) < kUpper) {
      ModelSync::futex_wait(w.word, 0, nullptr);
    }
  };
  const Result complete = explore(Program<FutexWorld>{{sleeper, [](FutexWorld& w) {
                                                         w.word.store(kUpper, kRelaxed);
                                                         ModelSync::futex_wake_all(w.word);
                                                       }}});
  EXPECT_EQ(complete.failure, "");
  const Result no_wake = explore(
      Program<FutexWorld>{{sleeper, [](FutexWorld& w) { w.word.store(kUpper, kRelaxed); }}});
  EXPECT_NE(no_wake.failure.find("lost wake-up"), std::string::npos);
}

// Only the upper half is the futex: other values below do not keep a thread awake.
TEST(WeakMemory, FutexIgnoresTheLowerHalf) {
  const Result result = explore(Program<FutexWorld>{{[](FutexWorld& w) {
    w.word.store(5, kRelaxed);
    ModelSync::futex_wait(w.word, 0, nullptr);
  }}});
  EXPECT_NE(result.failure.find("lost wake-up"), std::string::npos);
}

template <std::memory_order Store>
Result load_buffering() {
  return explore(Program<Litmus>{{[](Litmus& w) {
                                    w.r0 = w.x.load(kRelaxed);
                                    w.y.store(1, Store);
                                  },
                                  [](Litmus& w) {
                                    w.r1 = w.y.load(kRelaxed);
                                    w.x.store(1, Store);
                                  }},
                                 registers});
}

// Load buffering is outside the model: r0 = r1 = 1 is allowed by C++ and, for relaxed stores, by
// Armv8, and is not found. The stores it needs there are reported instead.
TEST(WeakMemory, NamesStoresThatLoadBufferingNeeds) {
  const Result relaxed = load_buffering<kRelaxed>();
  EXPECT_FALSE(relaxed.outcomes.contains(1100));
  EXPECT_EQ(relaxed.unsynchronized_stores.size(), 2U);
  const Result release = load_buffering<kRelease>();
  EXPECT_TRUE(release.unsynchronized_stores.empty());
}

}  // namespace
}  // namespace gstack::weak
