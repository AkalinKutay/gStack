// The protocol of FdNotifier under the weak memory model (weak_memory.h): every execution of the
// small programs below is visited, on the source that production uses.

#include <gtest/gtest.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "common/buffer/detail/poll_word.h"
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

// An eventfd in an epoll set. Its counter fills the upper half, which is what the modelled futex
// compares; the futex queue stands for the wait queue of the descriptor. All orders are relaxed:
// the protocol must not lean on an order that eventfd(2) and epoll(7) do not promise.
struct ModelPoll : ModelSync {
  // A notifier that is preempted for good right before its system call. Every thread sets it first.
  static inline bool stalled = false;

  class Signal {
   public:
    void raise() {
      if (!stalled) {
        counter_.fetch_add(kUnit, std::memory_order_relaxed);
        ModelSync::futex_wake_all(counter_);
      }
    }
    void drain() { counter_.exchange(0, std::memory_order_relaxed); }
    // epoll_wait; also returns at the deadline, for a signal and for another descriptor
    // (Options::spurious_wakeups).
    void poll(const int64_t* deadline_ns) {
      if (counter_.load(std::memory_order_relaxed) == 0) {
        ModelSync::futex_wait(counter_, 0, deadline_ns);
      }
    }

   private:
    static constexpr uint64_t kUnit = uint64_t{1} << 32;
    weak::Atomic<uint64_t> counter_{0};
  };
};

using Ring = detail::SpscCore<uint32_t, 2, ModelSync>;

struct World {
  Ring ring[2];
  detail::PollWord<ModelPoll> word;
  ModelPoll::Signal signal;
  Plain<uint32_t> data{0};
};

template <int Index, int Count, bool Stalled = false>
void produce(World& w) {
  ModelPoll::stalled = Stalled;
  for (int i = 0; i < Count; ++i) {
    require(w.ring[Index].try_push(1), "ring full");
    w.word.notify(w.signal);
  }
}

// The consumer loop of fd_notifier.h. It ends when `Count` items came from ring 0; the items of the
// other ring count only if OnlyFirst is false. A consumer that sleeps forever is reported.
template <int Count, int TimedWaits, bool OnlyFirst = false>
void consume(World& w) {
  ModelPoll::stalled = false;
  const int64_t deadline = 1;
  int received = 0;
  for (int timed = TimedWaits;; --timed) {
    const uint32_t seen = w.word.prepare();
    for (Ring& ring : w.ring) {
      uint32_t value = 0;
      while (ring.try_pop(value)) {
        received += OnlyFirst && &ring != &w.ring[0] ? 0 : 1;
      }
    }
    if (received == Count) {
      return;
    }
    if (w.word.arm(seen)) {
      w.signal.poll(timed > 0 ? &deadline : nullptr);
    }
    w.word.disarm(w.signal);
  }
}

Result one_producer_wakes(const Options& options) {
  return explore(Program<World>{{produce<0, 2>, consume<2, 0>}}, options);
}

Result two_producers_wake(const Options& options) {
  return explore(Program<World>{{produce<0, 1>, produce<1, 1>, consume<2, 0>}}, options);
}

// A timeout and a return for another reason: the consumer disarms while a signal is on its way, and
// that signal arrives during a later wait.
Result interrupted_waits(const Options& options) {
  Options interrupted = options;
  interrupted.spurious_wakeups = 1;
  return explore(Program<World>{{produce<0, 1>, produce<1, 1>, consume<2, 1>}}, interrupted);
}

// The other notifier's item must not wait for the preempted one.
Result stalled_notifier_delays_nobody(const Options& options) {
  return explore(Program<World>{{produce<1, 1, true>, produce<0, 1>, consume<1, 0, true>}},
                 options);
}

void publish(World& w) {
  ModelPoll::stalled = false;
  w.data = 7;
  w.word.notify(w.signal);
}

// Each consumer call that reports a notification also makes its data visible.
Result prepare_synchronizes(const Options& options) {
  return explore(Program<World>{{publish,
                                 [](World& w) {
                                   if (w.word.prepare() != 0) {
                                     require(w.data == 7, "stale data");
                                   }
                                 }}},
                 options);
}

Result arm_synchronizes(const Options& options) {
  return explore(Program<World>{{publish,
                                 [](World& w) {
                                   if (!w.word.arm(0)) {
                                     require(w.data == 7, "stale data");
                                   }
                                 }}},
                 options);
}

Result disarm_synchronizes(const Options& options) {
  return explore(Program<World>{{publish,
                                 [](World& w) {
                                   if (w.word.arm(0)) {
                                     w.signal.poll(nullptr);
                                   }
                                   w.word.disarm(w.signal);
                                   require(w.data == 7, "stale data");
                                 }}},
                 options);
}

struct Scenario {
  const char* name;
  std::function<Result(const Options&)> run;
};

// Smallest first.
const std::vector<Scenario>& scenarios() {
  static const std::vector<Scenario> all = {
      {"prepare_synchronizes", prepare_synchronizes},
      {"arm_synchronizes", arm_synchronizes},
      {"disarm_synchronizes", disarm_synchronizes},
      {"stalled_notifier_delays_nobody", stalled_notifier_delays_nobody},
      {"one_producer_wakes", one_producer_wakes},
      {"two_producers_wake", two_producers_wake},
      {"interrupted_waits", interrupted_waits},
  };
  return all;
}

TEST(FdProtocol, NoExecutionLosesAWakeUp) {
  for (const Scenario& scenario : scenarios()) {
    const Result result = scenario.run({});
    EXPECT_EQ(result.failure, "") << scenario.name;
    EXPECT_GT(result.executions, 0U) << scenario.name;
    // Load buffering would need such a store (weak_memory.h).
    EXPECT_TRUE(result.unsynchronized_stores.empty()) << scenario.name;
    std::printf("%-32s %9llu states %8llu executions\n", scenario.name,
                static_cast<unsigned long long>(result.states),
                static_cast<unsigned long long>(result.executions));
  }
}

// Every order in poll_word.h is needed: without it one of the programs fails.
TEST(FdProtocol, EveryOrderIsNecessary) {
  std::map<weak::Site, std::memory_order> sites;
  for (const Scenario& scenario : scenarios()) {
    const Result result = scenario.run({});
    sites.insert(result.sites.begin(), result.sites.end());
  }
  int mutations = 0;
  for (const auto& [site, order] : sites) {
    if (!site.file.ends_with("/detail/poll_word.h") || order == std::memory_order_relaxed) {
      continue;
    }
    const weak::Mutation mutation{site, std::memory_order_relaxed};
    Options options;
    options.mutation = &mutation;
    bool noticed = false;
    for (const Scenario& scenario : scenarios()) {
      noticed = noticed || !scenario.run(options).failure.empty();
    }
    EXPECT_TRUE(noticed) << "poll_word.h:" << site.line << ": relaxed order goes unnoticed";
    ++mutations;
  }
  EXPECT_EQ(mutations, 4);
}

}  // namespace
}  // namespace gstack
