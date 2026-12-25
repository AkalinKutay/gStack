#include <gtest/gtest.h>

#include <map>
#include <utility>
#include <vector>

#include "tests/ran/rrc_voice/gnb.h"

// Calls as the AMF, the UEs and the UPF see them: ran-protocols.md 2.4.1, 6.4, 6.8, 7.2 and the
// flows of ims.md 3.
namespace gstack::ran::rrc::test {
namespace {

using namespace ngap::test;

Octets modified(const std::vector<unsigned>& flows, const std::vector<FailedFlow>& failed = {}) {
  return session_list({{Gnb::kIms, modify_response_transfer(flows, failed)}});
}
Octets refused(Cause cause) { return session_list({{Gnb::kIms, unsuccessful_transfer(cause)}}); }

TEST(Call, OfTwoPhones) {
  Gnb gnb;
  TestUe& caller = gnb.attach();
  TestUe& callee = gnb.attach();
  for (int i = 0; i < 3; ++i) {
    ASSERT_TRUE(gnb.start_call(callee));  // ims.md 3.2: the PCF begins with it
    ASSERT_TRUE(gnb.start_call(caller));
    gnb.talk(caller, 5);
    gnb.talk(callee, 5);
    gnb.end_call(caller);
    gnb.talk(callee);
    gnb.end_call(callee);
    gnb.talk(caller);
  }
}

// ims.md 3.3: on hold the gates are closed, in the UPF. The gNB hears nothing of it.
TEST(Call, OnHold) {
  Gnb gnb;
  TestUe& ue = gnb.attach();
  ASSERT_TRUE(gnb.start_call(ue));
  gnb.talk(ue, 5);
  const DrbId drb = Gnb::drb_of(ue, Gnb::kIms, Gnb::kVoiceQfi).value();
  const std::pair<uint32_t, uint32_t> counts = gnb.air.next_counts(ue, drb);
  EXPECT_EQ(counts, (std::pair{5U, 5U}));
  gnb.pass(60'000);
  EXPECT_EQ(gnb.state(ue), UeState::Active) << "6.4: longer than the inactivity timer";
  // The one who holds sends music; nothing comes back.
  for (int i = 0; i < 100; ++i) {
    gnb.send_ul(ue, Gnb::kIms, Gnb::kVoiceQfi, gnb.next_sdu());
    gnb.pass(20);
  }
  EXPECT_EQ(gnb.n3.sent.back().qfi, Gnb::kVoiceQfi);
  gnb.pass(20'000);
  EXPECT_TRUE(gnb.is_silent(ue));
  EXPECT_EQ(gnb.air.next_counts(ue, drb), (std::pair{5U, 105U}));
  gnb.talk(ue);
  gnb.end_call(ue);
  gnb.pass(11'000);
  EXPECT_EQ(gnb.next(ue).procedure, procedure::kContextReleaseRequest);
}

// The call wants more in the middle, and something that cannot be.
TEST(Call, IsModified) {
  Gnb gnb;
  TestUe& ue = gnb.attach();
  ASSERT_TRUE(gnb.start_call(ue));
  const size_t messages = ue.received.size();
  N2Flow voice = kVoiceFlow;
  voice.gfbr_dl = voice.gfbr_ul = 56'000;  // within kBps8
  gnb.request_modify(ue, modify_transfer({voice}, {}));
  EXPECT_EQ(gnb.modify_answer(ue, true), modified({2}));
  EXPECT_EQ(ue.received.size(), messages) << "10.3: the UE hears nothing of the rates";
  voice.gfbr_ul = 100'000;
  gnb.request_modify(ue, modify_transfer({voice}, {}));
  EXPECT_EQ(gnb.modify_answer(ue, true), modified({2}));
  EXPECT_EQ(ue.received.size(), messages + 1) << "a higher prioritisedBitRate";
  gnb.talk(ue);

  const auto config_of_call = [&] {
    const UeL2Config& config = gnb.configs->view(gnb.slot.ue(ue.key).active);
    return config.channels[config.channels.size() - 1].qos;
  };
  EXPECT_EQ(config_of_call().gfbr_ul, 100'000U);
  // 6.8.3: another DRB would be needed.
  N2Flow other = kVoiceFlow;
  other.five_qi = 4;  // RLC AM
  gnb.request_modify(ue, modify_transfer({other}, {}), {0x7E, 0x53});
  EXPECT_EQ(gnb.modify_answer(ue, false), refused(kNotSupported5qi));
  EXPECT_EQ(config_of_call().five_qi, 1);
  EXPECT_NE(ue.nas.back(), (Bytes{0x7E, 0x53}));
  // One of two works: the session is modified, and the UE gets the NAS message.
  other.qfi = 3;
  other.five_qi = 1;
  other.gfbr_dl = 100'000'000;
  voice.gfbr_ul = 44'100;
  gnb.request_modify(ue, modify_transfer({voice, other}, {}), {0x7E, 0x54});
  EXPECT_EQ(gnb.modify_answer(ue, true), modified({2}, {{3, kNoRadioResources}}));
  EXPECT_EQ(ue.nas.back(), (Bytes{0x7E, 0x54}));
  gnb.talk(ue);
}

// 2.4.1: the sum of GFBR / rate stays below 0.7 for the cell as a whole.
TEST(Call, IsRefusedByAFullCell) {
  Gnb gnb;
  std::vector<TestUe*> ues;
  for (int i = 0; i < 4; ++i) {
    TestUe& ue = *ues.emplace_back(&gnb.attach());
    // Good and bad places in the cell: 0.1 and 0.249 for 44.1 kbit/s
    const uint32_t kbps = i % 2 == 0 ? 441 : 177;
    gnb.send_event(ue, L2Event::Type::LinkRate,
                   [&](L2Event& event) { event.link_rate = {.dl_kbps = 20'000, .ul_kbps = kbps}; });
  }
  EXPECT_TRUE(gnb.start_call(*ues[0]));  // 0.1
  EXPECT_TRUE(gnb.start_call(*ues[1]));  // 0.35
  EXPECT_TRUE(gnb.start_call(*ues[3]));  // 0.6
  EXPECT_TRUE(gnb.start_call(*ues[2]));  // 0.698
  N2Flow second = kVoiceFlow;
  second.qfi = 3;
  EXPECT_FALSE(gnb.start_call(*ues[0], second));
  for (TestUe* const ue : ues) gnb.talk(*ue);
  // Its place is free as soon as a call ends.
  gnb.end_call(*ues[1]);
  EXPECT_TRUE(gnb.start_call(*ues[0], second));
  EXPECT_FALSE(gnb.start_call(*ues[1])) << "0.55 + 0.25";
  // A better place in the cell
  gnb.send_event(*ues[1], L2Event::Type::LinkRate,
                 [](L2Event& event) { event.link_rate = {.dl_kbps = 20'000, .ul_kbps = 1000}; });
  EXPECT_TRUE(gnb.start_call(*ues[1]));
  for (TestUe* const ue : ues) gnb.talk(*ue);
}

// 2.4.1, TS 38.413 8.2.4: ran-up counts the losses in the UL, ran-slot tells of the rest, and the
// AMF hears of the flow once each way.
TEST(Call, NotifiesTheCore) {
  Gnb gnb;
  TestUe& ue = gnb.attach();
  N2Flow voice = kVoiceFlow;
  voice.notification_control = true;
  ASSERT_TRUE(gnb.start_call(ue, voice));
  const DrbId drb = Gnb::drb_of(ue, Gnb::kIms, Gnb::kVoiceQfi).value();
  const auto speak = [&](int ms, int lost_of_10) {
    for (int i = 0; i < ms / 20; ++i) {
      const Bytes sdu = gnb.next_sdu();
      if (i % 10 < lost_of_10) {
        static_cast<void>(gnb.air.send(ue, drb, Gnb::kVoiceQfi, sdu));  // into the void
      } else {
        gnb.send_ul(ue, Gnb::kIms, Gnb::kVoiceQfi, sdu);
      }
      gnb.pass(20);
    }
  };
  const auto expect_notify = [&](bool fulfilled) {
    const Pdu notify = gnb.next(ue);
    EXPECT_EQ(notify.procedure, procedure::kSessionNotify);
    EXPECT_EQ(notify.value(ie::kSessionsNotify),
              session_list({{Gnb::kIms, notify_transfer({{Gnb::kVoiceQfi, fulfilled}})}}));
  };
  const auto slot_reports = [&](L2Event::Type type) {
    gnb.send_event(ue, type, [&](L2Event& event) { event.lcid = drb_lcid(drb); });
    gnb.run();
  };
  speak(6000, 0);
  EXPECT_TRUE(gnb.is_silent(ue));
  speak(4000, 1);  // 10 %, the PER of 5QI 1 is 1 %
  expect_notify(false);
  slot_reports(L2Event::Type::GbrNotFulfilled);
  speak(6000, 0);  // ran-up has seen two good windows
  EXPECT_TRUE(gnb.is_silent(ue)) << "but ran-slot is not content";
  slot_reports(L2Event::Type::GbrFulfilled);
  expect_notify(true);
  gnb.end_call(ue);
  EXPECT_TRUE(gnb.is_silent(ue));
}

// The session goes with the call in it.
TEST(Call, EndsWithItsSession) {
  Gnb gnb;
  TestUe& ue = gnb.attach();
  ASSERT_TRUE(gnb.start_call(ue));
  Per list;
  list.number(0, 1).bits(0, 2).number(Gnb::kIms, 1).string(cause_transfer(kNasNormalRelease));
  gnb.amf_sends(
      ue, procedure::kSessionRelease, kReject,
      {{ie::kNasPdu, kIgnore, nas({0x7E, 0x55})}, {ie::kSessionsRelease, kReject, list.done()}});
  const Pdu answer = gnb.next(ue);
  EXPECT_EQ(answer.procedure, procedure::kSessionRelease);
  EXPECT_FALSE(answer.value(ie::kSessionsReleased).empty());
  EXPECT_EQ(ue.drbs.size(), 1U);
  EXPECT_FALSE(gnb.n3.has_tunnel(ue.key, Gnb::kIms));
  gnb.talk(ue);
}

// TS 38.413 V17.15.0 8.2.3: a request without anything to do, while another one is open
TEST(Call, RequestsOverlap) {
  Gnb gnb;
  TestUe& ue = gnb.attach();
  ue.mode = Answer::Held;
  gnb.request_modify(ue, modify_transfer({kVoiceFlow}, {}), {0x7E, 0x51});
  ASSERT_TRUE(gnb.run_until([&] { return ue.held.has_value(); }));
  // The flow is not there yet, so NGAP cannot say what becomes of this one.
  gnb.request_modify(ue, modify_request_transfer({}, {Gnb::kVoiceQfi}, {}));
  gnb.request_modify(ue, modify_request_transfer({}, {33}, {}));
  gnb.request_modify(ue, modify_transfer({}, {Gnb::kVoiceQfi}));
  EXPECT_TRUE(gnb.is_silent(ue));
  ue.mode = Answer::AtOnce;
  ue.answer();
  EXPECT_EQ(gnb.modify_answer(ue, true), modified({2}));
  EXPECT_EQ(gnb.modify_answer(ue, true), modified({2}));
  EXPECT_EQ(gnb.modify_answer(ue, false), refused(kUnknownFlow));
  EXPECT_EQ(gnb.modify_answer(ue, true), modified({}));
  EXPECT_EQ(ue.drbs.size(), 2U);
  gnb.talk(ue);
}

// 6.8.4: the question may be the first message of the AMF, and it may not know the capabilities.
TEST(CapabilityCheck, WaitsForTheUe) {
  Gnb gnb;
  gnb.go_on_air();
  TestUe& ue = gnb.add_ue();
  ue.capability = minimal_capability();
  ue.connect();
  ASSERT_TRUE(gnb.run_until([&] { return !gnb.amf.received.empty(); }));
  const uint16_t stream = gnb.amf.received.front().stream;
  gnb.amf.received.clear();
  const std::vector<Ie> ids{{ie::kAmfUeId, kReject, amf_id(77)},
                            {ie::kRanUeId, kReject, ran_id(0)}};
  gnb.amf.send(stream, {kInitiating, procedure::kCapabilityCheck, kReject, ids});
  gnb.settle();
  EXPECT_TRUE(gnb.amf.received.empty()) << "TS 33.501 6.5.3";

  Per guami, security;
  put_guami(guami, kPlmn, 1, 1, 0);
  security.bits(0, 2);
  for (const unsigned algorithms : {0xE000U, 0xE000U, 0U, 0U}) {
    security.bits(0, 1).bits(algorithms, 16);
  }
  Pdu setup{kInitiating, procedure::kInitialContextSetup, kReject, ids};
  setup.ies.push_back({ie::kGuami, kReject, guami.done()});
  setup.ies.push_back({ie::kAllowedNssai, kReject, {0x00, 0x01}});
  setup.ies.push_back({ie::kSecurityCapabilities, kReject, security.done()});
  setup.ies.push_back({ie::kSecurityKey, kReject, Octets(ue.k_gnb.begin(), ue.k_gnb.end())});
  gnb.amf.send(stream, setup);
  std::map<uint8_t, Pdu> answers;
  ASSERT_TRUE(gnb.run_until([&] { return gnb.amf.received.size() == 3; }));
  for (const Amf::Message& message : gnb.amf.received) {
    const Pdu pdu = parse(message.octets).value_or(Pdu{});
    answers.insert_or_assign(pdu.procedure, pdu);
  }
  EXPECT_TRUE(answers.contains(procedure::kInitialContextSetup));
  EXPECT_TRUE(answers.contains(procedure::kCapabilityInfo));
  ASSERT_TRUE(answers.contains(procedure::kCapabilityCheck));
  EXPECT_EQ(answers.at(procedure::kCapabilityCheck).value(ie::kImsVoice), enumerated(1, 1))
      << "without voice over NR";
}

}  // namespace
}  // namespace gstack::ran::rrc::test
