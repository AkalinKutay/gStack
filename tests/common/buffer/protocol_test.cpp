// The lock-free cores of common/buffer under the weak memory model: every execution of the small
// programs below is visited, on the source that production uses.

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "common/buffer/detail/block_protocol.h"
#include "common/buffer/detail/event_word.h"
#include "common/buffer/spsc_ring.h"
#include "tests/common/buffer/weak_memory.h"

namespace gstack {
namespace {

using weak::explore;
using weak::ModelSync;
using weak::Options;
using weak::Plain;
using weak::Program;
using weak::require;
using weak::Result;

template <class T, size_t N>
using Ring = detail::SpscCore<T, N, ModelSync>;
using Event = detail::EventWord<ModelSync>;

// --- SpscRing -------------------------------------------------------------------------------

template <size_t N>
struct RingWorld {
  Ring<uint32_t, N> ring;
  Plain<uint32_t> pushed{0};
  Plain<uint32_t> popped{0};
};

// Values arrive complete, in order, once; a full or empty ring never corrupts anything.
template <size_t N, bool kWiped = false>
Result ring_is_fifo(const Options& options) {
  constexpr int kAttempts = 5;
  const Program<RingWorld<N>> program{
      {[](RingWorld<N>& w) {
         uint32_t next = 1;
         for (int i = 0; i < kAttempts; ++i) {
           next += w.ring.try_push(next) ? 1U : 0U;
         }
         require(next > N, "the first N pushes cannot find a full ring");
         w.pushed = next - 1;
       },
       [](RingWorld<N>& w) {
         uint32_t last = 0;
         for (int i = 0; i < kAttempts; ++i) {
           uint32_t value = 0;
           if (kWiped ? w.ring.try_pop_wiped(value) : w.ring.try_pop(value)) {
             require(value == last + 1, "value lost, repeated or out of order");
             last = value;
           }
         }
         w.popped = last;
       }},
      [](RingWorld<N>& w) -> uint64_t {
        uint32_t last = w.popped;
        uint32_t value = 0;
        while (w.ring.try_pop(value)) {
          require(value == last + 1, "remaining value lost or out of order");
          last = value;
        }
        require(last == w.pushed, "pushed value missing");
        return w.popped;
      }};
  return explore(program, options);
}

// free_slots() and size() are promises for the calls that follow.
Result ring_counts_are_promises(const Options& options) {
  using World = RingWorld<2>;
  const Program<World> program{{[](World& w) {
                                  uint32_t next = 1;
                                  for (int round = 0; round < 3; ++round) {
                                    for (size_t n = w.ring.free_slots(); n > 0; --n) {
                                      require(w.ring.try_push(next++), "free_slots() too large");
                                    }
                                  }
                                },
                                [](World& w) {
                                  uint32_t last = 0;
                                  for (int round = 0; round < 3; ++round) {
                                    for (size_t n = w.ring.size(); n > 0; --n) {
                                      uint32_t value = 0;
                                      require(w.ring.try_pop(value), "size() too large");
                                      require(value == ++last, "value lost or out of order");
                                    }
                                  }
                                }},
                               [](World& w) -> uint64_t {
                                 const size_t used = w.ring.size();
                                 require(used + w.ring.free_slots() == 2, "counts disagree");
                                 return used;
                               }};
  return explore(program, options);
}

struct BufferWorld {
  Ring<uint32_t, 2> ring;
  Plain<uint32_t> buffer{0};
};

// Memory beside the ring that every item stands for (tx_samples, phy.md 6.5): the consumer pops the
// item after its last look at it, the producer writes to it when that item is gone. With kPopFirst
// the consumer does it the wrong way round.
template <bool kPopFirst>
Result buffer_beside_the_ring(const Options& options) {
  const Program<BufferWorld> program{
      {[](BufferWorld& w) {
         uint32_t next = 1;
         for (int i = 0; i < 4; ++i) {
           if (w.ring.free_slots() == 2) {
             w.buffer = next;
             require(w.ring.try_push(next++), "ring full");
           }
         }
       },
       [](BufferWorld& w) {
         for (int i = 0; i < 3; ++i) {
           uint32_t value = 0;
           if (kPopFirst ? w.ring.try_pop(value) : w.ring.try_peek(value)) {
             require(w.buffer == value, "buffer used again");
             uint32_t same = 0;
             require(kPopFirst || (w.ring.try_pop(same) && same == value),
                     "another item than before");
           }
         }
       }}};
  return explore(program, options);
}

// --- Notifier -------------------------------------------------------------------------------

struct WakeWorld {
  Ring<uint32_t, 2> ring[2];
  Event event;
};

template <int Index, int Count>
void produce(WakeWorld& w) {
  for (int i = 0; i < Count; ++i) {
    require(w.ring[Index].try_push(1), "ring full");
    w.event.notify();
  }
}

// The consumer loop of platform.md 4.2, without the polling phase. It ends only if no wake-up is
// lost; the explorer reports a consumer that sleeps forever.
template <int Count, int TimedWaits>
void consume(WakeWorld& w) {
  const int64_t deadline = 1;
  int received = 0;
  int timed = TimedWaits;
  while (true) {
    const uint32_t seen = w.event.prepare();
    for (auto& ring : w.ring) {
      uint32_t value = 0;
      while (ring.try_pop(value)) {
        ++received;
      }
    }
    if (received == Count) {
      return;
    }
    if (timed > 0) {
      --timed;
      w.event.sleep(seen, &deadline);
    } else {
      w.event.sleep(seen, nullptr);
    }
  }
}

Result one_producer_wakes(const Options& options) {
  return explore(Program<WakeWorld>{{produce<0, 2>, consume<2, 0>}}, options);
}

Result two_producers_wake(const Options& options) {
  return explore(Program<WakeWorld>{{produce<0, 1>, produce<1, 1>, consume<2, 0>}}, options);
}

// A deadline that passes and a signal that ends the system call early.
Result interrupted_waits(const Options& options) {
  Options interrupted = options;
  interrupted.spurious_wakeups = 1;
  return explore(Program<WakeWorld>{{produce<0, 2>, consume<2, 1>}}, interrupted);
}

struct BroadcastWorld {
  Event event;
  Plain<uint32_t> data{0};
};

void publish(BroadcastWorld& w) {
  w.data = 7;
  w.event.notify();
}

// Several waiters on one Notifier; each may read the notifier's data as soon as sleep() returns.
Result broadcast_wakes_all(const Options& options) {
  const auto waiter = [](BroadcastWorld& w) {
    require(w.event.sleep(0, nullptr), "sleep() without deadline timed out");
    require(w.data == 7, "stale data");
  };
  return explore(Program<BroadcastWorld>{{publish, waiter, waiter}}, options);
}

// Waiters that register, time out, leave and come back at any moment. The exploration ends only if
// they cannot keep each other awake: an unbounded retry exceeds the limits of the explorer.
Result waiters_do_not_disturb_each_other(const Options& options) {
  const auto waiter = [](BroadcastWorld& w) {
    const int64_t deadline = 1;
    if (!w.event.sleep(0, &deadline)) {
      require(w.event.sleep(0, nullptr), "sleep() without deadline timed out");
    }
    require(w.data == 7, "stale data");
  };
  return explore(Program<BroadcastWorld>{{publish, waiter, waiter}}, options);
}

// A notifier that is preempted for good between counting its notification and its system call.
struct StallingSync : ModelSync {
  static inline bool stalled = false;  // set by every thread before its first operation

  static void futex_wake_all(weak::Atomic<uint64_t>& word) {
    if (!stalled) {
      ModelSync::futex_wake_all(word);
    }
  }
};

struct StallWorld {
  Ring<uint32_t, 2> stalled_ring;
  Ring<uint32_t, 2> ring;
  detail::EventWord<StallingSync> event;
};

// The other notifier's item must not wait for it.
Result stalled_notifier_delays_nobody(const Options& options) {
  return explore(Program<StallWorld>{{[](StallWorld& w) {
                                        StallingSync::stalled = true;
                                        require(w.stalled_ring.try_push(1), "ring full");
                                        w.event.notify();
                                      },
                                      [](StallWorld& w) {
                                        StallingSync::stalled = false;
                                        require(w.ring.try_push(1), "ring full");
                                        w.event.notify();
                                      },
                                      [](StallWorld& w) {
                                        StallingSync::stalled = false;
                                        while (true) {
                                          const uint32_t seen = w.event.prepare();
                                          uint32_t value = 0;
                                          static_cast<void>(w.stalled_ring.try_pop(value));
                                          if (w.ring.try_pop(value)) {
                                            return;
                                          }
                                          w.event.sleep(seen, nullptr);
                                        }
                                      }}},
                 options);
}

// prepare() alone makes the data of a counted notification visible.
Result prepare_synchronizes(const Options& options) {
  return explore(Program<BroadcastWorld>{{publish,
                                          [](BroadcastWorld& w) {
                                            if (w.event.prepare() != 0) {
                                              require(w.data == 7, "stale data");
                                            }
                                          }}},
                 options);
}

// --- Blocks ---------------------------------------------------------------------------------

struct Block {
  weak::Atomic<uint32_t> refs{0};
  Plain<Block*> next{nullptr};
  Plain<uint32_t> payload{0};
};

template <size_t Blocks>
struct PoolWorld {
  detail::FreeBlocks<Block, ModelSync> free;
  Block block[Blocks];
  Ring<Block*, 1> to_holder[2];
  Plain<uint32_t> owned{0};  // blocks the owner still holds at its end

  PoolWorld() {
    for (Block& b : block) {
      free.put_local(&b);
    }
  }
};

template <class World>
void drop(World& w, Block* block, bool owner) {
  const uint32_t before = detail::drop_ref(*block);
  require(before != 0, "count below 0");
  if (before == 1) {
    owner ? w.free.put_local(block) : w.free.put_returned(block);
  }
}

template <size_t Blocks, int Index>
void hold_and_drop(PoolWorld<Blocks>& w) {
  for (int i = 0; i < 2; ++i) {
    Block* block = nullptr;
    if (w.to_holder[Index].try_pop(block)) {
      require(block->payload == 1, "payload changed while a right was held");
      drop(w, block, false);
      return;
    }
  }
}

// Takes what is free and writes to it: a race if a former holder may still be reading.
template <size_t Blocks>
void reuse(PoolWorld<Blocks>& w, int attempts) {
  uint32_t owned = 0;
  for (int i = 0; i < attempts; ++i) {
    if (Block* const block = w.free.take(); block != nullptr) {
      require(block->refs.load(std::memory_order_relaxed) == 1, "free block has a holder");
      block->payload = 2;
      ++owned;
    }
  }
  w.owned = owned;
}

template <size_t Blocks>
uint64_t count_blocks(PoolWorld<Blocks>& w) {
  uint32_t found = w.owned;
  for (auto& ring : w.to_holder) {
    Block* block = nullptr;
    if (ring.try_pop(block)) {
      drop(w, block, false);
    }
  }
  while (found <= Blocks && w.free.take() != nullptr) {
    ++found;
  }
  require(found == Blocks, "block lost or free twice");
  return w.owned;
}

// One block, three holders. The last one to drop returns it, the owner uses it again.
Result shared_block_is_reused_after_last_drop(const Options& options) {
  using World = PoolWorld<1>;
  return explore(Program<World>{{[](World& w) {
                                   Block* const block = w.free.take();
                                   block->payload = 1;
                                   detail::add_ref(*block);
                                   require(w.to_holder[0].try_push(block), "ring full");
                                   detail::add_ref(*block);
                                   require(w.to_holder[1].try_push(block), "ring full");
                                   require(block->payload == 1, "payload changed");
                                   drop(w, block, true);
                                   reuse(w, 1);
                                 },
                                 hold_and_drop<1, 0>, hold_and_drop<1, 1>},
                                count_blocks<1>},
                 options);
}

// Two threads push to the return stack while the owner empties it.
Result concurrent_returns(const Options& options) {
  using World = PoolWorld<2>;
  return explore(Program<World>{{[](World& w) {
                                   for (auto& ring : w.to_holder) {
                                     Block* const block = w.free.take();
                                     block->payload = 1;
                                     require(ring.try_push(block), "ring full");
                                   }
                                   reuse(w, 3);
                                 },
                                 hold_and_drop<2, 0>, hold_and_drop<2, 1>},
                                count_blocks<2>},
                 options);
}

// A block that comes back while its former neighbour is being pushed: the ABA pattern.
Result block_returns_repeatedly(const Options& options) {
  using World = PoolWorld<2>;
  return explore(Program<World>{{[](World& w) {
                                   for (int i = 0; i < 3; ++i) {
                                     if (Block* const block = w.free.take(); block != nullptr) {
                                       block->payload = 1;
                                       if (!w.to_holder[i % 2].try_push(block)) {
                                         drop(w, block, true);
                                       }
                                     }
                                   }
                                 },
                                 hold_and_drop<2, 0>, hold_and_drop<2, 1>},
                                count_blocks<2>},
                 options);
}

struct HintWorld : PoolWorld<1> {
  Ring<uint32_t, 1> token;
};

// take() looks at the stack with a relaxed load first. A return the owner knows about is not
// missed.
Result known_return_is_found(const Options& options) {
  return explore(Program<HintWorld>{{[](HintWorld& w) {
                                       Block* const block = w.free.take();
                                       require(w.to_holder[0].try_push(block), "ring full");
                                       uint32_t token = 0;
                                       if (w.token.try_pop(token)) {
                                         require(w.free.take() != nullptr, "return not seen");
                                       }
                                     },
                                     [](HintWorld& w) {
                                       Block* block = nullptr;
                                       if (w.to_holder[0].try_pop(block)) {
                                         drop(w, block, false);
                                         require(w.token.try_push(1), "ring full");
                                       }
                                     }}},
                 options);
}

struct Scenario {
  const char* name;
  std::function<Result(const Options&)> run;
};

const std::vector<Scenario>& scenarios() {
  static const std::vector<Scenario> all = {
      {"ring_is_fifo<1>", ring_is_fifo<1>},
      {"ring_is_fifo<2>", ring_is_fifo<2>},
      {"ring_is_fifo<1>, wiped", ring_is_fifo<1, true>},
      {"ring_counts_are_promises", ring_counts_are_promises},
      {"buffer_beside_the_ring", buffer_beside_the_ring<false>},
      {"one_producer_wakes", one_producer_wakes},
      {"two_producers_wake", two_producers_wake},
      {"interrupted_waits", interrupted_waits},
      {"broadcast_wakes_all", broadcast_wakes_all},
      {"waiters_do_not_disturb_each_other", waiters_do_not_disturb_each_other},
      {"stalled_notifier_delays_nobody", stalled_notifier_delays_nobody},
      {"prepare_synchronizes", prepare_synchronizes},
      {"shared_block_is_reused_after_last_drop", shared_block_is_reused_after_last_drop},
      {"concurrent_returns", concurrent_returns},
      {"block_returns_repeatedly", block_returns_repeatedly},
      {"known_return_is_found", known_return_is_found},
  };
  return all;
}

struct Explored {
  const Scenario* scenario;
  Result result;
};

// Results with the orders as written, smallest program first.
const std::vector<Explored>& baseline() {
  static const std::vector<Explored> shared = [] {
    std::vector<Explored> all;
    all.reserve(scenarios().size());
    for (const Scenario& scenario : scenarios()) {
      all.push_back({&scenario, scenario.run({})});
    }
    std::sort(all.begin(), all.end(), [](const Explored& a, const Explored& b) {
      return a.result.states < b.result.states;
    });
    return all;
  }();
  return shared;
}

std::string describe(const weak::Site& site) {
  return site.file.substr(site.file.find_last_of('/') + 1) + ":" + std::to_string(site.line) +
         (site.failure_order ? " (failure)" : "");
}

// Why radio-tx keeps a slot in tx_slot until it is sent.
TEST(Protocol, ABufferIsReadBeforeItsItemIsPopped) {
  EXPECT_NE(buffer_beside_the_ring<true>({}).failure, "");
}

TEST(Protocol, NoExecutionViolatesTheContract) {
  for (const auto& [scenario, result] : baseline()) {
    EXPECT_EQ(result.failure, "") << scenario->name;
    EXPECT_GT(result.executions, 0U) << scenario->name;
    std::printf("%-40s %9llu states %8llu executions\n", scenario->name,
                static_cast<unsigned long long>(result.states),
                static_cast<unsigned long long>(result.executions));
  }
}

// Which program fails with the mutation, and how; empty: none.
std::string find_failure(const weak::Mutation& mutation) {
  Options options;
  options.mutation = &mutation;
  for (const auto& [scenario, result] : baseline()) {
    if (!result.sites.contains(mutation.site)) {
      continue;
    }
    if (const Result mutated = scenario->run(options); !mutated.failure.empty()) {
      return std::string(scenario->name) + ": " +
             mutated.failure.substr(0, mutated.failure.find('\n'));
    }
  }
  return {};
}

// Every order stronger than relaxed is needed: without it one of the programs fails.
TEST(Protocol, EveryOrderIsNecessary) {
  std::map<weak::Site, std::memory_order> sites;
  for (const Explored& explored : baseline()) {
    sites.insert(explored.result.sites.begin(), explored.result.sites.end());
  }
  int mutations = 0;
  for (const auto& [site, order] : sites) {
    if (site.file.find("src/common/buffer/") == std::string::npos ||
        order == std::memory_order_relaxed) {
      continue;
    }
    std::vector<std::memory_order> weaker = {std::memory_order_relaxed};
    if (order == std::memory_order_acq_rel) {
      weaker = {std::memory_order_acquire, std::memory_order_release};
    }
    for (const std::memory_order replacement : weaker) {
      const std::string noticed = find_failure({site, replacement});
      EXPECT_FALSE(noticed.empty()) << describe(site) << ": weaker order goes unnoticed";
      std::printf("%-22s weakened to %d -> %s\n", describe(site).c_str(),
                  static_cast<int>(replacement), noticed.c_str());
      ++mutations;
    }
  }
  EXPECT_GE(mutations, 13);
}

// Load buffering is not explored; it needs one of the stores that weak_memory.h describes. There is
// no plain store among them. The read-modify-writes among them cannot do harm: each acts on the
// latest value of its object whatever the order around it, and no thread touches other data because
// of a value that such an operation left behind. add_ref() is commutative and its result unused;
// the nullptr of take() is only stored as `next`; the sleepers in the event word only decide
// whether the system call is made, which its modification order settles.
TEST(Protocol, NoStoreIsReadWithoutSynchronization) {
  for (const Explored& explored : baseline()) {
    for (const weak::Site& site : explored.result.unsynchronized_stores) {
      ADD_FAILURE() << describe(site);
    }
  }
}

}  // namespace
}  // namespace gstack
