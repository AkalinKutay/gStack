// The end of a thread's log ring under the weak memory model of tests/common/buffer: every
// execution of the program below is visited, on the source that production uses.

#include "common/log/detail/ring_end.h"

#include <gtest/gtest.h>

#include <atomic>
#include <cstdint>
#include <set>
#include <string>

#include "common/buffer/spsc_ring.h"
#include "tests/common/buffer/weak_memory.h"

namespace gstack::log {
namespace {

using weak::ModelSync;
using weak::Options;
using weak::Program;
using weak::require;
using weak::Result;

constexpr uint32_t kMessages = 2;

struct World {
  gstack::detail::SpscCore<uint32_t, kMessages, ModelSync> ring;
  detail::RingEnd<ModelSync> end;
};

// The reader may throw the ring away after drain() has returned true.
Result nothing_follows_the_end(const Options& options) {
  const Program<World> program{{[](World& w) {
                                  for (uint32_t n = 1; n <= kMessages; ++n) {
                                    require(w.ring.try_push(n), "ring full");
                                  }
                                  w.end.set();
                                },
                                [](World& w) {
                                  uint32_t last = 0;
                                  const auto take = [&](uint32_t n) {
                                    require(n == last + 1, "message lost or repeated");
                                    last = n;
                                  };
                                  for (int i = 0; i < 2; ++i) {
                                    if (w.end.drain<uint32_t>(w.ring, take)) {
                                      require(last == kMessages, "message after the end");
                                      return;
                                    }
                                  }
                                }}};
  return weak::explore(program, options);
}

TEST(RingEnd, NothingFollowsTheEnd) {
  const Result result = nothing_follows_the_end({});
  EXPECT_EQ(result.failure, "");
  EXPECT_GT(result.executions, 1U);
  EXPECT_TRUE(result.unsynchronized_stores.empty());
}

TEST(RingEnd, EveryOrderIsNecessary) {
  std::set<weak::Site> sites;
  for (const auto& [site, order] : nothing_follows_the_end({}).sites) {
    if (site.file.find("src/common/log/") != std::string::npos) {
      EXPECT_NE(order, std::memory_order_relaxed);
      sites.insert(site);
    }
  }
  EXPECT_EQ(sites.size(), 2U);
  for (const weak::Site& site : sites) {
    const weak::Mutation mutation{site, std::memory_order_relaxed};
    Options options;
    options.mutation = &mutation;
    EXPECT_NE(nothing_follows_the_end(options).failure, "") << "line " << site.line;
  }
}

}  // namespace
}  // namespace gstack::log
