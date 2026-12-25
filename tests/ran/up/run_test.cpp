// When the loop of ran-up sleeps, and for how long. The linker sends its epoll_wait() through here
// (--wrap in CMakeLists.txt), so nothing depends on when another thread runs.

#include <gtest/gtest.h>
#include <sys/epoll.h>

#include <algorithm>
#include <atomic>
#include <functional>
#include <vector>

#include "common/rt/guard.h"
#include "tests/ran/up/support.h"

namespace gstack::ran {
namespace {

using namespace test;
using Entity = FakePdcp::Entity;

std::function<void(int timeout_ms)>* sleeper = nullptr;  // takes the place of epoll_wait()

class RunLoop : public testing::Test {
 protected:
  void SetUp() override { sleeper = &on_sleep; }
  void TearDown() override { sleeper = nullptr; }

  void set_up_drb() {
    loop.write(add_session(kUe, kSession));
    loop.write(add_drb(kUe, kSession, kDrb, 1));
    loop.run();
  }
  void run() {
    const rt::RtScope scope;
    loop.up->run(stop);
  }
  void end() {
    stop = true;
    loop.wake->notify();
  }

  Loop loop;
  std::atomic<bool> stop{false};
  std::function<void(int timeout_ms)> on_sleep;
};

// Whoever writes a message or asks for the end notifies ran-up. If that happens during a turn,
// behind the place where the turn would have seen it, there is no sleep before the next turn.
TEST_F(RunLoop, ANotificationDuringATurnIsNotMissed) {
  set_up_drb();
  loop.pdcp.entity(kUe, kDrb).deliver({1}, 0);
  loop.n3.when_sent = [this] { end(); };  // the last work of a turn
  int sleeps = 0;
  on_sleep = [&](int) { ++sleeps; };
  run();
  EXPECT_EQ(loop.n3.sent.size(), 1U);
  EXPECT_EQ(sleeps, 0) << "after the notification";
}

TEST_F(RunLoop, WakesForTheTimersOfItsDrbs) {
  set_up_drb();
  Entity& drb = loop.pdcp.entity(kUe, kDrb);
  drb.ticks.clear();
  const uint64_t start = loop.time.now_us();
  int sleeps = 0;
  on_sleep = [&](int timeout_ms) {
    EXPECT_GE(timeout_ms, 0);
    EXPECT_LE(timeout_ms, 1);
    loop.time.advance_us(timeout_ms == 0 ? 1 : 1000 * static_cast<uint64_t>(timeout_ms));
    if (++sleeps == 100 || HasFailure()) {
      end();
    }
  };
  run();
  EXPECT_GE(drb.ticks.size() + 1, (loop.time.now_us() - start) / 1000);
}

TEST_F(RunLoop, SleepsLongWithoutDrbs) {
  std::vector<int> timeouts;
  on_sleep = [&](int timeout_ms) {
    timeouts.push_back(timeout_ms);
    loop.time.advance_us(1000 * static_cast<uint64_t>(std::max(timeout_ms, 1)));
    if (timeouts.size() == 5) {
      end();
    }
  };
  run();
  EXPECT_EQ(timeouts, (std::vector<int>(5, 1000)));  // IN3Port::tick() comes once a second
  EXPECT_EQ(loop.n3.ticks.size(), 5U);
}

// The rest of a DRB that is gone: no timer is left that would bring it to N3.
TEST_F(RunLoop, WakesWhenThePacketsOfAClosedDrbMayGo) {
  set_up_drb();
  // One transport block, or most of them would be refused
  Pool transport(16'384, 1);
  const BufferPtr block = (*transport).try_acquire();
  loop.pdcp.entity(kUe, kDrb).when_closed = [&](Entity& entity) {
    const rt::RtExemption exempt;
    for (uint32_t i = 0; i < 2000; ++i) {
      BufferView sdu(block, 8 * i, 5);
      sdu.bytes()[0] = 0x80 | kQfi;
      std::copy_n(be32(i).begin(), 4, sdu.bytes().begin() + 1);
      entity.sink.on_drb_sdu(entity.bearer, i, BufferPtr::adopt(sdu.share()));
    }
  };
  loop.write(command(UpCommand::Type::RemoveUe, kUe));
  const uint64_t start = loop.time.now_us();
  uint64_t last_sent_us = start;
  loop.n3.when_sent = [&] { last_sent_us = loop.time.now_us(); };
  int sleeps = 0;
  on_sleep = [&](int timeout_ms) {
    loop.time.advance_us(1000 * static_cast<uint64_t>(std::max(timeout_ms, 1)));
    if (loop.n3.sent.size() == 2000 || ++sleeps == 100) {
      end();
    }
  };
  run();
  ASSERT_EQ(loop.n3.sent.size(), 2000U);
  EXPECT_LE(last_sent_us - start, 12'000U);  // 1024 at once, 976 more in 9 ms
  EXPECT_FALSE(loop.n3.has_tunnel(kUe, kSession));
}

}  // namespace
}  // namespace gstack::ran

// The name is fixed by the --wrap option of the linker.
// NOLINTBEGIN(bugprone-reserved-identifier)
extern "C" {

int __real_epoll_wait(int epoll, epoll_event* events, int max_events, int timeout_ms);

[[gnu::used]] int __wrap_epoll_wait(int epoll, epoll_event* events, int max_events,
                                    int timeout_ms) {
  if (gstack::ran::sleeper == nullptr) {
    return __real_epoll_wait(epoll, events, max_events, timeout_ms);
  }
  const gstack::rt::RtExemption exempt;
  (*gstack::ran::sleeper)(timeout_ms);
  return 0;
}

}  // extern "C"
// NOLINTEND(bugprone-reserved-identifier)
