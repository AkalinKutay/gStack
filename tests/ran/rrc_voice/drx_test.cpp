#include <gtest/gtest.h>

#include <algorithm>
#include <map>
#include <set>

#include "ran/rrc/ue/l2_config.h"
#include "ran/rrc/ue/voice_drx.h"
#include "tests/ran/rrc_codec/support.h"
#include "tests/ran/rrc_ue/network.h"

// DRX in a call: ran-protocols.md 2.11. The commands and events of ran-slot and ran-up are those of
// the fakes; the octets of the messages are in vectors_test.cpp.
namespace gstack::ran::rrc::test {
namespace {

// TS 38.321 V17.15.0 5.7: outside of the Active Time a UE sends neither periodic CSI nor SRS. The
// start of on-duration alone has to be enough for both.
TEST(DrxProfile, CoversCsiAndSrsOfEveryUe) {
  for (const uint16_t bandwidth : {uint16_t{20}, uint16_t{40}}) {
    const CellConfig cell = make_test_cell(bandwidth);
    std::map<uint16_t, int> ues_at;
    for (uint8_t u = 0; u <= kMaxPucchIndex; ++u) {
      SCOPED_TRACE(int{u});
      const UeL2Config ue = make_setup_config(cell, u, 1);
      const DrxConfig drx = voice_drx(ue);
      EXPECT_TRUE(drx.enabled);
      EXPECT_EQ(drx.long_cycle_ms, 40);
      EXPECT_EQ(drx.on_duration_ms, 10);
      EXPECT_EQ(drx.inactivity_ms, 10);
      EXPECT_EQ(drx.rtt_dl_symbols, 56);
      EXPECT_EQ(drx.rtt_ul_symbols, 56);
      EXPECT_EQ(drx.retx_dl_slots, 16);
      EXPECT_EQ(drx.retx_ul_slots, 16);
      ASSERT_LT(drx.start_offset_ms, 40);
      ++ues_at[drx.start_offset_ms];
      // Slots of 0.5 ms, over all the cycles in which the pattern repeats
      int csi = 0, srs = 0;
      for (int slot = 0; slot < 80; ++slot) {
        const bool on = (slot / 2 + 40 - drx.start_offset_ms) % 40 < drx.on_duration_ms;
        csi += on && slot % ue.csi.period_slots == ue.csi.offset_slots ? 1 : 0;
        srs += on && slot % ue.srs.period_slots == ue.srs.offset_slots ? 1 : 0;
      }
      EXPECT_EQ(csi, 1);
      EXPECT_EQ(srs, 1);
    }
    EXPECT_LE(std::max_element(ues_at.begin(), ues_at.end(),
                               [](const auto& a, const auto& b) { return a.second < b.second; })
                  ->second,
              6)
        << "too many of 36 UEs begin at once";
  }
}

class Drx : public testing::Test {
 protected:
  static Network::Options options(bool drx) {
    Network::Options options = Network::defaults();
    options.options.drx = drx;
    return options;
  }

  // Sessions 1 (5QI 9, DRB 1) and 2 (5QI 5, DRB 2)
  TestUe& phone(Network& net, const Bytes& capability = full_capability()) {
    if (!net.slot.cell_running()) net.start();
    TestUe& ue = net.add_ue();
    ue.capability = capability;
    net.secure(ue);
    net.set_up_session(ue, 1, {Network::flow(9, 9)});
    net.set_up_session(ue, 2, {Network::flow(5, 5)});
    return ue;
  }
  static void modify(Network& net, TestUe& ue, const std::vector<QosFlowSetup>& add,
                     const std::vector<Qfi>& release = {}) {
    SessionModify change{.id = 2,
                         .ambr = {},
                         .ul = {},
                         .security = {},
                         .add_or_modify = add,
                         .release = {},
                         .nas = {}};
    for (const Qfi qfi : release) change.release.push_back({qfi, {NgapCause::Group::Nas, 0}});
    net.deliver(ue, SessionModifyRequest{{change}});
    net.run();
  }
  // As ran-up reports it once a second
  static void pass(Network& net, TestUe& ue, int seconds, uint32_t active_drbs) {
    for (int i = 0; i < seconds; ++i) {
      net.pass(1000);
      UpEvent event{};
      event.type = UpEvent::Type::Activity;
      event.ue = ue.key;
      event.activity = {.idle_ms = 0, .active_drbs = active_drbs};
      net.up.send_event(event);
      net.run();
    }
    net.pass(20);
  }
  static bool is_on(const Network& net, const TestUe& ue) {
    EXPECT_EQ(net.slot.ue(ue.key).prepared, kNoUeConfig);
    return net.configs->view(net.slot.ue(ue.key).active).sched.drx.enabled;
  }
  static constexpr uint32_t kData = 1U << 1, kSignalling = 1U << 2, kVoice = 1U << 3;
};

TEST_F(Drx, IsForCallsAlone) {
  Network net(options(true));
  TestUe& ue = phone(net);
  pass(net, ue, 10, 0);
  EXPECT_FALSE(is_on(net, ue)) << "no call";
  modify(net, ue, {Network::voice(2)});
  EXPECT_TRUE(is_on(net, ue)) << "the data has been silent for long: one message for both";
  pass(net, ue, 10, kVoice | kSignalling);
  EXPECT_TRUE(is_on(net, ue));
  const size_t messages = ue.received.size();
  pass(net, ue, 1, kVoice | kData);
  EXPECT_FALSE(is_on(net, ue));
  EXPECT_EQ(ue.received.size(), messages + 1);
  pass(net, ue, 3, kVoice);
  EXPECT_FALSE(is_on(net, ue)) << "the data may go on";
  pass(net, ue, 1, kVoice | kData);
  pass(net, ue, 4, kVoice);
  EXPECT_FALSE(is_on(net, ue));
  EXPECT_EQ(ue.received.size(), messages + 1);
  pass(net, ue, 2, kVoice);
  EXPECT_TRUE(is_on(net, ue));
  EXPECT_EQ(ue.received.size(), messages + 2);
  modify(net, ue, {}, {2});
  EXPECT_FALSE(is_on(net, ue));
  EXPECT_EQ(ue.received.size(), messages + 3);
  EXPECT_TRUE(net.consistent(ue));
}

TEST_F(Drx, NotWithVideo) {
  Network net(options(true));
  TestUe& ue = phone(net);
  pass(net, ue, 6, 0);
  QosFlowSetup video = Network::flow(3, 2);
  video.qos.gfbr_dl = video.qos.gfbr_ul = 300'000;
  video.qos.mfbr_dl = video.qos.mfbr_ul = 300'000;
  modify(net, ue, {Network::voice(2)});
  EXPECT_TRUE(is_on(net, ue));
  modify(net, ue, {video});
  ASSERT_EQ(ue.drbs.size(), 4U);
  EXPECT_FALSE(is_on(net, ue));
  modify(net, ue, {}, {3});
  EXPECT_TRUE(is_on(net, ue));
}

TEST_F(Drx, NeedsTheUeAndTheScheduler) {
  Network with(options(true)), without(options(false));
  TestUe& simple = phone(with, minimal_capability());
  TestUe& full = phone(without);
  pass(with, simple, 6, 0);
  modify(with, simple, {Network::voice(2)});
  pass(with, simple, 6, kVoice);
  EXPECT_FALSE(is_on(with, simple)) << "long DRX is a capability (6.8.4)";
  pass(without, full, 6, 0);
  modify(without, full, {Network::voice(2)});
  pass(without, full, 6, kVoice);
  EXPECT_FALSE(is_on(without, full));
}

// A change that the UE hears nothing of cannot change its DRX.
TEST_F(Drx, StaysInASilentChange) {
  Network net(options(true));
  TestUe& ue = phone(net);
  modify(net, ue, {Network::voice(2)});
  EXPECT_FALSE(is_on(net, ue));
  // Meanwhile DRX is due, but the link is lost.
  pass(net, ue, 4, kVoice);
  net.fail_link(ue, L2Event::RlfCause::Dtx);
  net.pass(1500);
  net.deliver(ue, DownlinkNas{{}, Ambr{1'000'000, 1'000'000}});
  net.run();
  const size_t messages = ue.received.size();
  ue.send_nas({0x7E});  // the link is back
  net.run();
  EXPECT_TRUE(is_on(net, ue));
  EXPECT_EQ(ue.received.size(), messages + 1) << "for DRX, not for the limits";
  EXPECT_EQ(net.configs->view(net.slot.ue(ue.key).active).sched.ambr_dl, 1'000'000U);
  // The other way round
  net.deliver(ue, DownlinkNas{{}, Ambr{2'000'000, 1'000'000}});
  net.run();
  EXPECT_TRUE(is_on(net, ue));
  EXPECT_EQ(ue.received.size(), messages + 1);
}

// The UE has dropped its MAC configuration (TS 38.331 V17.18.0 5.3.7.3), so the first message
// after it has DRX again; a key refresh leaves it alone.
TEST_F(Drx, AfterANewKey) {
  Network net(options(true));
  TestUe& ue = phone(net);
  pass(net, ue, 6, 0);
  modify(net, ue, {Network::voice(2)});
  ASSERT_TRUE(is_on(net, ue));
  ue.reestablish();
  net.run();
  EXPECT_TRUE(is_on(net, ue));
  EXPECT_TRUE(net.consistent(ue));
  ue.next_k_gnb = ue.k_gnb;
  net.deliver(ue, ContextModificationRequest{.k_gnb = ue.next_k_gnb,
                                             .ue_ambr = std::nullopt,
                                             .security = std::nullopt,
                                             .new_guami = std::nullopt});
  net.run();
  EXPECT_TRUE(is_on(net, ue));
  EXPECT_TRUE(net.consistent(ue));
}

}  // namespace
}  // namespace gstack::ran::rrc::test
