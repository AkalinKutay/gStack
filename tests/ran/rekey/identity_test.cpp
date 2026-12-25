#include <gtest/gtest.h>

#include <array>
#include <random>
#include <set>
#include <utility>

#include "tests/ran/rrc_voice/gnb.h"

// TS 38.331 V17.18.0 5.3.1.2: no COUNT comes twice with one key and one DRB identity
// (ran-protocols.md 6.8.6). UeDrbs keeps every PDU that was on the air and fails the test if two of
// them share key, identity, direction and COUNT; CheckedPdcp does the same for the SRBs.
namespace gstack::ran::rrc::test {
namespace {

TEST(Identity, AHundredCallsOneAfterTheOther) {
  Gnb gnb;
  TestUe& ue = gnb.attach();
  std::set<std::pair<KeyOctets, DrbId>> used;
  std::set<KeyOctets> keys{ue.k_gnb};
  const auto use = [&](PduSessionId session, Qfi qfi) {
    return used.emplace(ue.k_gnb, Gnb::drb_of(ue, session, qfi).value()).second;
  };
  size_t calls_with_key = 0;
  for (int call = 1; call <= 100; ++call) {
    SCOPED_TRACE(call);
    const KeyOctets before = ue.k_gnb;
    ASSERT_TRUE(gnb.start_call(ue));
    EXPECT_EQ(ue.k_gnb, before) << "a refresh waits for the end of the call";
    EXPECT_TRUE(use(Gnb::kIms, Gnb::kVoiceQfi)) << "the identity had a call with this key before";
    const DrbId drb = Gnb::drb_of(ue, Gnb::kIms, Gnb::kVoiceQfi).value();
    EXPECT_EQ(gnb.air.next_counts(ue, drb), (std::pair{0U, 0U}));
    gnb.talk(ue, 3);
    ++calls_with_key;
    gnb.end_call(ue);
    if (ue.k_gnb == before) continue;
    // 29 identities, two of them for the data and the signalling; the refresh comes when fewer than
    // four are unused.
    EXPECT_EQ(calls_with_key, 24U);
    calls_with_key = 0;
    EXPECT_EQ(ue.k_gnb, horizontal_key(before, gnb.cell.phy.phys_cell_id, gnb.cell.phy.ssb_arfcn))
        << "TS 33.501 A.11";
    EXPECT_TRUE(keys.insert(ue.k_gnb).second);
    EXPECT_TRUE(use(Gnb::kInternet, Gnb::kDataQfi) && use(Gnb::kIms, Gnb::kSignallingQfi));
    gnb.talk(ue);
  }
  EXPECT_EQ(keys.size(), 5U);
  EXPECT_EQ(ue.count("rrcReconfiguration"), 1U + 200U + 4U);
  // Three packets each way of three flows in every call and two of two flows after a refresh: each
  // has a place of its own.
  EXPECT_EQ(gnb.air.protected_pdus, 100U * 3 * 3 * 2 + 4U * 2 * 2 * 2);
  EXPECT_EQ(gnb.air.resent, 0U);
}

// The same with everything that takes identities, keys and COUNTs, in random order.
TEST(Identity, WhateverHappensBetweenTheCalls) {
  for (const uint32_t seed : {1U, 2U, 3U}) {
    SCOPED_TRACE(seed);
    std::mt19937 random(seed);
    const auto below = [&](uint32_t n) { return static_cast<uint32_t>(random() % n); };
    Gnb gnb;
    TestUe& ue = gnb.attach();
    gnb.attach();  // C-RNTIs and buffers are not for one UE alone.
    std::set<unsigned> calls;
    uint8_t new_keys = 0;
    std::array<int, 6> done{};
    for (int step = 0; step < 150; ++step) {
      const uint32_t what = below(6);
      SCOPED_TRACE(step * 10 + static_cast<int>(what));
      ++done.at(what);
      switch (what) {
        case 0:
        case 1: {
          const unsigned qfi = 10 + below(4);
          if (calls.erase(qfi) > 0) {
            gnb.end_call(ue, qfi);
          } else {
            N2Flow flow = kVoiceFlow;
            flow.qfi = qfi;
            ASSERT_TRUE(gnb.start_call(ue, flow));
            calls.insert(qfi);
          }
          break;
        }
        case 2:
          ue.reestablish();
          gnb.settle();
          break;
        case 3:
          gnb.request_new_key(ue, key_of(++new_keys));
          EXPECT_EQ(gnb.next(ue).type, ngap::test::kSuccessful);
          break;
        case 4:  // the new C-RNTI is not reached
          ue.misses_t304 = true;
          gnb.request_new_key(ue, key_of(++new_keys));
          ASSERT_TRUE(gnb.run_until([&] { return ue.in_refresh(); }));
          ue.misses_t304 = false;
          ue.expire_t304();
          EXPECT_EQ(gnb.next(ue).type, ngap::test::kSuccessful) << "it was repeated";
          break;
        default: {  // the COUNT of the internet or the signalling comes to its end
          UpEvent event{};
          event.type = UpEvent::Type::CountThreshold;
          event.ue = ue.key;
          event.session = below(2) == 0 ? Gnb::kInternet : Gnb::kIms;
          event.drb = Gnb::drb_of(ue, event.session,
                                  event.session == Gnb::kIms ? Gnb::kSignallingQfi : Gnb::kDataQfi)
                          .value();
          event.count = 0xFFF00000;
          gnb.events.write(event);
          gnb.settle();
          break;
        }
      }
      ASSERT_EQ(gnb.state(ue), UeState::Active);
      ASSERT_EQ(ue.drbs.size(), 2 + calls.size());
      gnb.talk(ue);
      if (testing::Test::HasFailure()) return;
    }
    for (const int times : done) EXPECT_GT(times, 10);
    EXPECT_TRUE(gnb.is_silent(ue));
  }
}

// Another call goes on all the time, so there is never a moment for the refresh; when the last
// identity is gone, it comes in the middle of the call.
TEST(Identity, RunOutDuringACall) {
  Gnb gnb;
  TestUe& ue = gnb.attach();
  N2Flow long_call = kVoiceFlow;
  long_call.qfi = 7;
  ASSERT_TRUE(gnb.start_call(ue, long_call));
  const KeyOctets before = ue.k_gnb;
  for (int call = 0; call < 26; ++call) {  // DRBs 4 to 29
    ASSERT_TRUE(gnb.start_call(ue));
    gnb.talk(ue);
    gnb.end_call(ue);
  }
  EXPECT_EQ(ue.k_gnb, before);
  const DrbId kept = Gnb::drb_of(ue, Gnb::kIms, 7).value();
  EXPECT_EQ(gnb.air.next_counts(ue, kept), (std::pair{52U, 52U}));
  ASSERT_TRUE(gnb.start_call(ue)) << "the refresh comes first, then the call";
  EXPECT_NE(ue.k_gnb, before);
  EXPECT_EQ(Gnb::drb_of(ue, Gnb::kIms, 7), kept);
  EXPECT_EQ(gnb.air.next_counts(ue, kept), (std::pair{0U, 0U})) << "RLC UM starts again (4.5)";
  gnb.talk(ue);
  gnb.end_call(ue);
  gnb.end_call(ue, 7);
}

}  // namespace
}  // namespace gstack::ran::rrc::test
