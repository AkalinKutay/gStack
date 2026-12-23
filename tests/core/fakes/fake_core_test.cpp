#include "tests/core/fakes/fake_core.h"

#include <gtest/gtest.h>

#include <functional>
#include <string>
#include <vector>

namespace gstack::core::fakes {
namespace {

TEST(FakeCoreTest, EventsRunInOrderAndAfterTheCall) {
  FakeCore core;
  std::vector<int> ran;
  core.post([&] {
    ran.push_back(1);
    core.post([&] { ran.push_back(3); });
    ran.push_back(11);
  });
  core.post([&] { ran.push_back(2); });
  EXPECT_TRUE(ran.empty());
  EXPECT_EQ(core.pending_events(), 2U);
  EXPECT_EQ(core.run_events(), 3U);
  EXPECT_EQ(ran, (std::vector<int>{1, 11, 2, 3}));
  EXPECT_EQ(core.run_events(), 0U);
}

TEST(FakeCoreDeathTest, EndlessOrNestedEventsAbort) {
  FakeCore core;
  std::function<void()> again = [&] { core.post(again); };
  EXPECT_DEATH(
      {
        core.post(again);
        core.run_events();
      },
      "the events never end");
  EXPECT_DEATH(
      {
        core.post([&] { core.run_events(); });
        core.run_events();
      },
      "called from an event");
}

TEST(FakeCoreDeathTest, NotificationsMustComeFromTheQueue) {
  FakeCore core;
  EXPECT_DEATH(core.record_event("x"), "was not posted");
  core.run_event([&] { core.record_event("posted"); });
  EXPECT_EQ(core.calls, std::vector<std::string>{"posted"});
  // On the stack of a direct call that a fake made while an event ran.
  EXPECT_DEATH(core.run_event([&] {
    const FakeCore::DirectCall direct(core);
    core.record_event("x");
  }),
               "was not posted");
}

TEST(FaultsTest, FailTheChosenCalls) {
  Faults faults;
  EXPECT_FALSE(faults.next());
  faults.fail(Errc::io_error, 2, 1);
  faults.fail(Errc::timeout);
  EXPECT_EQ(faults.pending(), 4U);
  EXPECT_FALSE(faults.next());
  EXPECT_EQ(faults.next().value().code, Errc::io_error);
  EXPECT_EQ(faults.next().value().code, Errc::io_error);
  EXPECT_EQ(faults.next().value().code, Errc::timeout);
  EXPECT_FALSE(faults.next());
}

}  // namespace
}  // namespace gstack::core::fakes
