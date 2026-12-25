#include <gtest/gtest.h>

#include <vector>

#include "ran/rrc/codec/capability.h"
#include "tests/ran/rrc_ue/network.h"
#include "tests/ran/rrc_ue/uplink.h"

// ran-protocols.md 6.3: how a phone connects, step by step.
namespace gstack::ran::rrc::test {
namespace {

using Command = L2Command::Type;

constexpr FiveGSTmsi kTmsi{.amf_set = 362, .amf_pointer = 5, .tmsi = 0xDEADBEEF};

TEST(Attach, TheStepsOfTheProtocol) {
  Network net;
  net.start();
  EXPECT_TRUE(net.slot.mib.has_value());  // 1
  EXPECT_EQ(net.slot.system_info.at(0),   // 2
            encode_sib1(net.cell, {}).value());
  EXPECT_TRUE(net.slot.admission->ra_enabled);  // 3, 4 are the business of MAC
  TestUe& ue = net.add_ue();
  ue.mode = Answer::Held;
  ue.initial_nas = {0x7E, 0x00, 0x41, 0x79};
  ue.connect(6, kTmsi);  // 5, mo-VideoCall
  net.run();
  EXPECT_EQ(ue.received.back().name, "rrcSetup");  // 6
  EXPECT_EQ(net.state(ue), UeState::SetupSent);
  EXPECT_EQ(net.l2_commands_since(net.slot.commands.size() - 2),
            (std::vector<Command>{Command::AddUe, Command::CcchResponse}));
  EXPECT_EQ(net.ngap.ue_count(), 0U);

  ue.answer();  // 7
  net.run();
  EXPECT_EQ(net.state(ue), UeState::Connected);
  ASSERT_TRUE(net.ngap.knows(ue.key));  // 8
  const InitialUeInfo& initial = net.ngap.ue(ue.key).initial;
  EXPECT_EQ(initial.nas, ue.initial_nas);
  EXPECT_EQ(initial.cause, EstablishmentCause::MoVideoCall);
  EXPECT_EQ(initial.selected_plmn.mcc, net.cell.plmn.mcc);
  ASSERT_TRUE(initial.tmsi.has_value());
  EXPECT_EQ(initial.tmsi->amf_set, kTmsi.amf_set);
  EXPECT_EQ(initial.tmsi->amf_pointer, kTmsi.amf_pointer);
  EXPECT_EQ(initial.tmsi->tmsi, kTmsi.tmsi);
  EXPECT_FALSE(initial.amf_set.has_value());

  for (const uint8_t step : {uint8_t{0x56}, uint8_t{0x5D}}) {  // 9: authentication, NAS SMC
    const Bytes down{0x7E, 0x00, step}, up{0x7E, 0x00, static_cast<uint8_t>(step + 1)};
    net.deliver(ue, DownlinkNas{down, std::nullopt});
    net.run();
    EXPECT_EQ(ue.nas.back(), down);
    EXPECT_EQ(ue.received.back().lcid, 1);
    EXPECT_FALSE(ue.received.back().ciphered);
    ue.send_nas(up);
    net.run();
    EXPECT_EQ(net.ngap.uplink.back().nas, up);
  }

  ContextSetupRequest request{};  // 10
  request.security = {.nea_mask = 0xC000, .nia_mask = 0xC000};
  request.k_gnb = ue.k_gnb;
  request.nas = {0x7E, 0x02, 0x42};  // Registration accept
  net.deliver(ue, request);
  net.run();
  EXPECT_EQ(net.state(ue), UeState::SecurityPending);
  EXPECT_EQ(ue.received.back().name, "securityModeCommand");  // 11
  ue.answer();                                                // 12
  net.run();
  EXPECT_EQ(net.state(ue), UeState::CapabilityPending);
  EXPECT_EQ(ue.received.back().name, "ueCapabilityEnquiry");  // 13
  EXPECT_TRUE(ue.received.back().ciphered);
  EXPECT_TRUE(net.ngap.capabilities.empty());
  ue.answer();  // 14
  net.run();
  EXPECT_EQ(net.state(ue), UeState::Secured);
  ASSERT_EQ(net.ngap.capabilities.size(), 1U);  // 15
  EXPECT_GT(net.ngap.capabilities[0].nas.size(), ue.capability.size());
  ASSERT_EQ(net.ngap.context_setups.size(), 1U);  // 16
  EXPECT_TRUE(net.ngap.context_setups[0].ok);
  EXPECT_EQ(ue.nas.back(), request.nas);  // 17
  ue.send_nas({0x7E, 0x02, 0x43});        // 18: with the request for a session
  net.run();
  EXPECT_EQ(net.ngap.uplink.back().nas, (Bytes{0x7E, 0x02, 0x43}));

  SessionSetupRequest sessions{{Network::session(1, {Network::flow(9, 9)}, {0x7E, 0x02, 0x68})},
                               Ambr{100'000'000, 10'000'000},
                               {}};  // 19
  const size_t before = net.slot.commands.size();
  net.deliver(ue, sessions);
  net.run();
  EXPECT_EQ(net.state(ue), UeState::ReconfigPending);
  EXPECT_EQ(ue.received.back().name, "rrcReconfiguration");  // 20
  EXPECT_EQ(ue.received.back().lcid, 1);
  EXPECT_EQ(net.l2_commands_since(before), std::vector<Command>{Command::ReconfigureUe});
  EXPECT_FALSE(net.slot.ue(ue.key).bearers.at(4).dl_open);
  EXPECT_TRUE(net.up.ue(ue.key).drbs.contains(1)) << "ran-up is ready before the UE";
  EXPECT_TRUE(net.ngap.session_setups.empty());
  ue.answer();  // 21
  net.run();
  EXPECT_EQ(net.state(ue), UeState::Active);
  EXPECT_EQ(net.l2_commands_since(before),
            (std::vector<Command>{Command::ReconfigureUe, Command::ActivateConfig,
                                  Command::ResumeBearers}));
  EXPECT_EQ(ue.nas.back(), (Bytes{0x7E, 0x02, 0x68}));
  ASSERT_EQ(net.ngap.session_setups.size(), 1U);  // 22
  const SessionResult& result = net.ngap.session_setups[0].sessions.at(0);
  EXPECT_TRUE(result.ok);
  EXPECT_EQ(result.dl.teid, net.up.ue(ue.key).sessions.at(1).dl_teid);
  EXPECT_EQ(result.dl.teid >> 8 & 0xFFF, 0U) << "the index of the UE";
  EXPECT_EQ(result.dl.teid & 0xFF, 1U) << "the PDU session";
  EXPECT_NE(result.dl.teid >> 20, 0U);
  EXPECT_TRUE(net.consistent(ue));  // 23
  const UeL2Config& config = net.configs->view(net.slot.ue(ue.key).active);
  EXPECT_EQ(config.pdsch.mcs_table, McsTable::Qam256);
  EXPECT_EQ(config.sched.ambr_ul, 10'000'000U);

  net.deliver(ue, DownlinkNas{{1, 2, 3}, std::nullopt});
  net.run();
  EXPECT_EQ(ue.received.back().lcid, 2) << "6.2";
}

// 6.3: sessions in the INITIAL CONTEXT SETUP REQUEST, capabilities from the AMF
TEST(Attach, AContextWithSessionsGetsOneAnswer) {
  Network net;
  net.start();
  TestUe& ue = net.add_ue();
  ue.connect();
  net.run();
  ContextSetupRequest request{};
  request.security = {.nea_mask = 0x4000, .nia_mask = 0x4000};
  request.k_gnb = ue.k_gnb;
  request.nas = {1};
  request.radio_capability =
      encode_radio_capability(
          std::vector<RatCapability>{{RatCapability::Rat::Nr, full_capability()}})
          .value();
  SessionSetup wrong = Network::session(3, {Network::flow(1, 9)}, {3});
  wrong.snssai.sst = 9;
  request.sessions = {Network::session(1, {Network::flow(9, 9)}, {2}), wrong,
                      Network::session(2, {Network::flow(5, 5)}, {4})};
  net.deliver(ue, request);
  net.run();
  EXPECT_EQ(ue.count("ueCapabilityEnquiry"), 0U);
  EXPECT_TRUE(net.ngap.capabilities.empty()) << "the AMF has them";
  EXPECT_EQ(net.state(ue), UeState::Active);
  ASSERT_EQ(net.ngap.context_setups.size(), 1U);
  EXPECT_TRUE(net.ngap.context_setups[0].ok);
  EXPECT_EQ(net.ngap.context_setups[0].sessions.size(), 3U);
  EXPECT_FALSE(net.ngap.context_setups[0].sessions[1].ok);
  EXPECT_EQ(ue.nas, (std::vector<Bytes>{{1}, {2}, {4}})) << "in the order of the AMF";
  EXPECT_EQ(ue.count("dlInformationTransfer"), 0U);
  EXPECT_EQ(ue.drbs.size(), 2U);
  EXPECT_TRUE(net.consistent(ue));
}

// ULDedicatedMessageSegment
TEST(Attach, CapabilitiesComeInSegments) {
  for (const size_t octets : {size_t{10}, size_t{60}, size_t{5000}}) {
    Network net;
    net.start();
    TestUe& ue = net.add_ue();
    ue.segment_octets = octets;
    net.secure(ue);
    EXPECT_EQ(net.state(ue), UeState::Secured) << octets;
    EXPECT_EQ(net.ngap.capabilities.size(), 1U);
    net.set_up_session(ue, 1, {Network::flow(9, 9)});
    EXPECT_EQ(net.configs->view(net.slot.ue(ue.key).active).pusch.mcs_table, McsTable::Qam256);
  }
}

TEST(Attach, AUeWithoutCapabilitiesIsServedAllTheSame) {
  Network net;
  net.start();
  TestUe& ue = net.add_ue();
  ue.capability.clear();
  net.secure(ue);
  net.set_up_session(ue, 1, {Network::flow(9, 9)});
  EXPECT_TRUE(net.consistent(ue));
  EXPECT_EQ(net.configs->view(net.slot.ue(ue.key).active).pdsch.mcs_table, McsTable::Qam64);
}

// 6.4: SecurityModeFailure
TEST(Attach, AUeThatRefusesSecurityIsReleased) {
  Network net;
  net.start();
  TestUe& ue = net.add_ue();
  ue.refuses_security = true;
  net.secure(ue, {Network::session(1, {Network::flow(9, 9)})});
  ASSERT_EQ(net.ngap.context_setups.size(), 1U);
  EXPECT_FALSE(net.ngap.context_setups[0].ok);
  EXPECT_EQ(net.ngap.context_setups[0].sessions.size(), 1U);
  ASSERT_EQ(net.ngap.release_requests.size(), 1U);
  net.deliver(ue, ContextReleaseCommand{net.ngap.release_requests[0].cause});
  net.pass(10);
  EXPECT_EQ(ue.received.back().name, "rrcRelease");
  EXPECT_FALSE(ue.received.back().ciphered) << "the UE has gone back to no protection";
  EXPECT_TRUE(net.empty());
}

// 6.4: a UE that has not taken the SecurityModeCommand yet cannot read a ciphered RRCRelease, and
// one that refuses the command never can.
TEST(Attach, AReleaseWaitsForTheAnswerToTheSecurityModeCommand) {
  for (const bool refused : {false, true}) {
    SCOPED_TRACE(refused);
    Network net;
    net.start();
    TestUe& ue = net.add_ue();
    ue.connect();
    net.run();
    ue.refuses_security = refused;
    ue.mode = Answer::Held;
    net.context_setup(ue);
    ASSERT_TRUE(ue.held && ue.held->name == "securityModeCommand");
    const size_t before = net.slot.dl_srb.size();
    net.deliver(ue, ContextReleaseCommand{});
    net.pass(900);
    EXPECT_EQ(net.state(ue), UeState::Releasing);
    EXPECT_EQ(net.slot.dl_srb.size(), before);
    ue.send_nas({0x7E, 9});  // without protection; the core has let the UE go
    const size_t uplink = net.ngap.uplink.size();
    ue.mode = Answer::AtOnce;
    ue.answer();
    net.pass(10);
    EXPECT_EQ(net.ngap.uplink.size(), uplink);
    EXPECT_EQ(ue.received.back().name, "rrcRelease");
    EXPECT_EQ(ue.received.back().ciphered, !refused);
    EXPECT_EQ(ue.count("ueCapabilityEnquiry"), 0U);
    EXPECT_TRUE(net.ngap.release_requests.empty());
    EXPECT_TRUE(net.empty());
  }
}

TEST(Attach, AReleaseDoesNotWaitForEver) {
  for (const bool lost : {false, true}) {
    SCOPED_TRACE(lost);
    Network net;
    net.start();
    TestUe& ue = net.add_ue();
    ue.connect();
    net.run();
    ue.mode = Answer::Held;
    net.context_setup(ue);
    const size_t before = net.slot.dl_srb.size();
    net.pass(400);
    net.deliver(ue, ContextReleaseCommand{});
    if (lost) net.fail_link(ue, L2Event::RlfCause::Dtx);
    net.pass(580);  // of the second that the UE had for its answer
    EXPECT_EQ(net.state(ue), UeState::Releasing);
    EXPECT_EQ(net.slot.dl_srb.size(), before);
    net.pass(40);
    EXPECT_EQ(net.slot.dl_srb.size(), lost ? before : before + 1);
    EXPECT_EQ(net.state(ue).has_value(), !lost);
    net.pass(110);
    EXPECT_TRUE(net.empty());
  }
}

// 6.3: the UE has sent NAS before the SecurityModeCommand reaches it, so without protection (TS
// 38.331 B.1). The core gets it, in its order, and the context setup goes on.
TEST(Attach, NasMayCrossWithTheSecurityModeCommand) {
  Network net;
  net.start();
  TestUe& ue = net.add_ue();
  ue.connect();
  net.run();
  const size_t before = net.ngap.uplink.size();
  ue.send_nas({0x7E, 1});
  ue.send_nas({0x7E, 2});
  ue.mode = Answer::Held;
  net.context_setup(ue);
  ASSERT_TRUE(ue.held && ue.held->name == "securityModeCommand");
  ue.send_nas({0x7E, 3});  // while it works on the command
  ue.mode = Answer::AtOnce;
  ue.answer();
  ue.send_nas({0x7E, 4});
  net.run();
  ASSERT_EQ(net.ngap.uplink.size(), before + 4);
  for (uint8_t i = 0; i < 4; ++i) {
    EXPECT_EQ(net.ngap.uplink[before + i].nas, (Bytes{0x7E, static_cast<uint8_t>(i + 1)}));
  }
  ASSERT_EQ(net.ngap.context_setups.size(), 1U);
  EXPECT_TRUE(net.ngap.context_setups[0].ok);
  EXPECT_EQ(net.state(ue), UeState::Secured);
}

// Whoever has not got the key cannot say that it is in use.
TEST(Attach, AnUnprotectedSecurityModeCompleteIsRefused) {
  Network net;
  net.start();
  TestUe& ue = net.add_ue();
  ue.connect();
  net.run();
  ue.mode = Answer::Held;
  net.context_setup(ue);
  ASSERT_TRUE(ue.held && ue.held->name == "securityModeCommand");
  ue.send(1, security_mode_complete(net.open_transaction(ue)));
  net.run();
  ASSERT_EQ(net.ngap.context_setups.size(), 1U);
  EXPECT_FALSE(net.ngap.context_setups[0].ok);
  EXPECT_NE(net.state(ue), UeState::Secured);
  EXPECT_EQ(ue.count("ueCapabilityEnquiry"), 0U);
  EXPECT_EQ(net.ngap.release_requests.size(), 1U);
}

TEST(Attach, WithoutACommonAlgorithmThereIsNoContext) {
  Network net;
  net.start();
  TestUe& ue = net.add_ue();
  ue.connect();
  net.run();
  ContextSetupRequest request{};
  request.security = {.nea_mask = 0x2000, .nia_mask = 0x4000};  // NEA3 only
  net.deliver(ue, request);
  net.run();
  EXPECT_EQ(ue.count("securityModeCommand"), 0U);
  ASSERT_EQ(net.ngap.context_setups.size(), 1U);
  EXPECT_FALSE(net.ngap.context_setups[0].ok);
  EXPECT_EQ(net.ngap.context_setups[0].cause.value,
            static_cast<uint8_t>(RadioNetworkCause::AlgorithmsNotSupported));
  EXPECT_EQ(net.ngap.release_requests.size(), 1U);
}

TEST(Attach, NullAlgorithmsOnlyIfTheConfigurationNamesThem) {
  Network::Options options = Network::defaults();
  options.rrc.cipher_order.clear();
  options.rrc.cipher_order.push_back(NeaId::Nea0);
  Network net(options);
  net.start();
  TestUe& ue = net.add_ue();
  net.secure(ue);
  EXPECT_EQ(ue.nea, 0);
  EXPECT_FALSE(ue.received.back().ciphered);
  net.set_up_session(ue, 1, {Network::flow(9, 9)});
  EXPECT_FALSE(net.up.ue(ue.key).drbs.at(1).tx_security.cipher);
  EXPECT_TRUE(net.consistent(ue));
}

// The UE is told, and then everything of it goes.
TEST(Attach, AReleaseLeavesNothing) {
  Network net;
  TestUe& ue = net.active_ue();
  const size_t before = net.slot.commands.size();
  net.deliver(ue, ContextReleaseCommand{{NgapCause::Group::Nas, 0}});
  EXPECT_EQ(net.state(ue), UeState::Releasing);
  net.run();
  EXPECT_EQ(ue.received.back().name, "rrcRelease");
  EXPECT_TRUE(ue.received.back().ciphered);
  EXPECT_EQ(net.l2_commands_since(before), std::vector<Command>{Command::RemoveUe})
      << "as soon as the RLC of the UE has the message";
  ASSERT_EQ(net.ngap.released.size(), 1U);
  EXPECT_EQ(net.ngap.released[0].sessions, std::vector<PduSessionId>{1});
  EXPECT_TRUE(net.ngap.released[0].commanded);
  EXPECT_TRUE(net.empty());

  // Without the acknowledgement: 100 ms
  TestUe& silent = net.active_ue();
  silent.acknowledges = false;
  net.deliver(silent, ContextReleaseCommand{{NgapCause::Group::Nas, 0}});
  net.pass(90);
  EXPECT_EQ(net.state(silent), UeState::Releasing);
  net.pass(30);
  EXPECT_TRUE(net.empty());
}

// What the AMF sends in front of the command still goes out, on the right SRB or not at all (6.2).
TEST(Attach, TheLastNasMessagesGoOutBeforeTheRelease) {
  Network net;
  TestUe& ue = net.active_ue();
  ue.mode = Answer::Held;
  net.set_up_session(ue, 2, {Network::flow(5, 5)});
  net.deliver(ue, DownlinkNas{{0x46}, std::nullopt});
  net.deliver(ue, ContextReleaseCommand{});
  net.run();
  EXPECT_EQ(ue.nas.back(), Bytes{0x46});
  EXPECT_EQ(ue.count("rrcRelease"), 1U);

  TestUe& young = net.add_ue();
  net.secure(young);
  young.mode = Answer::Held;
  net.set_up_session(young, 1, {Network::flow(9, 9)});  // SRB2 comes with it
  net.deliver(young, DownlinkNas{{0x47}, std::nullopt});
  net.deliver(young, ContextReleaseCommand{});
  net.run();
  EXPECT_EQ(young.count("dlInformationTransfer"), 0U);
  ASSERT_EQ(net.ngap.not_delivered.size(), 1U);
  EXPECT_EQ(net.ngap.not_delivered[0].nas, Bytes{0x47});
  EXPECT_EQ(young.count("rrcRelease"), 1U);
}

TEST(Attach, ASetupThatIsNotAnsweredEnds) {
  Network net;
  net.start();
  TestUe& ue = net.add_ue();
  ue.deaf = true;
  ue.connect();
  net.run();
  EXPECT_EQ(net.rrc->ue_count(), 1U);
  net.pass(1060);  // sf64 + 1 s
  EXPECT_EQ(net.rrc->ue_count(), 1U);
  net.pass(30);
  EXPECT_TRUE(net.empty());
}

TEST(Attach, AWrongSetupCompleteEndsTheConnection) {
  for (const bool wrong_plmn : {true, false}) {
    Network net;
    net.start();
    TestUe& ue = net.add_ue();
    ue.mode = Answer::Held;
    ue.connect();
    net.run();
    ue.mode = Answer::AtOnce;
    // A UE that names a PLMN that SIB1 does not have, or sends no NAS message
    ue.answer_setup(wrong_plmn ? 2 : 1, wrong_plmn ? Bytes{1} : Bytes{});
    net.run();
    EXPECT_EQ(ue.received.back().name, "rrcRelease");
    EXPECT_EQ(net.ngap.ue_count(), 0U);
    EXPECT_TRUE(net.empty());
  }
}

// 5.3.13: the gNB has no RRC_INACTIVE.
TEST(Attach, AResumeRequestGetsANewConnection) {
  Network net;
  net.start();
  TestUe& ue = net.add_ue();
  ue.connect_with(resume_request(2));  // mt-Access
  net.run();
  ASSERT_TRUE(net.ngap.knows(ue.key));
  EXPECT_EQ(net.ngap.ue(ue.key).initial.cause, EstablishmentCause::MtAccess);
}

TEST(Attach, BrokenMessagesOnSrb0GetNoAnswer) {
  Network net;
  net.start();
  for (const Bytes& message : {Bytes{0xFF}, Bytes{0x80, 0, 0, 0, 0, 0}, Bytes(6, 0xFF)}) {
    net.slot.send_ccch(message);
  }
  net.run();
  EXPECT_TRUE(net.slot.ccch.empty());
  EXPECT_TRUE(net.empty());
}

}  // namespace
}  // namespace gstack::ran::rrc::test
