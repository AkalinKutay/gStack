#include <gtest/gtest.h>

#include <algorithm>
#include <map>
#include <set>
#include <utility>
#include <vector>

#include "ran/rrc/cell/paging.h"
#include "tests/ran/rrc_ue/network.h"
#include "tests/ran/rrc_ue/uplink.h"

// The cell on and off the air, whom it takes, and paging: ran-protocols.md 2.5, 2.6, 10.3.
namespace gstack::ran::rrc::test {
namespace {

using Command = L2Command::Type;

// EstablishmentCause, 6.2.2
constexpr long kEmergency = 0, kHighPriority = 1, kMtAccess = 2, kMoSignalling = 3, kMoData = 4,
               kMoVoice = 5, kMoVideo = 6, kMoSms = 7;

const NgapToRrc kAmf{kNoUe, AmfAvailable{}};

TEST(Cell, StartsWithTheRadioAndTheAmf) {
  for (const bool radio_first : {true, false}) {
    Network net;
    if (radio_first) {
      net.rrc->set_radio(true);
    } else {
      net.ngap.deliver(kAmf);
    }
    net.run();
    EXPECT_FALSE(net.slot.cell_running());
    if (radio_first) {
      net.ngap.deliver(kAmf);
    } else {
      net.rrc->set_radio(true);
    }
    net.run();
    EXPECT_TRUE(net.slot.cell_running());
    EXPECT_TRUE(net.slot.admission->ra_enabled);
    EXPECT_EQ(net.slot.admission->backoff_index, 0xFF);
    net.ngap.deliver(kAmf);  // AMF CONFIGURATION UPDATE
    net.rrc->set_radio(true);
    net.run();
    EXPECT_EQ(std::count_if(net.slot.commands.begin(), net.slot.commands.end(),
                            [](const L2Command& c) { return c.type == Command::StartCell; }),
              1);
  }
}

TEST(Cell, TriesAgainIfL1RefusesToStart) {
  Network net;
  net.slot.start_error = phy::ErrorCode::InvalidConfig;
  net.rrc->set_radio(true);
  net.ngap.deliver(kAmf);
  net.run();
  EXPECT_FALSE(net.slot.cell_running());
  net.pass(900);
  EXPECT_FALSE(net.slot.cell_running());
  net.pass(200);
  EXPECT_TRUE(net.slot.cell_running());
}

// Start and Stop follow each other, however fast the radio changes its mind.
TEST(Cell, OneStepAtATime) {
  Network net;
  net.ngap.deliver(kAmf);
  net.rrc->set_radio(true);
  net.rrc->set_radio(false);
  net.rrc->set_radio(true);
  net.rrc->set_radio(false);
  net.run();
  EXPECT_FALSE(net.slot.cell_running());
  net.rrc->set_radio(true);
  net.run();
  EXPECT_TRUE(net.slot.cell_running());
  net.rrc->set_radio(false);
  net.rrc->set_radio(true);
  net.run();
  EXPECT_TRUE(net.slot.cell_running());
}

// For src/gnb, which starts the radio anew only when L1 has stopped.
TEST(Cell, TellsWhenItHasStopped) {
  Network net;
  EXPECT_TRUE(net.rrc->cell_stopped());
  net.ngap.deliver(kAmf);
  net.rrc->set_radio(true);
  EXPECT_FALSE(net.rrc->cell_stopped()) << "a start is under way";
  net.run();
  EXPECT_FALSE(net.rrc->cell_stopped());
  net.rrc->set_radio(false);
  EXPECT_FALSE(net.rrc->cell_stopped()) << "L1 has not confirmed it";
  net.run();
  EXPECT_TRUE(net.rrc->cell_stopped());
}

// 2.6: random access is closed only without an AMF.
TEST(Cell, TheAmfIsLost) {
  Network net;
  TestUe& ue = net.active_ue();
  TestUe& young = net.add_ue();
  young.mode = Answer::Held;
  young.connect();
  net.run();
  net.ngap.deliver({kNoUe, AmfLost{true}});
  net.pass(120);
  EXPECT_EQ(ue.received.back().name, "rrcRelease");
  EXPECT_EQ(net.ngap.ue_count(), 0U);
  EXPECT_FALSE(net.slot.admission->ra_enabled);
  EXPECT_TRUE(net.slot.cell_running());
  young.answer();  // too late: nobody can take it
  net.run();
  EXPECT_EQ(young.received.back().name, "rrcRelease");
  net.pass(200);
  EXPECT_TRUE(net.empty());
  net.ngap.deliver(kAmf);
  net.run();
  EXPECT_TRUE(net.slot.admission->ra_enabled);
  net.active_ue();
}

// TS 38.413 8.7.6: the association stays, but the AMF takes nobody any more.
TEST(Cell, TheAmfIsGoingToStop) {
  Network net;
  TestUe& ue = net.active_ue();
  net.ngap.deliver({kNoUe, AmfLost{false}});
  net.run();
  EXPECT_EQ(net.state(ue), UeState::Active);
  EXPECT_TRUE(net.slot.admission->ra_enabled) << "the UE may need it";
  TestUe& other = net.add_ue();
  other.connect();
  net.run();
  EXPECT_EQ(other.received.back().name, "rrcReject");
  ue.reestablish();
  net.run();
  EXPECT_TRUE(net.consistent(ue));
}

TEST(Admission, StopsWhileTheRadioIsDegraded) {
  Network net;
  TestUe& ue = net.active_ue();
  net.rrc->set_admission(false);
  TestUe& other = net.add_ue();
  other.connect();
  net.run();
  EXPECT_EQ(other.received.back().name, "rrcReject");
  EXPECT_TRUE(net.slot.admission->ra_enabled);
  ue.reestablish();
  net.run();
  EXPECT_TRUE(net.consistent(ue)) << "2.6: a re-establishment is served";
  net.rrc->set_admission(true);
  other.connect();
  net.run();
  EXPECT_EQ(other.received.back().name, "rrcSetup");
}

// 6.8.5: calls, emergency and paged UEs are turned away last.
TEST(Admission, KeepsAPlaceForCalls) {
  Network net;
  net.start();
  std::vector<TestUe*> ues;
  const auto connect = [&](long cause) {
    TestUe& ue = net.add_ue();
    ue.connect(cause);
    net.run();
    ues.push_back(&ue);
    return ue.received.back().name == "rrcSetup";
  };
  for (int i = 0; i < 30; ++i) ASSERT_TRUE(connect(kMoData)) << i;
  EXPECT_FALSE(connect(kMoData));
  EXPECT_FALSE(connect(kMoSignalling));
  EXPECT_TRUE(connect(kMoVoice));
  EXPECT_FALSE(connect(kMoSms));
  EXPECT_TRUE(connect(kEmergency));
  EXPECT_FALSE(connect(kEmergency)) << "32 UEs";
  std::set<uint8_t> indices;
  for (const TestUe* const ue : ues) {
    if (ue->received.back().name != "rrcSetup") continue;
    const uint16_t config = net.slot.ue(ue->key).active;
    EXPECT_TRUE(indices.insert(net.configs->view(config).pucch.pucch_index).second);
  }
  EXPECT_EQ(indices.size(), 32U);
  net.ngap.deliver({kNoUe, AmfLost{true}});
  net.pass(150);
  EXPECT_TRUE(net.empty());
}

// 6.8.5: emergency, access for a call, voice, video, and the priority services
TEST(Admission, TheLastPlaceIsOnlyForSomeCauses) {
  Network::Options options = Network::defaults();
  options.max_ue = 16;
  const std::set<long> preferred{kEmergency, kHighPriority, kMtAccess, kMoVoice, kMoVideo, 8, 9};
  for (long cause = 0; cause <= 9; ++cause) {
    Network net(options);
    net.start();
    for (int i = 0; i < 15; ++i) net.add_ue().connect(kMoData);
    net.run();
    ASSERT_EQ(net.rrc->ue_count(), 15U);
    TestUe& ue = net.add_ue();
    ue.connect(cause);
    net.run();
    EXPECT_EQ(ue.received.back().name == "rrcSetup", preferred.contains(cause)) << cause;
  }
}

TEST(Admission, FollowsTheConfiguredNumberOfUes) {
  Network::Options options = Network::defaults();
  options.max_ue = 2;
  Network net(options);
  net.active_ue();
  net.active_ue();
  TestUe& third = net.add_ue();
  third.connect();
  net.run();
  EXPECT_EQ(third.received.back().name, "rrcReject");
}

// TS 38.413 V17.15.0 8.7.7.2, by the order of OverloadAction in 9.3.1.105
TEST(Admission, FollowsTheOverloadOfTheAmf) {
  const std::map<uint8_t, std::set<long>> rejected{
      {0, {kMoData, kMoVoice, kMoVideo, kMoSms}},
      {1, {kMoData, kMoVoice, kMoVideo, kMoSms, kMoSignalling}},
      {2, {kMoData, kMoVoice, kMoVideo, kMoSms, kMoSignalling, kHighPriority, 8, 9}},
      {3, {kMoData, kMoVoice, kMoVideo, kMoSms, kMoSignalling, kEmergency}},
      {0xFF, {kMoData, kMoVoice, kMoVideo, kMoSms}}};
  for (const auto& [action, causes] : rejected) {
    Network net;
    net.start();
    net.ngap.deliver({kNoUe, Overload{true, action, 0}});
    for (long cause = 0; cause <= 9; ++cause) {
      TestUe& ue = net.add_ue();
      ue.connect(cause);
      net.run();
      EXPECT_EQ(ue.received.back().name == "rrcReject", causes.contains(cause))
          << "action " << int{action} << ", cause " << cause;
    }
    EXPECT_NE(net.slot.admission->backoff_index, 0xFF);
    net.ngap.deliver({kNoUe, Overload{false, 0xFF, 0}});
    net.run();
    EXPECT_EQ(net.slot.admission->backoff_index, 0xFF);
    TestUe& ue = net.add_ue();
    ue.connect(kMoData);
    net.run();
    EXPECT_EQ(ue.received.back().name, "rrcSetup");
  }
}

TEST(Admission, ReducesTheTrafficByAShare) {
  Network net;
  net.start();
  net.ngap.deliver({kNoUe, Overload{true, 0, 30}});
  int rejected = 0;
  for (int i = 0; i < 1000; ++i) {
    TestUe ue(net);
    ue.deaf = true;
    ue.connect(kMoData);
    net.run();
    const bool is_rejected = net.slot.ccch.back().reject;
    rejected += is_rejected ? 1 : 0;
    if (!is_rejected) net.pass(1080);  // until the setup has run out
  }
  EXPECT_EQ(rejected, 300);
}

// --- Paging -----------------------------------------------------------------------------------

FiveGSTmsi tmsi(uint32_t value) { return {.amf_set = 1, .amf_pointer = 2, .tmsi = value}; }

// TS 38.304 V17.11.0 7.1: SFN mod T = (T / N) (UE_ID mod N), N = T / 2
TEST(Paging, ReachesTheFrameOfTheUe) {
  Network net;
  net.start();
  for (const auto& [value, cycle] :
       {std::pair{7U, uint16_t{0}}, {1000U, uint16_t{64}}, {63U, uint16_t{256}}}) {
    net.slot.pages.clear();
    const uint64_t asked_ms = net.now_ms;
    net.ngap.deliver({kNoUe, PagingRequest{tmsi(value), cycle, 0}});
    uint64_t sent_ms = 0;
    while (net.slot.pages.empty() && net.now_ms < asked_ms + 3000) {
      net.pass(10);
      sent_ms = net.now_ms;
    }
    ASSERT_EQ(net.slot.pages.size(), 1U);
    const unsigned t = cycle == 0 ? 128 : std::min<unsigned>(cycle, 128);
    const unsigned n = t / 2;
    const uint16_t sfn = net.slot.pages[0].sfn;
    EXPECT_EQ(sfn % t, t / n * (value % 1024 % n)) << value;
    const uint64_t frame = sent_ms / 10 % 1024;
    EXPECT_EQ((sfn + 1024 - frame) % 1024, 2U) << "2.5: two frames ahead";
    EXPECT_LE(sent_ms - asked_ms, 10U * (t + 3));
    EXPECT_EQ(net.slot.pages[0].pcch, encode_paging(std::vector<FiveGSTmsi>{tmsi(value)}).value());
  }
}

TEST(Paging, JoinsTheUesOfAFrame) {
  Network net;
  net.start();
  for (uint32_t i = 0; i < 40; ++i) {
    net.ngap.deliver({kNoUe, PagingRequest{tmsi(5 + 1024 * i), 0, 0}});
    net.ngap.deliver({kNoUe, PagingRequest{tmsi(5 + 1024 * i), 0, 0}});  // the AMF repeats it
  }
  net.pass(3000);
  ASSERT_EQ(net.slot.pages.size(), 2U) << "32 UEs in a message";
  EXPECT_EQ((net.slot.pages[1].sfn - net.slot.pages[0].sfn + 1024) % 1024, 128);
  std::vector<FiveGSTmsi> second;
  for (uint32_t i = 32; i < 40; ++i) second.push_back(tmsi(5 + 1024 * i));
  EXPECT_EQ(net.slot.pages[1].pcch, encode_paging(second).value());
}

TEST(Paging, GoesOverTheEndOfTheSfn) {
  Network net;
  net.start();
  net.pass(10'150);  // SFN 1016
  net.ngap.deliver({kNoUe, PagingRequest{tmsi(1), 0, 0}});
  net.pass(200);
  ASSERT_EQ(net.slot.pages.size(), 1U);
  EXPECT_EQ(net.slot.pages[0].sfn, 2);
}

TEST(Paging, NeedsACellOnTheAir) {
  Network net;
  net.ngap.deliver({kNoUe, PagingRequest{tmsi(1), 0, 0}});
  net.start();
  net.ngap.deliver({kNoUe, PagingRequest{tmsi(2), 0, 0}});
  net.rrc->set_radio(false);
  net.pass(3000);
  EXPECT_TRUE(net.slot.pages.empty());
}

}  // namespace
}  // namespace gstack::ran::rrc::test
