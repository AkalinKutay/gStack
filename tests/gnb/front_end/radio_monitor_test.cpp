// The table "Radyo durumu" of platform.md 1.3. 100 ms are 200 slots, 1 s is 2000 slots.

#include "gnb/front_end/radio_monitor.h"

#include <gtest/gtest.h>

namespace gstack::gnb {
namespace {

constexpr RadioStatus kRunning{RadioState::running, RestartCause::none};
constexpr RadioStatus kDegraded{RadioState::degraded, RestartCause::none};

TEST(RadioMonitor, ThreeLossesWithin100MsDegrade) {
  RadioMonitor monitor;
  EXPECT_TRUE(monitor.lose_slot(1000));
  EXPECT_TRUE(monitor.lose_slot(1001));
  EXPECT_EQ(monitor.update(1001), kRunning);
  EXPECT_TRUE(monitor.lose_slot(1199));  // the last slot of the 200 from 1000 on
  EXPECT_EQ(monitor.update(1199), kDegraded);
}

TEST(RadioMonitor, LossesFurtherApartDoNot) {
  RadioMonitor monitor;
  for (int64_t slot = 0; slot < 100'000; slot += 100) {
    EXPECT_TRUE(monitor.lose_slot(slot));
    EXPECT_EQ(monitor.update(slot), kRunning) << slot;
  }
}

TEST(RadioMonitor, ASlotIsLostOnce) {
  RadioMonitor monitor;
  EXPECT_TRUE(monitor.lose_slot(7));
  EXPECT_TRUE(monitor.lose_slot(5));
  EXPECT_FALSE(monitor.lose_slot(7));
  EXPECT_FALSE(monitor.lose_slot(5));
  EXPECT_EQ(monitor.update(8), kRunning);  // two slots, however many packets
  EXPECT_TRUE(monitor.lose_slot(6));
  EXPECT_EQ(monitor.update(8), kDegraded);
}

// Events of the device come later than the losses that radio-tx sees itself.
TEST(RadioMonitor, OrderDoesNotMatter) {
  RadioMonitor monitor;
  EXPECT_TRUE(monitor.lose_slot(900));
  EXPECT_TRUE(monitor.lose_slot(100));
  EXPECT_TRUE(monitor.lose_slot(299));
  EXPECT_EQ(monitor.update(900), kRunning);
  EXPECT_TRUE(monitor.lose_slot(200));
  EXPECT_EQ(monitor.update(900), kDegraded);
}

TEST(RadioMonitor, OverflowDegradesAtOnce) {
  RadioMonitor monitor;
  monitor.lose_reception(50);
  EXPECT_EQ(monitor.update(50), kDegraded);
}

TEST(RadioMonitor, OneSecondWithoutLossRecovers) {
  RadioMonitor monitor;
  monitor.lose_reception(50);
  EXPECT_EQ(monitor.update(2049), kDegraded);
  EXPECT_EQ(monitor.update(2050), kRunning);

  monitor.lose_reception(3000);
  EXPECT_EQ(monitor.update(3000), kDegraded);
  EXPECT_TRUE(monitor.lose_slot(4000));  // a single loss starts the second again
  EXPECT_EQ(monitor.update(5999), kDegraded);
  EXPECT_EQ(monitor.update(6000), kRunning);
}

TEST(RadioMonitor, OldLossesDoNotDegradeAgain) {
  RadioMonitor monitor;
  for (const int64_t slot : {10, 11, 12}) EXPECT_TRUE(monitor.lose_slot(slot));
  EXPECT_EQ(monitor.update(12), kDegraded);
  EXPECT_EQ(monitor.update(2012), kRunning);
  EXPECT_TRUE(monitor.lose_slot(2500));
  EXPECT_EQ(monitor.update(2500), kRunning);
}

TEST(RadioMonitor, FiftyLossesWithinASecondRestart) {
  RadioMonitor monitor;
  // 50 slots from 0 to 1999, the last one just within the second.
  for (int64_t n = 0; n < 49; ++n) EXPECT_TRUE(monitor.lose_slot(40 * n));
  EXPECT_EQ(monitor.update(1920), kDegraded);  // 5 of them within 100 ms
  EXPECT_TRUE(monitor.lose_slot(1999));
  const RadioStatus lost{RadioState::restart, RestartCause::tx_losses};
  EXPECT_EQ(monitor.update(1999), lost);
  EXPECT_EQ(monitor.update(100'000), lost);  // until reset()
  monitor.reset();
  EXPECT_EQ(monitor.update(100'000), kRunning);
  EXPECT_TRUE(monitor.lose_slot(1999));  // forgotten
}

TEST(RadioMonitor, FiftyLossesInMoreThanASecondDoNot) {
  RadioMonitor monitor;
  for (int64_t n = 0; n < 1000; ++n) {
    EXPECT_TRUE(monitor.lose_slot(41 * n));  // 50 of them span 2009 slots
    EXPECT_NE(monitor.update(41 * n).state, RadioState::restart) << n;
  }
  EXPECT_TRUE(monitor.lose_slot(0));  // older than all that count
}

TEST(RadioMonitor, TheFirstCauseStays) {
  RadioMonitor monitor;
  monitor.fail(RestartCause::no_data);
  monitor.fail(RestartCause::device_error);
  monitor.lose_reception(3);
  EXPECT_EQ(monitor.update(3), (RadioStatus{RadioState::restart, RestartCause::no_data}));
}

TEST(RadioMonitor, Names) {
  EXPECT_EQ(to_string(RadioState::degraded), "degraded");
  EXPECT_EQ(to_string(RestartCause::device_error), "device_error");
}

}  // namespace
}  // namespace gstack::gnb
