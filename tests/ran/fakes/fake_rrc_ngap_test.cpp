#include <gtest/gtest.h>

#include <cstdint>
#include <set>
#include <utility>
#include <vector>

#include "tests/ran/fakes/fake_ngap.h"
#include "tests/ran/fakes/fake_rrc.h"

// The two fakes against each other: what one of them says is what the other one accepts.
namespace gstack::ran::fakes {
namespace {

constexpr UeKey kUe{UeIndex{0}, 1}, kOther{UeIndex{1}, 1};
constexpr NgapCause kCause{NgapCause::Group::RadioNetwork, 0};

InitialUeInfo hello(UeKey ue) {
  InitialUeInfo info{};
  info.ue = ue;
  info.nas = {0x7E, 0x00, 0x41};
  info.cause = EstablishmentCause::MoSignalling;
  return info;
}

SessionSetup session(PduSessionId id, const std::vector<Qfi>& flows) {
  SessionSetup setup{};
  setup.id = id;
  for (const Qfi qfi : flows) {
    setup.flows.push_back({.qfi = qfi, .qos = {}, .arp = {}});
  }
  return setup;
}

SessionSetupRequest setup_of(std::vector<SessionSetup> sessions) {
  return {.sessions = std::move(sessions), .ue_ambr = {}, .nas = {}};
}

SessionModifyRequest add_flow(PduSessionId id, Qfi qfi) {
  SessionModify change{};
  change.id = id;
  change.add_or_modify.push_back({.qfi = qfi, .qos = {}, .arp = {}});
  return {.sessions = {change}};
}

class FakeN2Test : public testing::Test {
 protected:
  FakeN2Test() {
    ngap_.set_rrc(&rrc_);
    rrc_.set_ngap(&ngap_);
  }
  void deliver(UeKey ue, decltype(NgapToRrc::msg) msg) { ngap_.deliver({ue, std::move(msg)}); }
  void connect(UeKey ue) {
    rrc_.attach(hello(ue));
    deliver(ue, ContextSetupRequest{});
    rrc_.answer_all();
  }

  FakeRan ran_;
  FakeNgap ngap_{ran_};
  FakeRrc rrc_{ran_};
};
using FakeN2DeathTest = FakeN2Test;

TEST_F(FakeN2Test, RunsAllProceduresOfAUe) {
  rrc_.attach(hello(kUe));
  EXPECT_EQ(ngap_.ue(kUe).initial.nas.size(), 3U);
  ContextSetupRequest context{};
  context.sessions = {session(1, {9})};
  deliver(kUe, context);
  EXPECT_TRUE(ngap_.context_setups.empty()) << "the answer takes a round trip to the UE";
  EXPECT_EQ(ngap_.open_requests(kUe), 1U);
  rrc_.answer_next();
  ASSERT_EQ(ngap_.context_setups.size(), 1U);
  EXPECT_TRUE(ngap_.context_setups[0].ok);
  EXPECT_EQ(ngap_.ue(kUe).sessions, (Sessions{{1, {9}}}));

  rrc_.call([&](INgap& ngap) {
    ngap.radio_capability(kUe, std::vector<uint8_t>{1, 2});
    ngap.uplink_nas(kUe, std::vector<uint8_t>{3});
    ngap.nas_not_delivered(kUe, std::vector<uint8_t>{4}, kCause);
  });
  EXPECT_EQ(ngap_.capabilities.at(0).nas, (Bytes{1, 2}));
  EXPECT_EQ(ngap_.uplink.at(0).nas, Bytes{3});
  EXPECT_EQ(ngap_.not_delivered.at(0).nas, Bytes{4});
  deliver(kUe, CapabilityCheckRequest{});
  deliver(kUe, ContextModificationRequest{});
  rrc_.answer_all();
  EXPECT_EQ(ngap_.capability_checks.size(), 1U);
  EXPECT_EQ(ngap_.context_modifications.size(), 1U);

  deliver(kUe, setup_of({session(5, {1})}));
  deliver(kUe, add_flow(5, 2));  // while the setup has no answer yet
  EXPECT_EQ(ngap_.open_requests(kUe), 2U);
  rrc_.answer_all();
  EXPECT_EQ(ngap_.ue(kUe).sessions, (Sessions{{1, {9}}, {5, {1, 2}}}));
  SessionModify remove{};
  remove.id = 5;
  remove.release.push_back({.qfi = 2, .cause = kCause});
  deliver(kUe, SessionModifyRequest{{remove}});
  rrc_.answer_all();
  EXPECT_EQ(ngap_.ue(kUe).sessions.at(5), std::set<Qfi>{1});

  SessionNotify notify{};
  notify.ue = kUe;
  notify.id = 5;
  notify.flows = {{1, false}};
  rrc_.call([&](INgap& ngap) { ngap.session_notify(notify); });
  deliver(kUe, SessionReleaseCommand{{{1, kCause}, {9, kCause}}, {}});
  rrc_.answer_all();
  EXPECT_EQ(ngap_.session_releases.at(0).sessions, std::vector<PduSessionId>{1});

  const std::vector<PduSessionId> active{5};
  rrc_.call([&](INgap& ngap) { ngap.request_release(kUe, kCause, active); });
  deliver(kUe, ContextReleaseCommand{kCause});
  rrc_.answer_all();
  ASSERT_EQ(ngap_.released.size(), 1U);
  EXPECT_EQ(ngap_.released[0].sessions, active);
  EXPECT_TRUE(ngap_.released[0].commanded);
  EXPECT_FALSE(ngap_.knows(kUe));
  // The next UE with this index
  connect({kUe.index, 2});
  EXPECT_EQ(ngap_.ue_count(), 1U);
}

TEST_F(FakeN2Test, RefusesWhatCannotBeDone) {
  connect(kUe);
  deliver(kUe, setup_of({session(1, {9})}));
  deliver(kUe, setup_of({session(1, {9}), session(2, {9}), session(3, {1}), session(3, {2})}));
  deliver(kUe, add_flow(7, 1));
  rrc_.answer_all();
  const std::vector<SessionResult>& results = ngap_.session_setups.at(1).sessions;
  ASSERT_EQ(results.size(), 4U);
  EXPECT_FALSE(results[0].ok);
  EXPECT_EQ(results[0].cause.value, 28);  // multiple-PDU-session-ID-instances
  EXPECT_TRUE(results[1].ok);
  EXPECT_FALSE(results[2].ok);
  EXPECT_FALSE(results[3].ok);
  EXPECT_EQ(ngap_.session_modifies.at(0).sessions.at(0).cause.value, 26);  // unknown-PDU-session-ID
  EXPECT_EQ(ngap_.ue(kUe).sessions, (Sessions{{1, {9}}, {2, {9}}}));
}

TEST_F(FakeN2Test, ReleasesAllUesWhenTheAmfIsLost) {
  connect(kUe);
  connect(kOther);
  deliver(kUe, setup_of({session(1, {9})}));  // dies with the UE
  deliver(kNoUe, AmfLost{true});
  rrc_.answer_all();
  EXPECT_EQ(ngap_.ue_count(), 0U);
  EXPECT_EQ(rrc_.ue_count(), 0U);
  ASSERT_EQ(ngap_.released.size(), 2U);
  EXPECT_FALSE(ngap_.released[1].commanded);

  connect(kUe);
  connect(kOther);
  deliver(kNoUe, ResetUes{false, {kOther}, kCause});
  rrc_.answer_all();
  EXPECT_TRUE(ngap_.knows(kUe));
  EXPECT_FALSE(ngap_.knows(kOther));
  // A partial reset of connections that NGAP does not know touches nobody.
  deliver(kNoUe, ResetUes{false, {}, kCause});
  rrc_.answer_all();
  EXPECT_TRUE(ngap_.knows(kUe));
  deliver(kNoUe, ResetUes{true, {}, kCause});
  rrc_.answer_all();
  EXPECT_EQ(ngap_.ue_count(), 0U);
  deliver(kNoUe, AmfAvailable{});
  deliver(kNoUe, PagingRequest{});
  EXPECT_EQ(rrc_.waiting(), 0U);
}

// ran-protocols.md 2.12 and 6.6: a failed link holds the procedures up; after 5 s it ends the UE.
TEST_F(FakeN2Test, AFailedLinkHoldsTheRequestsOfItsUe) {
  connect(kUe);
  connect(kOther);
  rrc_.tick(1'000'000);
  L2Event event{};
  event.type = L2Event::Type::RadioLinkFailure;
  event.ue = kUe;
  rrc_.on_l2(event);
  EXPECT_DEATH(rrc_.on_l2(event), "RadioLinkFailure twice");
  deliver(kUe, setup_of({session(1, {9})}));
  deliver(kOther, setup_of({session(1, {9})}));
  rrc_.answer_all();
  EXPECT_EQ(ngap_.open_requests(kUe), 1U);
  EXPECT_EQ(ngap_.open_requests(kOther), 0U);
  EXPECT_DEATH(rrc_.answer_next(), "no request can be answered");
  rrc_.tick(5'999'999);
  EXPECT_TRUE(ngap_.release_requests.empty());

  event.type = L2Event::Type::RadioLinkRecovered;
  rrc_.on_l2(event);
  EXPECT_DEATH(rrc_.on_l2(event), "without a failure");
  rrc_.tick(7'000'000);
  EXPECT_TRUE(ngap_.release_requests.empty());
  rrc_.answer_all();
  EXPECT_EQ(ngap_.ue(kUe).sessions, (Sessions{{1, {9}}}));

  event.type = L2Event::Type::RadioLinkFailure;
  rrc_.on_l2(event);
  rrc_.tick(12'000'000);
  rrc_.tick(13'000'000);
  ASSERT_EQ(ngap_.release_requests.size(), 1U);
  EXPECT_EQ(ngap_.release_requests[0].cause.value, 21);  // radio-connection-with-ue-lost
  deliver(kUe, ContextReleaseCommand{kCause});
  rrc_.answer_all();
  EXPECT_FALSE(ngap_.knows(kUe));
  // Late, of a UE that is gone
  event.type = L2Event::Type::RadioLinkRecovered;
  rrc_.on_l2(event);
}

TEST_F(FakeN2DeathTest, WrongAnswersOfRrcAbort) {
  EXPECT_DEATH(ngap_.uplink_nas(kUe, std::vector<uint8_t>{1}), "does not know this UE");
  connect(kUe);
  EXPECT_DEATH(ngap_.initial_ue(hello(kUe)), "before context_released");
  EXPECT_DEATH(ngap_.initial_ue(hello({kUe.index, 2})), "before context_released");
  EXPECT_DEATH(ngap_.uplink_nas({kUe.index, 2}, std::vector<uint8_t>{1}), "does not know");
  EXPECT_DEATH(ngap_.context_setup_result({kUe, true, {}, {}}), "without a request");
  EXPECT_DEATH(ngap_.capability_check_result(kUe, true), "without a request");
  EXPECT_DEATH(ngap_.context_modification_result({kUe, true, {}}), "without a request");
  const std::vector<PduSessionId> wrong{1};
  EXPECT_DEATH(ngap_.context_released(kUe, wrong), "not the sessions");
  EXPECT_DEATH(ngap_.request_release(kUe, kCause, wrong), "not the sessions");
  EXPECT_DEATH(
      {
        ngap_.request_release(kUe, kCause, {});
        ngap_.request_release(kUe, kCause, {});
      },
      "requested twice");
  SessionNotify notify{};
  notify.ue = kUe;
  notify.id = 1;
  EXPECT_DEATH(ngap_.session_notify(notify), "does not exist");

  rrc_.attach(hello(kOther));
  EXPECT_DEATH(ngap_.radio_capability(kOther, std::vector<uint8_t>{1}), "after AS security");
}

TEST_F(FakeN2DeathTest, WrongSessionResultsAbort) {
  connect(kUe);
  deliver(kUe, setup_of({session(1, {1, 2}), session(2, {9})}));
  SessionResult first{};
  first.id = 1;
  first.ok = true;
  first.dl = {.peer = {.bytes = {}, .len = 4}, .teid = 1};
  first.flows = {1, 2};
  SessionResult second = first;
  second.id = 2;
  second.dl.teid = 2;
  second.flows = {9};
  const auto answer = [&](std::vector<SessionResult> results) {
    ngap_.session_setup_result({kUe, std::move(results)});
  };
  EXPECT_DEATH(answer({first}), "every requested session once");
  EXPECT_DEATH(answer({first, second, second}), "every requested session once");
  SessionResult wrong = first;
  wrong.flows = {1};
  EXPECT_DEATH(answer({wrong, second}), "every requested flow once");
  wrong.failed = {{2, kCause}, {1, kCause}};
  EXPECT_DEATH(answer({wrong, second}), "every requested flow once");
  wrong.flows.clear();
  EXPECT_DEATH(answer({wrong, second}), "without a flow has failed");
  wrong = second;
  wrong.dl.teid = 1;
  EXPECT_DEATH(answer({first, wrong}), "TEID belongs to another");
  wrong.dl.peer.len = 0;
  EXPECT_DEATH(answer({first, wrong}), "no DL tunnel");
  first.failed = {{2, kCause}};
  first.flows = {1};
  answer({first, second});

  deliver(kUe, setup_of({session(2, {9})}));
  second.dl.teid = 3;
  EXPECT_DEATH(answer({second}), "exists already");
  deliver(kUe, SessionReleaseCommand{{{1, kCause}}, {}});
  EXPECT_DEATH(ngap_.session_release_result({kUe, {}}), "missing in the result");
  EXPECT_DEATH(ngap_.session_release_result({kUe, {1, 2}}), "not asked for");
  EXPECT_DEATH(ngap_.session_release_result({kUe, {1, 1}}), "twice");
  deliver(kUe, add_flow(4, 1));
  SessionResult unknown{};
  unknown.id = 4;
  unknown.ok = true;
  unknown.flows = {1};
  EXPECT_DEATH(ngap_.session_modify_result({kUe, {unknown}}), "does not exist");
}

TEST_F(FakeN2DeathTest, WrongMessagesOfNgapAbort) {
  EXPECT_DEATH(rrc_.on_ngap({kUe, DownlinkNas{}}), "does not know");
  EXPECT_DEATH(rrc_.on_ngap({kUe, AmfAvailable{}}), "carries kNoUe");
  EXPECT_DEATH(rrc_.on_ngap({kNoUe, ResetUes{false, {kUe}, kCause}}), "reset of a UE");
  EXPECT_DEATH(rrc_.on_ngap({kNoUe, ResetUes{true, {kUe}, kCause}}), "names no UE");
  connect(kUe);
  EXPECT_DEATH(rrc_.on_ngap({{kUe.index, 2}, DownlinkNas{}}), "does not know");
  // NGAP that calls back from inside a call of RRC.
  EXPECT_DEATH(rrc_.call([&](INgap&) {
    rrc_.on_ngap({kUe, DownlinkNas{}});
  }),
               "from inside a call");
}

TEST_F(FakeN2Test, TakesWhatTheOtherThreadsSend) {
  L2Event event{};
  event.type = L2Event::Type::UlCcch;
  event.ue = kNoUe;
  event.ul_ccch = {.tc_rnti = 0x4601, .sdu = ran_.buffer(std::vector<uint8_t>{1, 2}).release()};
  rrc_.on_l2(event);
  EXPECT_EQ(rrc_.ul_ccch.at(0), (std::vector<uint8_t>{1, 2}));
  const BearerId srb{.ue = kUe, .lcid = 1, .epoch = 0};
  rrc_.on_ul_srb(
      {.bearer = srb, .sdu = ran_.buffer(std::vector<uint8_t>{3}).release(), .barrier = false});
  rrc_.on_ul_srb({.bearer = srb, .sdu = {}, .barrier = true});
  EXPECT_EQ(rrc_.ul_srb.at(0).bytes, std::vector<uint8_t>{3});
  EXPECT_TRUE(rrc_.ul_srb.at(1).barrier);
  rrc_.on_up({});
  rrc_.tick(5);
  rrc_.set_radio(true);
  rrc_.set_admission(false);
  EXPECT_EQ(rrc_.up_events.size(), 1U);
  EXPECT_EQ(rrc_.radio, std::vector<bool>{true});
  EXPECT_EQ(rrc_.admission, std::vector<bool>{false});
  EXPECT_DEATH(rrc_.tick(4), "runs backwards");
  EXPECT_DEATH(rrc_.on_ul_srb({.bearer = srb, .sdu = {}, .barrier = false}),
               "a barrier has no data");
}

}  // namespace
}  // namespace gstack::ran::fakes
