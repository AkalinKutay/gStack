// The lock-free parts of common/trace under the weak memory model of tests/common/buffer: every
// execution of the small programs below is visited, on the source that production uses.

#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <vector>

#include "common/trace/detail/event_ring.h"
#include "common/trace/detail/request.h"
#include "tests/common/buffer/weak_memory.h"

namespace gstack::trace {
namespace {

using weak::explore;
using weak::ModelSync;
using weak::Options;
using weak::Program;
using weak::require;
using weak::Result;

using Ring = detail::EventRing<ModelSync>;

// The model has room for 8 atomic objects: a ring of two events and its count.
constexpr size_t kCapacity = 2;

struct RingWorld {
  static constexpr size_t kWords = kCapacity * Ring::kWordsPerEvent;

  // The words of the model have no default constructor.
  alignas(Ring::Word) std::array<std::byte, kWords * sizeof(Ring::Word)> memory{};
  Ring ring{construct()};

  std::span<Ring::Word> construct() {
    auto* const words = reinterpret_cast<Ring::Word*>(memory.data());
    for (size_t i = 0; i < kWords; ++i) {
      std::construct_at(words + i, uint64_t{0});
    }
    return {words, kWords};
  }
};

void write(Ring& ring, uint32_t n) {
  ring.write(n, Ring::pack_header(static_cast<uint16_t>(n), static_cast<uint8_t>(n), n), n);
}

// The reader gets only whole events, however often the writer goes round meanwhile.
template <uint32_t Events>
Result reader_gets_whole_events(const Options& options) {
  using World = RingWorld;
  const Program<World> program{
      {[](World& w) {
         for (uint32_t n = 1; n <= Events; ++n) {
           write(w.ring, n);
         }
       },
       [](World& w) {
         std::array<detail::Event, kCapacity> events{};
         const size_t n = w.ring.copy_newest(events, 0);
         for (size_t i = 0; i < n; ++i) {
           const detail::Event& e = events[i];
           require(e.slot == e.ticks && e.arg == e.ticks && e.id == e.ticks && e.phase == e.ticks,
                   "event mixed from two");
           require(e.ticks != 0, "event that was never written");
         }
         require(n < kCapacity, "the oldest event may be about to be overwritten");
       }},
      [](World& w) -> uint64_t {
        std::array<detail::Event, kCapacity> events{};
        const size_t n = w.ring.copy_newest(events, 0);
        require(n == kCapacity - 1, "events missing after the writer has ended");
        require(events[0].ticks == Events, "the newest event is missing");
        return n;
      }};
  return explore(program, options);
}

struct RequestWorld {
  detail::Request<ModelSync> request;
  weak::Plain<uint32_t> data{0};
};

const char* const kReasons[] = {"a", "b"};

// Two threads ask, the trace thread serves twice. A request is either served completely or still
// waits; it is never half there, which would block all later ones.
Result request_is_not_lost(const Options& options) {
  using World = RequestWorld;
  return explore(Program<World>{{[](World& w) {
                                   w.data = 7;
                                   w.request.post(kReasons[0], 1);
                                 },
                                 [](World& w) { w.request.post(kReasons[1], 2); },
                                 [](World& w) {
                                   for (int i = 0; i < 2; ++i) {
                                     if (const char* reason = w.request.reason()) {
                                       const uint64_t ticks = w.request.ticks();
                                       require(reason == kReasons[0] ? ticks == 1 : ticks == 2,
                                               "time of another request");
                                       if (reason == kReasons[0]) {
                                         require(w.data == 7, "stale data");
                                       }
                                       w.request.clear();
                                     }
                                   }
                                 }},
                                [](World& w) -> uint64_t {
                                  const bool waiting = w.request.ticks() != 0;
                                  require(waiting == (w.request.reason() != nullptr),
                                          "request without a reason");
                                  return waiting ? 1 : 0;
                                }},
                 options);
}

struct Scenario {
  const char* name;
  std::function<Result(const Options&)> run;
};

const std::vector<Scenario>& scenarios() {
  static const std::vector<Scenario> all = {
      {"reader_gets_whole_events<2>", reader_gets_whole_events<2>},
      {"reader_gets_whole_events<3>", reader_gets_whole_events<3>},
      {"request_is_not_lost", request_is_not_lost},
  };
  return all;
}

const std::vector<Result>& baseline() {
  static const std::vector<Result> shared = [] {
    std::vector<Result> all;
    for (const Scenario& scenario : scenarios()) {
      all.push_back(scenario.run({}));
    }
    return all;
  }();
  return shared;
}

std::string describe(const weak::Site& site) {
  return site.file.substr(site.file.find_last_of('/') + 1) + ":" + std::to_string(site.line) +
         (site.failure_order ? " (failure)" : "");
}

TEST(TraceModel, NoExecutionViolatesTheContract) {
  for (size_t i = 0; i < scenarios().size(); ++i) {
    const Result& result = baseline()[i];
    EXPECT_EQ(result.failure, "") << scenarios()[i].name;
    EXPECT_GT(result.executions, 0U) << scenarios()[i].name;
    std::printf("%-40s %9llu states %8llu executions\n", scenarios()[i].name,
                static_cast<unsigned long long>(result.states),
                static_cast<unsigned long long>(result.executions));
  }
}

// Every order stronger than relaxed is needed: without it one of the programs fails.
TEST(TraceModel, EveryOrderIsNecessary) {
  std::set<weak::Site> sites;
  for (const Result& result : baseline()) {
    for (const auto& [site, order] : result.sites) {
      if (site.file.find("src/common/trace/") != std::string::npos &&
          order != std::memory_order_relaxed) {
        sites.insert(site);
      }
    }
  }
  EXPECT_EQ(sites.size(), 12U);
  for (const weak::Site& site : sites) {
    const weak::Mutation mutation{site, std::memory_order_relaxed};
    Options options;
    options.mutation = &mutation;
    bool noticed = false;
    for (size_t i = 0; i < scenarios().size() && !noticed; ++i) {
      noticed = baseline()[i].sites.contains(site) && !scenarios()[i].run(options).failure.empty();
    }
    EXPECT_TRUE(noticed) << describe(site) << ": weaker order goes unnoticed";
  }
}

// The model leaves out load buffering, which needs such a store (weak_memory.h). The claim of
// Request is one of the read-modify-writes, which act on the latest value whatever the order.
TEST(TraceModel, NoStoreIsReadWithoutSynchronization) {
  for (const Result& result : baseline()) {
    for (const weak::Site& site : result.unsynchronized_stores) {
      ADD_FAILURE() << describe(site);
    }
  }
}

}  // namespace
}  // namespace gstack::trace
