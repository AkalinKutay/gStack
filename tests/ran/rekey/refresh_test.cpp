#include <gtest/gtest.h>

#include <algorithm>
#include <utility>
#include <vector>

#include "tests/ran/rrc_voice/gnb.h"

// A new key while a call goes on: ran-protocols.md 6.5, 6.8.6, 9.5. The UE derives its keys with
// OpenSSL alone from the text of TS 33.501; a packet arrives only if the gNB has the same ones in
// the same place of the stream.
namespace gstack::ran::rrc::test {
namespace {

using namespace ngap::test;

struct Rekey : testing::Test {
  Gnb gnb;
  TestUe& ue = gnb.attach();

  KeyOctets after(const KeyOctets& key) const {
    return horizontal_key(key, gnb.cell.phy.phys_cell_id, gnb.cell.phy.ssb_arfcn);
  }
  DrbId voice() const { return Gnb::drb_of(ue, Gnb::kIms, Gnb::kVoiceQfi).value(); }
  DrbId data() const { return Gnb::drb_of(ue, Gnb::kInternet, Gnb::kDataQfi).value(); }
  void expect_modified(uint8_t type = kSuccessful) {
    const Pdu answer = gnb.next(ue);
    EXPECT_EQ(answer.procedure, procedure::kContextModification);
    EXPECT_EQ(answer.type, type);
  }
};

// TS 33.501 V17.16.0 A.11 written out: FC = 0x70, PCI, ARFCN-DL of the SSB
TEST_F(Rekey, ByTheAmfDuringACall) {
  ASSERT_TRUE(gnb.start_call(ue));
  gnb.talk(ue, 4);
  const KeyOctets from_amf = key_of(0x21);
  gnb.request_new_key(ue, from_amf);
  expect_modified();
  EXPECT_EQ(gnb.cell.phy.phys_cell_id, 1);
  EXPECT_EQ(gnb.cell.phy.ssb_arfcn, 632640U);
  EXPECT_EQ(ue.k_gnb, kdf(from_amf, {0x70, 0x00, 0x01, 0x00, 0x02, 0x09, 0xA7, 0x40, 0x00, 0x03}))
      << "not the key of the AMF itself (TS 33.501 6.9.4.4)";
  EXPECT_EQ(gnb.air.next_counts(ue, voice()), (std::pair{0U, 0U})) << "4.5: RLC UM";
  EXPECT_EQ(gnb.air.next_counts(ue, data()), (std::pair{4U, 4U})) << "4.5: RLC AM";
  gnb.talk(ue, 4);
  gnb.end_call(ue);
  gnb.talk(ue);
}

// What is on its way when the UE changes over: 9.5, steps 1 to 7.
TEST_F(Rekey, WithDataOnItsWay) {
  ASSERT_TRUE(gnb.start_call(ue));
  gnb.talk(ue);
  ue.mode = Answer::Held;
  gnb.acknowledges_data = false;  // RLC AM of the UE is behind.
  const Bytes unconfirmed = gnb.next_sdu();
  gnb.send_dl(ue, Gnb::kInternet, Gnb::kDataQfi, unconfirmed);
  gnb.run();
  gnb.request_new_key(ue, key_of(0x33));
  ASSERT_TRUE(gnb.run_until([&] { return ue.held.has_value(); }));

  // DL: ran-up writes nothing until the barrier. UL: the UE goes on with the old key.
  const size_t at_ue = gnb.at_ues.size(), at_upf = gnb.n3.sent.size();
  std::vector<Bytes> down, up;
  for (int i = 0; i < 3; ++i) {
    for (const auto& [session, qfi] :
         {std::pair{Gnb::kInternet, Gnb::kDataQfi}, {Gnb::kIms, Gnb::kVoiceQfi}}) {
      gnb.send_dl(ue, session, qfi, down.emplace_back(gnb.next_sdu()));
      gnb.send_ul(ue, session, qfi, up.emplace_back(gnb.next_sdu()));
    }
  }
  gnb.run();
  EXPECT_EQ(gnb.at_ues.size(), at_ue);
  EXPECT_EQ(gnb.n3.sent.size(), at_upf + 6);

  // More of it is in the rings in front of the barriers and behind them when ran-up reads them.
  gnb.up_stands_still = true;
  for (int i = 0; i < 2; ++i) {
    gnb.send_ul(ue, Gnb::kIms, Gnb::kVoiceQfi, up.emplace_back(gnb.next_sdu()));
    gnb.send_ul(ue, Gnb::kInternet, Gnb::kDataQfi, up.emplace_back(gnb.next_sdu()));
  }
  ue.mode = Answer::AtOnce;
  ue.answer();
  gnb.run();
  for (int i = 0; i < 2; ++i) {
    gnb.send_ul(ue, Gnb::kIms, Gnb::kVoiceQfi, up.emplace_back(gnb.next_sdu()));
    gnb.send_ul(ue, Gnb::kInternet, Gnb::kDataQfi, up.emplace_back(gnb.next_sdu()));
  }
  gnb.up_stands_still = false;
  gnb.acknowledges_data = true;
  gnb.run();
  expect_modified();
  EXPECT_EQ(gnb.air.resent, 1U) << "4.5: with the same COUNT and the new key";
  std::vector<Bytes> got_down, got_up;
  for (size_t i = at_ue; i < gnb.at_ues.size(); ++i) got_down.push_back(gnb.at_ues[i].sdu);
  for (size_t i = at_upf; i < gnb.n3.sent.size(); ++i) got_up.push_back(gnb.n3.sent[i].sdu);
  for (std::vector<Bytes>* const list : {&down, &up, &got_down, &got_up}) {
    std::sort(list->begin(), list->end());
  }
  EXPECT_EQ(got_down, down) << "each once, none lost";
  EXPECT_EQ(got_up, up);
  gnb.talk(ue);
}

// 9.5, t304: the UE goes back to its old configuration and asks for its connection with the old
// C-RNTI and key. The key of the AMF comes into use afterwards, and the call goes on.
TEST_F(Rekey, FailsDuringACall) {
  ASSERT_TRUE(gnb.start_call(ue));
  gnb.talk(ue, 3);
  const KeyOctets before = ue.k_gnb;
  const Rnti c_rnti = ue.c_rnti;
  ue.misses_t304 = true;
  gnb.request_new_key(ue, key_of(0x44));
  ASSERT_TRUE(gnb.run_until([&] { return ue.in_refresh(); }));
  EXPECT_NE(ue.k_gnb, before);
  // What has no SN yet waits (4.5), as long as discardTimer lets it: 75 ms, and for SIP for ever.
  const Bytes speech = gnb.next_sdu(), sip = gnb.next_sdu();
  gnb.send_dl(ue, Gnb::kIms, Gnb::kVoiceQfi, speech);
  gnb.send_dl(ue, Gnb::kIms, Gnb::kSignallingQfi, sip);
  const size_t at_ue = gnb.at_ues.size();
  gnb.pass(1000);  // t304
  EXPECT_TRUE(gnb.is_silent(ue));
  EXPECT_EQ(gnb.state(ue), UeState::ReconfigPending);
  ue.misses_t304 = false;
  ue.expire_t304();
  EXPECT_EQ(ue.k_gnb, before);
  EXPECT_EQ(ue.c_rnti, c_rnti);
  expect_modified();
  EXPECT_EQ(ue.count("rrcReestablishment"), 1U);
  EXPECT_EQ(ue.k_gnb, after(key_of(0x44)));
  gnb.settle();
  ASSERT_EQ(gnb.at_ues.size(), at_ue + 1);
  EXPECT_EQ(gnb.at_ues.back().sdu, sip);
  gnb.talk(ue, 3);
  gnb.end_call(ue);
}

// Nobody hears of the UE again: T304 + T311 + 1 s, then the AMF ends the connection, and with it
// the call (ims.md 3.5).
TEST_F(Rekey, AndTheUeIsGone) {
  ASSERT_TRUE(gnb.start_call(ue));
  ue.misses_t304 = true;
  gnb.request_new_key(ue, key_of(0x45));
  ASSERT_TRUE(gnb.run_until([&] { return ue.in_refresh(); }));
  gnb.pass(4900);
  EXPECT_TRUE(gnb.is_silent(ue));
  gnb.pass(200);
  expect_modified(kUnsuccessful);
  EXPECT_EQ(gnb.next(ue).procedure, procedure::kContextReleaseRequest);
}

// 6.5: the radio fails during a call. The old K_gNB is the base of the new one.
TEST_F(Rekey, ByReestablishments) {
  ASSERT_TRUE(gnb.start_call(ue));
  for (int i = 0; i < 4; ++i) {
    gnb.talk(ue, 2);
    const KeyOctets before = ue.k_gnb;
    gnb.fail_link(ue, L2Event::RlfCause::RlcMaxRetx);
    gnb.send_dl(ue, Gnb::kInternet, Gnb::kDataQfi, gnb.next_sdu());
    gnb.pass(300);
    ue.reestablish();
    gnb.settle();
    EXPECT_EQ(gnb.state(ue), UeState::Active);
    EXPECT_EQ(ue.k_gnb, after(before));
    EXPECT_EQ(gnb.air.next_counts(ue, voice()), (std::pair{0U, 0U}));
  }
  gnb.talk(ue);
  gnb.end_call(ue);
  EXPECT_TRUE(gnb.is_silent(ue)) << "the core has not seen any of it";
}

// The radio fails while the call is set up, and nobody knows whether the UE has its DRB. It comes
// on another one, with the new key.
TEST_F(Rekey, WhileACallIsSetUp) {
  for (const bool applied : {false, true}) {
    SCOPED_TRACE(applied);
    const KeyOctets before = ue.k_gnb;
    ue.mode = Answer::Held;
    gnb.request_modify(ue, modify_transfer({kVoiceFlow}, {}), {0x7E, 0x51});
    ASSERT_TRUE(gnb.run_until([&] { return ue.held.has_value(); }));
    ue.mode = Answer::AtOnce;
    if (applied) {
      gnb.lose_uplink = true;
      ue.answer();
      gnb.lose_uplink = false;
    }
    ue.reestablish();
    EXPECT_EQ(gnb.modify_answer(ue, true),
              session_list({{Gnb::kIms, modify_response_transfer({Gnb::kVoiceQfi})}}));
    EXPECT_EQ(ue.k_gnb, after(before));
    EXPECT_EQ(ue.drbs.size(), 3U);
    EXPECT_EQ(gnb.air.next_counts(ue, voice()), (std::pair{0U, 0U}));
    gnb.talk(ue, 3);
    gnb.end_call(ue);
    gnb.talk(ue);
  }
}

// The UE asks for a call while its key changes.
TEST_F(Rekey, ACallWaitsForTheNewKey) {
  ue.mode = Answer::Held;
  gnb.request_new_key(ue, key_of(0x46));
  ASSERT_TRUE(gnb.run_until([&] { return ue.held.has_value(); }));
  gnb.request_modify(ue, modify_transfer({kVoiceFlow}, {}), {0x7E, 0x51});
  gnb.request_new_key(ue, key_of(0x47));
  ue.next_k_gnb = key_of(0x46);  // of the message that the UE holds
  EXPECT_TRUE(gnb.is_silent(ue));
  EXPECT_EQ(ue.drbs.size(), 2U);
  ue.answer();
  expect_modified();
  EXPECT_EQ(ue.k_gnb, after(key_of(0x46)));
  ASSERT_TRUE(gnb.run_until([&] { return ue.held.has_value(); }));
  ue.next_k_gnb = key_of(0x47);
  ue.mode = Answer::AtOnce;
  ue.answer();
  EXPECT_EQ(gnb.modify_answer(ue, true),
            session_list({{Gnb::kIms, modify_response_transfer({Gnb::kVoiceQfi})}}));
  expect_modified();
  EXPECT_EQ(ue.k_gnb, after(key_of(0x47)));
  gnb.talk(ue, 3);
}

// 6.8.6: the DRB of the internet gets another identity during a call; the key stays, COUNT is 0.
TEST_F(Rekey, IsNotNeededForADrbOfRlcAm) {
  ASSERT_TRUE(gnb.start_call(ue));
  gnb.talk(ue, 5);
  const KeyOctets before = ue.k_gnb;
  const DrbId old = data();
  UpEvent event{};
  event.type = UpEvent::Type::CountThreshold;
  event.ue = ue.key;
  event.session = Gnb::kInternet;
  event.drb = old;
  event.count = 0xFFF00000;
  ue.mode = Answer::Held;
  gnb.events.write(event);
  ASSERT_TRUE(gnb.run_until([&] { return ue.held.has_value(); }));
  // Until the UE has answered the old DRB carries both directions.
  gnb.talk(ue, 2);
  EXPECT_EQ(gnb.air.next_counts(ue, old), (std::pair{7U, 7U}));
  ue.mode = Answer::AtOnce;
  ue.answer();
  gnb.settle();
  EXPECT_NE(data(), old);
  EXPECT_EQ(ue.k_gnb, before);
  EXPECT_EQ(gnb.air.next_counts(ue, data()), (std::pair{0U, 0U}));
  gnb.talk(ue, 5);
  EXPECT_TRUE(gnb.is_silent(ue));
}

}  // namespace
}  // namespace gstack::ran::rrc::test
