#include <gtest/gtest.h>

#include <functional>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "tests/ran/rrc_ue/network.h"
#include "tests/ran/rrc_ue/uplink.h"

// Every state of ran-protocols.md 6.6 with everything that can come in: what leads to another state
// is in the table of the test, all else leaves the state as it is. Afterwards the UE can be
// released, and nothing of it is left.
namespace gstack::ran::rrc::test {
namespace {

using enum UeState;

const std::map<UeState, std::string> kNames{{SetupSent, "SetupSent"},
                                            {Connected, "Connected"},
                                            {SecurityPending, "SecurityPending"},
                                            {CapabilityPending, "CapabilityPending"},
                                            {Secured, "Secured"},
                                            {ReconfigPending, "ReconfigPending"},
                                            {Active, "Active"},
                                            {ReestablishWait, "ReestablishWait"},
                                            {Releasing, "Releasing"}};

// A UE that holds the message it has to answer, if there is one
// and whose RLC acknowledges nothing, so that an RRCRelease shows
TestUe& reach(Network& net, UeState state) {
  net.start();
  TestUe& ue = net.add_ue();
  ue.acknowledges = false;
  ue.mode = Answer::Held;
  const auto answer = [&] {
    ue.answer();
    net.run();
  };
  ue.connect();
  net.run();
  if (state == SetupSent) return ue;
  answer();
  if (state == Connected) return ue;
  net.context_setup(ue);
  if (state == SecurityPending) return ue;
  answer();
  if (state == CapabilityPending) return ue;
  answer();
  if (state == Secured) return ue;
  net.set_up_session(ue, 1, {Network::flow(9, 9)});
  if (state == ReconfigPending) return ue;
  answer();
  if (state == ReestablishWait) {
    ue.reestablish();
    net.run();
  } else if (state == Releasing) {
    net.deliver(ue, ContextReleaseCommand{});
    net.run();
  }
  return ue;
}

struct Input {
  std::string name;
  std::function<void(Network&, TestUe&)> send;
  std::map<UeState, UeState> leads_to;  // the others stay
  std::set<UeState> not_in = {};        // it cannot come there
};

void uplink_message(Network& net, TestUe& ue, const Bytes& message) {
  ue.send(1, message);
  net.run();
}

std::vector<Input> inputs() {
  std::vector<Input> all;
  // While the UE has not taken the SecurityModeCommand it sends without protection. Of that only
  // NAS and the SecurityModeFailure are taken (TS 38.331 B.1); anything else ends the procedure.
  const std::map<UeState, UeState> kUnprotected{{SecurityPending, Connected}};
  const auto add_message = [&](const std::string& name, const std::function<Bytes(uint8_t)>& make,
                               std::map<UeState, UeState> leads_to) {
    leads_to.insert(kUnprotected.begin(), kUnprotected.end());
    // With the transaction that is open, and with another one
    all.push_back({name,
                   [make](Network& net, TestUe& ue) {
                     uplink_message(net, ue, make(net.open_transaction(ue)));
                   },
                   std::move(leads_to),
                   {SetupSent}});
    all.push_back({name + " of another transaction",
                   [make](Network& net, TestUe& ue) {
                     uplink_message(net, ue,
                                    make(static_cast<uint8_t>((net.open_transaction(ue) + 1) % 4)));
                   },
                   // 6.6: an answer to something else is dropped.
                   name == "SecurityModeFailure" ? std::map<UeState, UeState>{} : kUnprotected,
                   {SetupSent}});
  };
  add_message("RRCSetupComplete", [](uint8_t id) { return setup_complete(id, {1}); }, {});
  add_message("SecurityModeComplete", security_mode_complete, {});
  add_message("SecurityModeFailure", security_mode_failure, {});
  add_message("UECapabilityInformation",
              [](uint8_t id) { return capability_information(id, minimal_capability()); },
              {{CapabilityPending, Secured}});
  add_message("RRCReconfigurationComplete", reconfiguration_complete, {{ReconfigPending, Active}});
  add_message("RRCReestablishmentComplete", reestablishment_complete, {});
  add_message("CounterCheckResponse", counter_check_response, {});
  const auto add_uplink = [&](std::string name, const Bytes& message,
                              std::map<UeState, UeState> leads_to) {
    all.push_back({std::move(name),
                   [message](Network& net, TestUe& ue) { uplink_message(net, ue, message); },
                   std::move(leads_to),
                   {SetupSent}});
  };
  add_uplink("ULInformationTransfer", information_transfer({1, 2}), {});
  add_uplink("ULInformationTransfer without NAS", information_transfer({}), {});
  add_uplink("FailureInformation", failure_information(), kUnprotected);
  add_uplink("a segment", message_segment(0, false, {1, 2, 3}), kUnprotected);
  add_uplink("a segment of nothing", message_segment(5, true, {1, 2, 3}), kUnprotected);
  add_uplink("a whole broken segment", message_segment(0, true, {0xFF, 0xFF}), kUnprotected);
  add_uplink("octets", {0xFF, 0x12, 0x34}, kUnprotected);
  all.push_back({"a PDU that fails the integrity check",
                 [](Network& net, TestUe& ue) {
                   Bytes pdu(20, 0);
                   pdu[1] = 1;  // the SN behind the RRCSetupComplete
                   net.slot.send_srb(ue.key, 1, pdu);
                   net.run();
                 },
                 kUnprotected,
                 {}});
  all.push_back({"a message on SRB2 before there is one",
                 [](Network& net, TestUe& ue) {
                   RlcRxSdu sdu{.bearer = {.ue = ue.key, .lcid = 2, .epoch = 9},
                                .sdu = net.ran.buffer(Bytes{1, 2, 3, 4, 5, 6, 7}).release(),
                                .barrier = false};
                   ASSERT_TRUE(net.rings->ul_srb.try_push(sdu));
                   net.run();
                 },
                 {}});

  // --- From the AMF: a request that needs the UE starts at once or waits.
  const auto add_ngap = [&](std::string name, const decltype(NgapToRrc::msg)& message,
                            std::map<UeState, UeState> leads_to) {
    all.push_back({std::move(name),
                   [message](Network& net, TestUe& ue) {
                     net.deliver(ue, message);
                     net.run();
                   },
                   std::move(leads_to),
                   {SetupSent, Releasing}});
  };
  add_ngap("DOWNLINK NAS TRANSPORT", DownlinkNas{{1}, Ambr{1, 1}}, {});
  add_ngap("PDU SESSION RESOURCE SETUP",
           SessionSetupRequest{{Network::session(7, {Network::flow(9, 9)}, {2})}, {}, {}},
           {{Secured, ReconfigPending}, {Active, ReconfigPending}});
  add_ngap("PDU SESSION RESOURCE SETUP that fails",
           SessionSetupRequest{{Network::session(7, {Network::flow(4, 82)}, {2})}, {}, {3}}, {});
  SessionModify call{};
  call.id = 1;
  call.add_or_modify = {Network::voice(1)};
  add_ngap("PDU SESSION RESOURCE MODIFY", SessionModifyRequest{{call}},
           {{Active, ReconfigPending}});
  call.add_or_modify.clear();
  call.ambr = Ambr{5, 5};
  add_ngap("PDU SESSION RESOURCE MODIFY without the UE", SessionModifyRequest{{call}}, {});
  // The last session: the UE keeps its DRB until the connection ends.
  add_ngap("PDU SESSION RESOURCE RELEASE", SessionReleaseCommand{{{1, {}}}, {4}},
           {{Active, Secured}});
  add_ngap("UE CONTEXT MODIFICATION with a key",
           ContextModificationRequest{KeyOctets{1}, {}, {}, {}}, {{Active, ReconfigPending}});
  add_ngap("UE CONTEXT MODIFICATION", ContextModificationRequest{{}, Ambr{1, 1}, {}, {}}, {});
  add_ngap("UE RADIO CAPABILITY CHECK", CapabilityCheckRequest{}, {});
  add_ngap("UE CONTEXT RELEASE COMMAND", ContextReleaseCommand{},
           {{Connected, Releasing},
            {SecurityPending, Releasing},
            {CapabilityPending, Releasing},
            {Secured, Releasing},
            {ReconfigPending, Releasing},
            {Active, Releasing},
            {ReestablishWait, Releasing}});
  all.push_back({"NG RESET",
                 [](Network& net, TestUe& ue) {
                   net.ngap.deliver({kNoUe, ResetUes{false, {ue.key}, {}}});
                   net.run();
                 },
                 all.back().leads_to,
                 {SetupSent}});
  all.push_back({"NG RESET of all",
                 [](Network& net, TestUe&) {
                   net.ngap.deliver({kNoUe, ResetUes{true, {}, {}}});
                   net.run();
                 },
                 all.back().leads_to,
                 {}});
  all.push_back({"the loss of the AMF",
                 [](Network& net, TestUe&) {
                   net.ngap.deliver({kNoUe, AmfLost{true}});
                   net.run();
                 },
                 all.back().leads_to,
                 {}});
  all.push_back({"AMF STATUS INDICATION",
                 [](Network& net, TestUe&) {
                   net.ngap.deliver({kNoUe, AmfLost{false}});
                   net.run();
                 },
                 {},
                 {}});

  // --- From ran-slot
  const auto add_event = [&](std::string name, L2Event::Type type,
                             std::map<UeState, UeState> leads_to,
                             const std::function<void(L2Event&)>& fill = {}) {
    all.push_back({std::move(name),
                   [type, fill](Network& net, TestUe& ue) {
                     net.send_event(ue, type, fill);
                     net.run();
                   },
                   std::move(leads_to),
                   {}});
  };
  using Type = L2Event::Type;
  for (const auto cause : {L2Event::RlfCause::RlcMaxRetx, L2Event::RlfCause::Dtx,
                           L2Event::RlfCause::TimingAlignment}) {
    add_event("RadioLinkFailure " + std::to_string(static_cast<int>(cause)), Type::RadioLinkFailure,
              {}, [cause](L2Event& event) { event.rlf = {.cause = cause, .lcid = 1, .epoch = 0}; });
  }
  add_event("RadioLinkRecovered", Type::RadioLinkRecovered, {});
  add_event("ContentionResolved", Type::ContentionResolved, {});
  add_event("TimingAlignmentLost", Type::TimingAlignmentLost, {});
  add_event("UlResourcesLost", Type::UlResourcesLost,
            {{Connected, ReconfigPending}, {Secured, ReconfigPending}, {Active, ReconfigPending}});
  add_event("SrbDelivered of another epoch", Type::SrbDelivered, {}, [](L2Event& event) {
    event.srb_delivered = {.lcid = 1, .epoch = 99, .pdcp_sn_up_to = 0};
  });
  add_event("SrbDelivered of an unknown SN", Type::SrbDelivered, {}, [](L2Event& event) {
    event.srb_delivered = {.lcid = 1, .epoch = 1, .pdcp_sn_up_to = 4000};
  });
  add_event("GbrNotFulfilled", Type::GbrNotFulfilled, {}, [](L2Event& event) { event.lcid = 4; });
  add_event("GbrFulfilled", Type::GbrFulfilled, {}, [](L2Event& event) { event.lcid = 30; });
  add_event("LinkRate", Type::LinkRate, {},
            [](L2Event& event) { event.link_rate = {.dl_kbps = 1000, .ul_kbps = 1000}; });

  // --- From ran-up, which knows only UEs that had a session
  const auto add_up = [&](std::string name, UpEvent::Type type, std::map<UeState, UeState> leads_to,
                          DrbId drb = 1) {
    all.push_back(
        {std::move(name),
         [type, drb](Network& net, TestUe& ue) { net.send_up_event(ue, type, 1, drb, 20'000); },
         std::move(leads_to),
         {SetupSent, Connected, SecurityPending, CapabilityPending, Secured}});
  };
  using Up = UpEvent::Type;
  add_up("IntegrityFailure", Up::IntegrityFailure, {});
  add_up("CountThreshold", Up::CountThreshold, {{Active, ReconfigPending}});
  add_up("CountThreshold of no DRB", Up::CountThreshold, {}, 9);
  add_up("UlPerNotFulfilled", Up::UlPerNotFulfilled, {});
  add_up("UlPerFulfilled", Up::UlPerFulfilled, {});
  add_up("Activity", Up::Activity, {});
  add_up("GtpErrorIndication", Up::GtpErrorIndication, {{Active, Secured}});
  add_up("Applied of no change", Up::Applied, {});
  all.push_back({"N3PathFailure",
                 [](Network& net, TestUe&) {
                   UpEvent event{};
                   event.type = Up::N3PathFailure;
                   event.ue = kNoUe;
                   event.peer = {.bytes = {127, 0, 0, 1}, .len = 4};
                   net.up.send_event(event);
                   net.run();
                 },
                 {{Active, Secured}},
                 {}});

  // --- On SRB0
  all.push_back({"RRCReestablishmentRequest",
                 [](Network& net, TestUe& ue) {
                   ue.reestablish();
                   net.run();
                 },
                 {{ReconfigPending, ReestablishWait}, {Active, ReestablishWait}},
                 // The UE gets another context: a test of its own below.
                 {SetupSent, Connected, SecurityPending, CapabilityPending, Secured,
                  ReestablishWait, Releasing}});
  all.push_back({"the RRCSetupRequest of another UE",
                 [](Network& net, TestUe&) {
                   net.slot.send_ccch(setup_request_random(77, 3));
                   net.run();
                 },
                 {},
                 {}});
  return all;
}

class States : public testing::TestWithParam<UeState> {};
INSTANTIATE_TEST_SUITE_P(All, States,
                         testing::Values(SetupSent, Connected, SecurityPending, CapabilityPending,
                                         Secured, ReconfigPending, Active, ReestablishWait,
                                         Releasing),
                         [](const auto& tested) { return kNames.at(tested.param); });

TEST_P(States, EveryInputHasADefinedEnd) {
  const UeState state = GetParam();
  size_t tried = 0;
  for (const Input& input : inputs()) {
    if (input.not_in.contains(state)) continue;
    SCOPED_TRACE(input.name);
    ++tried;
    Network net;
    TestUe& ue = reach(net, state);
    ASSERT_EQ(net.state(ue), state);
    input.send(net, ue);
    const auto next = input.leads_to.find(state);
    const UeState expected = next != input.leads_to.end() ? next->second : state;
    const auto after = net.state(ue);
    ASSERT_TRUE(after.has_value()) << "the UE is gone";
    EXPECT_EQ(kNames.at(*after), kNames.at(expected));

    // However it stands, the AMF can end it.
    ue.held.reset();
    ue.deaf = true;
    if (net.ngap.knows(ue.key) && !net.ngap.ue(ue.key).release_commanded) {
      net.deliver(ue, ContextReleaseCommand{});
    }
    net.pass(12'000);  // also UEs that NGAP does not know
    EXPECT_TRUE(net.empty());
  }
  EXPECT_GT(tried, 15U);
}

// PDCP waits for a message that cannot come any more. The connection ends in every state.
TEST_P(States, AnSrbThatIsStuckEndsTheConnection) {
  const UeState state = GetParam();
  for (const Lcid lcid : {Lcid{1}, Lcid{2}}) {
    Network net;
    TestUe& ue = reach(net, state);
    const UeKey key = ue.key;
    net.rrc->on_srb_stuck(key, lcid);
    net.run();
    if (state == SetupSent) {
      EXPECT_FALSE(net.state(ue).has_value()) << "nobody else knows it";
      continue;
    }
    EXPECT_EQ(net.state(ue), state == SecurityPending ? Connected : state);
    ASSERT_EQ(net.ngap.release_requests.size(), state == Releasing ? 0U : 1U);
    if (state != Releasing) {
      EXPECT_EQ(net.ngap.release_requests[0].cause.value,
                static_cast<uint8_t>(RadioNetworkCause::FailureInRadioInterfaceProcedure));
      EXPECT_EQ(net.ngap.open_requests(key), 0U);
      net.rrc->on_srb_stuck(key, lcid);  // the other SRB
      EXPECT_EQ(net.ngap.release_requests.size(), 1U);
      net.deliver(ue, ContextReleaseCommand{});
    }
    net.pass(120);
    EXPECT_TRUE(net.empty());
  }
}

// The same with nothing but time.
TEST_P(States, NoStateLastsForever) {
  const UeState state = GetParam();
  Network net;
  TestUe& ue = reach(net, state);
  ue.deaf = true;
  net.pass(11'000);
  const bool waits_for_the_ue = state != SetupSent && state != Releasing;
  const bool counts_data_in_ran_up = state == Active;
  EXPECT_EQ(net.ngap.release_requests.size(), waits_for_the_ue && !counts_data_in_ran_up ? 1U : 0U);
  if (!waits_for_the_ue) {
    EXPECT_TRUE(net.empty());
  }
}

// A UE that comes back without SRB2 and a DRB cannot be re-established (5.3.7.1). A request that
// is valid all the same shows that the old connection is over.
TEST(ReestablishmentInOtherStates, StartsFromTheBeginning) {
  for (const UeState state : {CapabilityPending, Secured}) {
    SCOPED_TRACE(kNames.at(state));
    Network net;
    TestUe& ue = reach(net, state);
    ue.mode = Answer::AtOnce;
    const UeKey old = ue.key;
    ue.reestablish();
    net.run();
    EXPECT_EQ(ue.received.back().name, "rrcSetup");
    EXPECT_NE(ue.key, old);
    EXPECT_EQ(net.ngap.release_requests.size(), 1U);
    net.ngap.deliver({old, ContextReleaseCommand{}});
    net.pass(200);
    EXPECT_EQ(net.rrc->ue_count(), 1U);
  }
}

}  // namespace
}  // namespace gstack::ran::rrc::test
