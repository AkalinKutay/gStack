#include <gtest/gtest.h>

#include <utility>
#include <vector>

#include "tests/ran/rrc_ue/network.h"

// Notification control when the flow changes: ran-protocols.md 2.4.1, TS 23.501 V17.15.0
// 5.7.2.4.1a. ran-slot and ran-up report changes only, and what they reported last stays valid.
namespace gstack::ran::rrc::test {
namespace {

using Flows = std::vector<std::pair<Qfi, bool>>;

class Notification : public testing::Test {
 protected:
  void start(uint8_t five_qi, bool control = true) {
    flow = Network::flow(1, five_qi);
    flow.qos.gfbr_dl = flow.qos.gfbr_ul = 50'000;
    flow.qos.mfbr_dl = flow.qos.mfbr_ul = 100'000;
    flow.qos.notification_control = control;
    modify();
  }
  void modify() {
    SessionModify change{};
    change.id = 1;
    change.add_or_modify = {flow};
    net.deliver(ue, SessionModifyRequest{{change}});
    net.run();
    ASSERT_TRUE(net.ngap.session_modifies.back().sessions.at(0).ok);
  }
  void slot_reports(bool fulfilled, DrbId drb = 2) {
    net.send_event(ue, fulfilled ? L2Event::Type::GbrFulfilled : L2Event::Type::GbrNotFulfilled,
                   [&](L2Event& event) { event.lcid = drb_lcid(drb); });
    net.run();
  }
  void up_reports(bool fulfilled, DrbId drb = 2) {
    net.send_up_event(
        ue, fulfilled ? UpEvent::Type::UlPerFulfilled : UpEvent::Type::UlPerNotFulfilled, 1, drb);
  }
  // What the AMF has got since the last call
  std::vector<bool> notified() {
    std::vector<bool> all;
    for (; seen_ < net.ngap.notifications.size(); ++seen_) {
      const SessionNotify& notify = net.ngap.notifications[seen_];
      EXPECT_EQ(notify.ue, ue.key);
      EXPECT_EQ(notify.id, 1);
      EXPECT_EQ(notify.flows.size(), 1U);
      EXPECT_EQ(notify.flows.at(0).first, 1);
      all.push_back(notify.flows.at(0).second);
    }
    return all;
  }

  static constexpr uint32_t kVerdictMs = 6000;  // three windows of 2 s
  Network net;
  TestUe& ue = net.active_ue();
  QosFlowSetup flow{};

 private:
  size_t seen_ = 0;
};

using Said = std::vector<bool>;

// NOTE 3: "the NG-RAN restarts the check according to the updated QoS profile."
TEST_F(Notification, StartsAgainWithNewParameters) {
  start(1);
  slot_reports(false);
  EXPECT_EQ(notified(), Said{false});
  flow.qos.gfbr_dl = 40'000;
  modify();
  net.pass(kVerdictMs - 100);
  EXPECT_EQ(notified(), Said{});
  net.pass(200);
  EXPECT_EQ(notified(), Said{false}) << "it is not better with the new ones";
  slot_reports(true);
  EXPECT_EQ(notified(), Said{true});
}

TEST_F(Notification, TheNewParametersAreFulfilled) {
  start(1);
  slot_reports(false);
  up_reports(false);
  EXPECT_EQ(notified(), Said{false});
  flow.qos.gfbr_dl = 40'000;
  modify();
  net.pass(4000);
  up_reports(true);
  EXPECT_EQ(notified(), Said{}) << "ran-slot has not decided yet";
  slot_reports(true);
  net.pass(2 * kVerdictMs);
  EXPECT_EQ(notified(), Said{}) << "the core believes that already";
  up_reports(false);
  EXPECT_EQ(notified(), Said{false});
}

TEST_F(Notification, AFreshFaultDoesNotWait) {
  start(1);
  slot_reports(false);
  flow.qos.gfbr_dl = 60'000;
  modify();
  EXPECT_EQ(notified(), Said{false});
  up_reports(false);
  EXPECT_EQ(notified(), Said{false});
  net.pass(2 * kVerdictMs);
  EXPECT_EQ(notified(), Said{});
}

// The same parameters again change nothing.
TEST_F(Notification, GoesOnWithTheSameParameters) {
  start(1);
  slot_reports(false);
  modify();
  net.pass(2 * kVerdictMs);
  EXPECT_EQ(notified(), Said{false});
  slot_reports(true);
  EXPECT_EQ(notified(), Said{true});
}

// The request for notifications comes when the flow is in trouble already.
TEST_F(Notification, IsAskedForLater) {
  start(1, false);
  slot_reports(false);
  net.pass(2 * kVerdictMs);
  EXPECT_EQ(notified(), Said{});
  flow.qos.notification_control = true;
  modify();
  net.pass(kVerdictMs + 100);
  EXPECT_EQ(notified(), Said{false});
  flow.qos.notification_control = false;
  modify();
  slot_reports(true);
  net.pass(2 * kVerdictMs);
  EXPECT_EQ(notified(), Said{}) << "nobody asks any more";
}

// 6.8.6: ran-slot and ran-up know nothing of the DRB before, and they start with "fulfilled".
TEST_F(Notification, OutlivesAReplacementOfTheDrb) {
  for (const bool better : {true, false}) {
    SCOPED_TRACE(better);
    const DrbId old = better ? 2 : 3, next = better ? 3 : 4;
    if (better) start(4);
    ASSERT_TRUE(ue.drbs.at(old).am);
    slot_reports(false, old);
    EXPECT_EQ(notified(), Said{false});
    net.send_up_event(ue, UpEvent::Type::CountThreshold, 1, old, 0xFFF00000);
    ASSERT_TRUE(ue.drbs.contains(next));
    net.pass(2000);
    if (!better) slot_reports(false, next);
    net.pass(2 * kVerdictMs);
    EXPECT_EQ(notified(), better ? Said{true} : Said{});
  }
  slot_reports(true, 4);
  EXPECT_EQ(notified(), Said{true});
}

TEST_F(Notification, EndsWithTheFlow) {
  start(1);
  slot_reports(false);
  flow.qos.gfbr_dl = 40'000;
  modify();
  SessionModify change{};
  change.id = 1;
  change.release = {{1, {NgapCause::Group::Nas, 0}}};
  net.deliver(ue, SessionModifyRequest{{change}});
  net.run();
  net.pass(2 * kVerdictMs);
  EXPECT_EQ(notified(), Said{false}) << "before the change";
  // Another call starts anew.
  start(1);
  slot_reports(false, 3);
  EXPECT_EQ(notified(), Said{false});
}

}  // namespace
}  // namespace gstack::ran::rrc::test
