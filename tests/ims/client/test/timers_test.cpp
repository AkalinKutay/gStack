#include "tests/ims/client/timers.h"

#include <gtest/gtest.h>

#include <chrono>
#include <memory>
#include <string>

namespace gstack::ims_client {
namespace {

using std::chrono::seconds;

TEST(Timers, RunInOrderWithTheTimeTheyWereSetFor) {
  TimerQueue queue({});
  std::string log;
  Timer a(queue);
  Timer b(queue);
  Timer c(queue);
  a.start(seconds(3), [&] { log += 'a'; });
  b.start(seconds(1), [&] {
    log += 'b';
    EXPECT_EQ(queue.now().time_since_epoch(), seconds(1));
    c.start(seconds(1), [&] { log += 'c'; });
  });
  EXPECT_EQ(queue.next()->time_since_epoch(), seconds(1));
  queue.advance_to(TimerQueue::Clock::time_point(seconds(3)));
  EXPECT_EQ(log, "bca");
  EXPECT_FALSE(queue.next());
}

TEST(Timers, StopWithTheirOwner) {
  TimerQueue queue({});
  bool ran = false;
  auto timer = std::make_unique<Timer>(queue);
  timer->start(seconds(1), [&] { ran = true; });
  EXPECT_TRUE(timer->running());
  timer->start(seconds(2), [&] { ran = true; });
  EXPECT_EQ(queue.next()->time_since_epoch(), seconds(2));
  timer.reset();
  queue.advance_to(TimerQueue::Clock::time_point(seconds(5)));
  EXPECT_FALSE(ran);
}

TEST(Timers, ACallbackMayDestroyItsTimer) {
  TimerQueue queue({});
  auto timer = std::make_unique<Timer>(queue);
  std::string text = "kept";
  timer->start(seconds(1), [&timer, copy = text, &text] {
    timer.reset();
    text = copy + " after";
  });
  queue.advance_to(TimerQueue::Clock::time_point(seconds(1)));
  EXPECT_EQ(text, "kept after");
}

}  // namespace
}  // namespace gstack::ims_client
