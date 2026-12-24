// The queues of WorkerPool under the weak memory model of common/buffer: every execution of the
// small programs below is visited, on the source that production uses.

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "common/buffer/detail/event_word.h"
#include "common/exec/detail/job_queue.h"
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

struct Key {
  uint64_t finish_ns;
};

// One queue. Its owner is worker 0; thieves are workers without a queue of their own.
template <size_t kDepth>
using Queues = detail::JobQueues<ModelSync, Key, uint32_t, 1, kDepth>;

constexpr uint64_t key_of(uint32_t job) { return 100 + job; }

struct Accept {
  bool answer = true;
  mutable uint64_t seen = 0;  // the key that was decided on

  bool operator()(const Key& key) const {
    seen = key.finish_ns;
    return answer;
  }
  bool operator()(size_t owner, const Key& key) const {
    require(owner == 0, "wrong owner");
    return (*this)(key);
  }
};

constexpr uint32_t bit(uint32_t job) { return 1U << job; }

template <size_t kDepth>
struct World {
  Queues<kDepth> queues;
  Plain<uint32_t> submitted{0};  // one bit per job
  Plain<uint32_t> run[2]{Plain<uint32_t>(0), Plain<uint32_t>(0)};
  Plain<bool> gave_up[2]{Plain<bool>(false), Plain<bool>(false)};  // while a job was pending
};

template <size_t kDepth>
bool submit(World<kDepth>& w, uint32_t first, uint32_t count) {
  auto ends = w.queues.ends();
  for (uint32_t job = first; job < first + count; ++job) {
    if (!w.queues.write(0, ends[0], {key_of(job)}, job)) {
      return false;
    }
    ++ends[0];
  }
  w.queues.publish(ends);
  return true;
}

constexpr auto kSmallerKey = [](const Key& a, const Key& b) { return a.finish_ns < b.finish_ns; };

// One of the looks of PoolCore::next_task; adds the job to `mask`. A thief looks at the first or
// at the last job of the queue.
template <size_t kDepth, bool kOwner>
bool look(World<kDepth>& w, bool accepts, uint32_t& mask, bool at_first = false) {
  const Accept accept{accepts};
  uint32_t job = 0;
  bool found = false;
  if constexpr (kOwner) {
    found = w.queues.take_own(0, accept, job) == Queues<kDepth>::Own::taken;
  } else {
    using End = typename Queues<kDepth>::End;
    found = at_first ? w.queues.template take_other<End::first>(1, accept, kSmallerKey, job)
                     : w.queues.template take_other<End::last>(1, accept, kSmallerKey, job);
  }
  if (found) {
    require(accept.seen == key_of(job), "decided on the key of another job");
    require((mask & bit(job)) == 0, "job run twice by one worker");
    mask |= bit(job);
  }
  return found;
}

// Every submitted job was run once or is still there, and pending() counts the latter.
template <size_t kDepth>
uint64_t account(World<kDepth>& w) {
  uint32_t mask = 0;
  const uint32_t pending = w.queues.pending();
  while (look<kDepth, true>(w, true, mask)) {
  }
  uint32_t left = 0;
  for (uint32_t rest = mask; rest != 0; rest &= rest - 1) {
    ++left;
  }
  require(pending == left, "wrong number of pending jobs");
  require(w.queues.pending() == 0, "pending jobs in an empty queue");
  require(w.gave_up[0] || w.gave_up[1] || left == 0, "all workers rest, but a job waits");
  const uint32_t owner = w.run[0];
  const uint32_t thief = w.run[1];
  require((owner & thief) == 0 && (owner & mask) == 0 && (thief & mask) == 0, "job run twice");
  require((owner | thief | mask) == w.submitted, "job lost");
  return uint64_t{owner} << 32 | thief;
}

template <size_t kDepth, bool kOwner, int kLooks, bool kAccepts = true>
void take_some(World<kDepth>& w) {
  uint32_t mask = 0;
  for (int i = 0; i < kLooks; ++i) {
    look<kDepth, kOwner>(w, kAccepts, mask, i % 2 == 0);
  }
  w.run[kOwner ? 0 : 1] = mask;
  w.gave_up[kOwner ? 0 : 1] = true;
}

// Submits jobs one by one, as long as there is room.
template <size_t kDepth, uint32_t kJobs>
void submit_singly(World<kDepth>& w) {
  uint32_t submitted = 0;
  for (uint32_t job = 0; job < kJobs; ++job) {
    submitted |= submit(w, job, 1) ? bit(job) : 0;
  }
  w.submitted = submitted;
}

// Cells are filled again while a slow thief still looks at their former job.
Result cells_are_reused(const Options& options) {
  return explore(
      Program<World<1>>{{submit_singly<1, 3>, take_some<1, true, 2>, take_some<1, false, 2>},
                        account<1>},
      options);
}

// Owner and thief meet in the middle of the queue.
Result both_ends(const Options& options) {
  return explore(Program<World<2>>{{[](World<2>& w) {
                                      require(submit(w, 0, 2), "no room in an empty queue");
                                      w.submitted = submit(w, 2, 1) ? 7U : 3U;
                                    },
                                    take_some<2, true, 2>, take_some<2, false, 2>},
                                   account<2>},
                 options);
}

// Two thieves and an owner that leaves its job to them.
Result declined_job_goes_to_one_thief(const Options& options) {
  const auto thief = [](World<1>& w) {
    uint32_t mask = 0;
    look<1, false>(w, true, mask, true);
    look<1, false>(w, true, mask);
    if (mask != 0) {
      w.run[1] = mask;  // a race if both have the job
    }
  };
  return explore(
      Program<World<1>>{{submit_singly<1, 1>, take_some<1, true, 1, false>, thief, thief},
                        account<1>},
      options);
}

// All or nothing: the second of two jobs does not fit while the first submission is still there.
Result full_queue_takes_nothing(const Options& options) {
  return explore(Program<World<2>>{{[](World<2>& w) {
                                      require(submit(w, 0, 1), "no room in an empty queue");
                                      w.submitted = submit(w, 1, 2) ? 7U : 1U;
                                    },
                                    take_some<2, true, 3>},
                                   [](World<2>& w) {
                                     w.gave_up[1] = true;
                                     return account<2>(w);
                                   }},
                 options);
}

struct SleepingWorld : World<1> {
  detail::EventWord<ModelSync> event;
  weak::Atomic<bool> stop{false};
};

// The waiting rule of WorkerPool: look, then sleep only if nothing is pending. A worker that finds
// a pending job which it cannot have looks again; here it gives up after a few times.
template <bool kOwner, int kPolls>
void serve(SleepingWorld& w) {
  uint32_t mask = 0;
  int polls = 0;
  while (true) {
    const uint32_t seen = w.event.prepare();
    const bool last_round = w.stop.load(std::memory_order_acquire);
    if (look<1, kOwner>(w, true, mask)) {
      continue;
    }
    if (w.queues.pending() != 0) {
      if (++polls == kPolls) {
        w.gave_up[kOwner ? 0 : 1] = true;
        break;
      }
      continue;
    }
    if (last_round) {
      break;
    }
    w.event.sleep(seen, nullptr);
  }
  w.run[kOwner ? 0 : 1] = mask;
}

template <uint32_t kJobs>
void submit_and_stop(SleepingWorld& w) {
  uint32_t submitted = 0;
  for (uint32_t job = 0; job < kJobs; ++job) {
    if (submit(w, job, 1)) {
      submitted |= bit(job);
      w.event.notify();
    }
  }
  w.submitted = submitted;
  w.stop.store(true, std::memory_order_release);
  w.event.notify();
}

uint64_t rested(SleepingWorld& w) { return account<1>(w); }

// A single worker runs everything and never sleeps for good.
Result owner_sleeps_and_wakes(const Options& options) {
  return explore(Program<SleepingWorld>{{submit_and_stop<2>, serve<true, 2>}, rested}, options);
}
Result thief_sleeps_and_wakes(const Options& options) {
  return explore(Program<SleepingWorld>{{submit_and_stop<2>, serve<false, 2>}, rested}, options);
}
struct RestingWorld : World<1> {
  detail::EventWord<ModelSync> event;
  Plain<uint32_t> rests_at[2]{Plain<uint32_t>(kAwake), Plain<uint32_t>(kAwake)};
  static constexpr uint32_t kAwake = ~0U;
};

// Two workers that compete: whoever would sleep now, that is with the current count, leaves no job
// behind, whoever took it.
template <bool kOwner>
void look_once_and_rest(RestingWorld& w) {
  uint32_t mask = 0;
  const uint32_t seen = w.event.prepare();
  if (!look<1, kOwner>(w, true, mask) && w.queues.pending() == 0) {
    w.rests_at[kOwner ? 0 : 1] = seen;
  }
  w.run[kOwner ? 0 : 1] = mask;
  w.gave_up[kOwner ? 0 : 1] = true;
}
Result nobody_rests_while_a_job_waits(const Options& options) {
  return explore(Program<RestingWorld>{{[](RestingWorld& w) {
                                          require(submit(w, 0, 1), "no room in an empty queue");
                                          w.event.notify();
                                          const bool second = submit(w, 1, 1);
                                          if (second) {
                                            w.event.notify();
                                          }
                                          w.submitted = second ? 3U : 1U;
                                        },
                                        look_once_and_rest<true>, look_once_and_rest<false>},
                                       [](RestingWorld& w) -> uint64_t {
                                         const uint32_t count = w.event.prepare();
                                         const bool rest =
                                             w.rests_at[0] == count || w.rests_at[1] == count;
                                         require(!rest || w.queues.pending() == 0,
                                                 "a worker rests, but a job waits");
                                         return account<1>(w) << 1 | (rest ? 1U : 0U);
                                       }},
                 options);
}

struct PresenceWorld : World<1> {
  detail::Presence<ModelSync> presence;
  Plain<bool> no_work{false};
};

// The submitting thread takes the owner for idle only if it is: not if the owner has the job that
// was submitted since it said so, but also if a thief has it.
Result idle_worker_has_nothing(const Options& options) {
  return explore(
      Program<PresenceWorld>{
          {[](PresenceWorld& w) {
             require(submit(w, 0, 1), "no room in an empty queue");
             w.submitted = 1;
             w.no_work = w.presence.has_no_work(w.queues, 0);
           },
           [](PresenceWorld& w) {
             w.presence.set_idle(w.queues.head(0), false);
             uint32_t job = 0;
             const auto busy = [&w](const Key&) {
               w.presence.set_busy();
               return true;
             };
             w.run[0] = w.queues.take_own(0, busy, job) == Queues<1>::Own::taken ? 1U : 0U;
             w.gave_up[0] = true;
           },
           [](PresenceWorld& w) { take_some<1, false, 1>(w); }},
          [](PresenceWorld& w) -> uint64_t {
            require(!w.no_work || w.run[0] == 0U, "a worker with a job passes for idle");
            require(!w.no_work || w.run[1] == 1U, "a job that waits is no work");
            return account<1>(w) << 1 | (w.no_work ? 1U : 0U);
          }},
      options);
}

struct Scenario {
  const char* name;
  std::function<Result(const Options&)> run;
};

const std::vector<Scenario>& scenarios() {
  static const std::vector<Scenario> all = {
      {"cells_are_reused", cells_are_reused},
      {"both_ends", both_ends},
      {"declined_job_goes_to_one_thief", declined_job_goes_to_one_thief},
      {"full_queue_takes_nothing", full_queue_takes_nothing},
      {"owner_sleeps_and_wakes", owner_sleeps_and_wakes},
      {"thief_sleeps_and_wakes", thief_sleeps_and_wakes},
      {"nobody_rests_while_a_job_waits", nobody_rests_while_a_job_waits},
      {"idle_worker_has_nothing", idle_worker_has_nothing},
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

TEST(Protocol, NoExecutionViolatesTheContract) {
  for (const auto& [scenario, result] : baseline()) {
    EXPECT_EQ(result.failure, "") << scenario->name;
    EXPECT_GT(result.executions, 0U) << scenario->name;
    std::printf("%-32s %9llu states %8llu executions %4zu outcomes\n", scenario->name,
                static_cast<unsigned long long>(result.states),
                static_cast<unsigned long long>(result.executions), result.outcomes.size());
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

// Without any one of the orders stronger than relaxed a program fails. The exception is the
// acquire of the claim, which phy.md 5.4 asks for: a worker reads the state with acquire before it
// decides, and that already covers the job.
TEST(Protocol, EveryOrderIsNecessary) {
  std::map<weak::Site, std::memory_order> sites;
  for (const Explored& explored : baseline()) {
    sites.insert(explored.result.sites.begin(), explored.result.sites.end());
  }
  int needed = 0;
  int covered = 0;
  for (const auto& [site, order] : sites) {
    if (site.file.find("src/common/exec/") == std::string::npos ||
        order == std::memory_order_relaxed) {
      continue;
    }
    const std::string noticed = find_failure({site, std::memory_order_relaxed});
    std::printf("%-20s weakened -> %s\n", describe(site).c_str(), noticed.c_str());
    const bool claim = sites.contains({site.file, site.line, true});
    EXPECT_NE(noticed.empty(), !claim) << describe(site);
    ++(claim ? covered : needed);
  }
  EXPECT_EQ(needed, 7);
  EXPECT_EQ(covered, 1);
}

// Load buffering is not explored; it needs a store without release that another thread reads
// without synchronization (weak_memory.h). `head` is such a store: thieves only use it to stop
// their search, and every cell below it is taken. The key words are such stores as well: a claim
// based on the key of a later job fails. So is the word of Presence: has_no_work() reads it again
// behind the acquire that decides.
TEST(Protocol, UnsynchronizedStoresAreHintsOnly) {
  std::map<weak::Site, int> stores;
  for (const Explored& explored : baseline()) {
    for (const weak::Site& site : explored.result.unsynchronized_stores) {
      ++stores[site];
    }
  }
  for (const auto& [site, count] : stores) {
    std::printf("%s in %d programs\n", describe(site).c_str(), count);
  }
  EXPECT_LE(stores.size(), 3U);
}

}  // namespace
}  // namespace gstack
