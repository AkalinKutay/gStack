#include <gtest/gtest.h>

#include <array>
#include <numeric>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "ran/ngap/codec/transfers.h"
#include "tests/ran/ngap_codec/support.h"

// Messages of the AMF. Their contents are those of downlink_messages() and downlink_variants() in
// tests/vectors/ngap/gen_vectors.py.
namespace gstack::ran::ngap {
namespace {

using test::str;
using test::Strings;
using test::strs;
using test::vector_octets;

constexpr UeIds kUe{(uint64_t{1} << 40) - 1, 0xFFFFFFFF};
const Strings kReport = {"82:2:0", "102:0:1"};

std::array<uint8_t, 32> key() {
  std::array<uint8_t, 32> octets{};
  std::iota(octets.begin(), octets.end(), uint8_t{0});
  return octets;
}

// Decodes a message that has nothing wrong with it.
template <class Message>
Message decoded(const std::string& name) {
  const Received received = decode(vector_octets("downlink.txt", name));
  EXPECT_TRUE(received.header) << name;
  EXPECT_FALSE(received.reply) << name;
  if (!received.message || !std::holds_alternative<Message>(*received.message)) {
    ADD_FAILURE() << name << ": not the expected message";
    return {};
  }
  return std::get<Message>(*received.message);
}

std::string str(const Findings::Session& session) {
  std::string out = std::to_string(session.id) + ": " + str(session.cause);
  for (const IeDiagnostic& ie : session.ies) out += " " + str(ie);
  return out;
}
std::string str(const Findings::Flow& flow) {
  return std::to_string(flow.session) + "/" + std::to_string(flow.qfi) + ": " + str(flow.cause);
}
template <class T>
Strings findings(const std::vector<T>& values) {
  Strings out;
  out.reserve(values.size());
  for (const T& value : values) out.push_back(str(value));
  return out;
}

TEST(NgapDownlink, NgSetupResponse) {
  const auto message = decoded<NgSetupResponse>("NGSetupResponse");
  EXPECT_EQ(message.amf_name, "gstack-amf");
  EXPECT_EQ(strs(message.guamis), (Strings{"001-01/81/201/21", "310-410/82/202/22"}));
  ASSERT_EQ(message.plmns.size(), 2U);
  EXPECT_EQ(str(message.plmns[0].plmn), "001-01");
  EXPECT_EQ(strs(message.plmns[0].slices), (Strings{"1", "1-000007"}));
  EXPECT_EQ(str(message.plmns[1].plmn), "310-410");
  EXPECT_EQ(strs(message.plmns[1].slices), (Strings{"255-fffffe"}));
  EXPECT_EQ(strs(message.reported), kReport);

  EXPECT_EQ(decoded<NgSetupResponse>("ng_setup_response_long_name").amf_name,
            std::string(151, 'a'));
}

TEST(NgapDownlink, NgSetupFailure) {
  const auto message = decoded<NgSetupFailure>("NGSetupFailure");
  EXPECT_EQ(str(message.cause), "4/4");
  EXPECT_EQ(message.time_to_wait_s, 20);
  EXPECT_EQ(strs(message.reported), kReport);
}

TEST(NgapDownlink, RanConfigurationUpdateOutcomes) {
  EXPECT_EQ(
      strs(
          decoded<RanConfigurationUpdateAcknowledge>("RANConfigurationUpdateAcknowledge").reported),
      kReport);
  const auto failure = decoded<RanConfigurationUpdateFailure>("RANConfigurationUpdateFailure");
  EXPECT_EQ(str(failure.cause), "4/4");
  EXPECT_EQ(failure.time_to_wait_s, 20);
  EXPECT_EQ(strs(failure.reported), kReport);
}

TEST(NgapDownlink, AmfConfigurationUpdate) {
  const auto message = decoded<AmfConfigurationUpdate>("AMFConfigurationUpdate");
  EXPECT_EQ(message.amf_name, "gstack-amf");
  ASSERT_TRUE(message.guamis && message.plmns);
  EXPECT_EQ(message.guamis->size(), 2U);
  EXPECT_EQ(message.plmns->size(), 2U);

  const auto empty = decoded<AmfConfigurationUpdate>("amf_configuration_update_empty");
  EXPECT_FALSE(empty.amf_name || empty.guamis || empty.plmns);
}

TEST(NgapDownlink, NgReset) {
  const Strings connections = {"5/6", "7/-", "-/8", "-/-"};
  const auto part = decoded<NgReset>("NGReset");
  EXPECT_EQ(str(part.cause), "1/0");
  EXPECT_EQ(strs(part.connections), connections);

  const auto all = decoded<NgReset>("ng_reset_all");
  EXPECT_EQ(str(all.cause), "4/3");
  EXPECT_TRUE(all.connections.empty());

  const auto acknowledge = decoded<NgResetAcknowledge>("NGResetAcknowledge");
  EXPECT_EQ(strs(acknowledge.connections), connections);
  EXPECT_EQ(strs(acknowledge.findings.ies), kReport);
  EXPECT_TRUE(decoded<NgResetAcknowledge>("ng_reset_acknowledge_all").connections.empty());
}

TEST(NgapDownlink, ErrorIndication) {
  const auto message = decoded<ErrorIndication>("ErrorIndication");
  EXPECT_EQ(message.amf, kUe.amf);
  EXPECT_EQ(message.ran, kUe.ran);
  EXPECT_EQ(str(message.cause), "3/4");
  ASSERT_TRUE(message.diagnostics);
  EXPECT_EQ(message.diagnostics->procedure, Procedure::NgSetup);
  EXPECT_EQ(message.diagnostics->triggering_message, TriggeringMessage::Initiating);
  EXPECT_EQ(message.diagnostics->procedure_criticality, Criticality::Reject);
  EXPECT_EQ(strs(message.diagnostics->ies), kReport);
}

TEST(NgapDownlink, AmfStatusIndication) {
  EXPECT_EQ(strs(decoded<AmfStatusIndication>("AMFStatusIndication").unavailable),
            (Strings{"001-01/83/203/23", "001-01/84/204/24"}));
}

TEST(NgapDownlink, Overload) {
  const Overload overload = decoded<OverloadStart>("OverloadStart").overload;
  EXPECT_TRUE(overload.active);
  EXPECT_EQ(overload.action, 1);  // reject-rrc-cr-signalling
  EXPECT_EQ(overload.reduction_percent, 99);
  const Overload empty = decoded<OverloadStart>("overload_start_empty").overload;
  EXPECT_TRUE(empty.active);
  EXPECT_EQ(empty.action, 0xFF);
  EXPECT_EQ(empty.reduction_percent, 0);
  decoded<OverloadStop>("OverloadStop");
}

TEST(NgapDownlink, DownlinkNasTransport) {
  const auto message = decoded<DownlinkNasTransport>("DownlinkNASTransport");
  EXPECT_EQ(message.ue, kUe);
  EXPECT_EQ(message.request.nas, (Bytes{0x7e, 0x00, 0x56}));
  EXPECT_EQ(str(message.request.ue_ambr), "3000000000/4000000000000");
  EXPECT_EQ(message.radio_capability, (Bytes{4, 5}));
  EXPECT_TRUE(message.radio_capability_wanted);
}

void expect_two_sessions(const std::vector<SessionSetup>& sessions) {
  ASSERT_EQ(sessions.size(), 2U);
  const SessionSetup& data = sessions[0];
  EXPECT_EQ(data.id, 1);
  EXPECT_EQ(str(data.snssai), "1");
  EXPECT_EQ(data.type, PduSessionType::Ipv4);
  EXPECT_EQ(str(data.ul), "0a010203#01020304");
  EXPECT_EQ(str(data.ambr), "1000000000/200000000");
  EXPECT_EQ(str(data.security), "1/0/64/0");  // preferred, required; UL 64 kbit/s, DL no limit
  EXPECT_EQ(strs(data.flows), (Strings{"1: 9 p90 280ms 1e-6 arp8"}));
  EXPECT_EQ(data.nas, (Bytes{0x7e, 0x01}));
  const SessionSetup& ims = sessions[1];
  EXPECT_EQ(ims.id, 255);
  EXPECT_EQ(str(ims.snssai), "2-123456");
  EXPECT_EQ(ims.type, PduSessionType::Ipv4v6);
  EXPECT_EQ(str(ims.ul), "a0a1a2a3a4a5a6a7a8a9aaabacadaeaf#fffffffe");
  EXPECT_FALSE(ims.security);
  // 121 * 0.5 ms - 20 ms for the dynamic 5QI
  EXPECT_EQ(strs(ims.flows), (Strings{"5: 5 p10 80ms 1e-6 arp2c",
                                      "63: 1 p19 80ms 1e-2 w1000 44100/44101 88200/88201n arp1cv",
                                      "7: 130 p25 40ms 3e-4 w3000 1/2 3/4 arp1"}));
  EXPECT_TRUE(ims.nas.empty());
}

TEST(NgapDownlink, InitialContextSetupRequest) {
  const auto message = decoded<InitialContextSetupRequest>("InitialContextSetupRequest");
  const ContextSetupRequest& request = message.request;
  EXPECT_EQ(message.ue, kUe);
  EXPECT_EQ(str(request.guami), "001-01/85/205/25");
  EXPECT_EQ(request.security.nea_mask, 0xE000);
  EXPECT_EQ(request.security.nia_mask, 0x6000);
  EXPECT_EQ(request.k_gnb, key());
  EXPECT_EQ(str(request.ue_ambr), "3000000000/4000000000000");
  EXPECT_EQ(request.nas, (Bytes{0x7e, 0x02, 0x42}));
  EXPECT_EQ(request.radio_capability, (Bytes{1, 2, 3}));
  expect_two_sessions(request.sessions);
}

TEST(NgapDownlink, InitialContextSetupWithoutSession) {
  const Received received =
      decode(vector_octets("downlink.txt", "initial_context_setup_without_session"));
  ASSERT_TRUE(received.message);
  const auto& message = std::get<InitialContextSetupRequest>(*received.message);
  EXPECT_FALSE(message.request.ue_ambr);
  EXPECT_TRUE(message.request.sessions.empty());
  EXPECT_EQ(message.request.nas, (Bytes{0x7e, 0x02, 0x42}));
  // The IEs that were left out are named for the log.
  EXPECT_EQ(strs(received.ignored), (Strings{"18:1:0", "36:1:0", "31:1:0", "34:1:0"}));

  // The 17th algorithm belongs to a later release.
  EXPECT_EQ(decoded<InitialContextSetupRequest>("initial_context_setup_17_algorithms")
                .request.security.nea_mask,
            0xE000);
}

TEST(NgapDownlink, UeContextReleaseCommand) {
  const auto message = decoded<UeContextReleaseCommand>("UEContextReleaseCommand");
  EXPECT_EQ(message.amf, 70000U);
  EXPECT_EQ(message.ran, 300U);
  EXPECT_EQ(str(message.cause), "2/0");
  const auto without = decoded<UeContextReleaseCommand>("release_command_without_ran_id");
  EXPECT_EQ(without.amf, 1U);
  EXPECT_FALSE(without.ran);
  EXPECT_EQ(str(without.cause), "0/4");
}

TEST(NgapDownlink, UeContextModificationRequest) {
  const auto message = decoded<UeContextModificationRequest>("UEContextModificationRequest");
  EXPECT_EQ(message.ue, kUe);
  EXPECT_EQ(message.request.k_gnb, key());
  EXPECT_EQ(str(message.request.ue_ambr), "3000000000/4000000000000");
  ASSERT_TRUE(message.request.security);
  EXPECT_EQ(message.request.security->nia_mask, 0x6000);
  EXPECT_EQ(message.new_amf_ue_id, uint64_t{1} << 32);
  EXPECT_EQ(str(message.request.new_guami), "001-01/86/206/26");
}

TEST(NgapDownlink, PduSessionResourceSetupRequest) {
  const auto message = decoded<PduSessionResourceSetupRequest>("PDUSessionResourceSetupRequest");
  EXPECT_EQ(message.ue, kUe);
  EXPECT_EQ(message.request.nas, (Bytes{0x7e, 0x03}));
  EXPECT_EQ(str(message.request.ue_ambr), "3000000000/4000000000000");
  expect_two_sessions(message.request.sessions);
}

TEST(NgapDownlink, PduSessionResourceReleaseCommand) {
  const auto message =
      decoded<PduSessionResourceReleaseCommand>("PDUSessionResourceReleaseCommand");
  EXPECT_EQ(message.ue, kUe);
  EXPECT_EQ(message.request.nas, (Bytes{0x7e, 0x04}));
  EXPECT_EQ(strs(message.request.sessions), (Strings{"1: 2/2", "9: 2/2"}));
  // 8.2.2.4: the second instance is ignored.
  EXPECT_EQ(
      strs(decoded<PduSessionResourceReleaseCommand>("release_command_twice").request.sessions),
      (Strings{"3: 2/0", "4: 2/0"}));
}

TEST(NgapDownlink, PduSessionResourceModifyRequest) {
  const auto message = decoded<PduSessionResourceModifyRequest>("PDUSessionResourceModifyRequest");
  EXPECT_EQ(message.ue, kUe);
  ASSERT_EQ(message.request.sessions.size(), 2U);
  const SessionModify& call = message.request.sessions[0];
  EXPECT_EQ(call.id, 2);
  EXPECT_EQ(call.nas, (Bytes{0x7e, 0x02}));
  EXPECT_FALSE(call.ambr || call.ul || call.security);
  EXPECT_EQ(strs(call.add_or_modify),
            (Strings{"2: 1 p20 80ms 1e-2 w2000 44100/44101 88200/88201n arp8",
                     "3: 2 p40 130ms 1e-3 w2000 44100/44101 88200/88201n arp8"}));
  EXPECT_EQ(strs(call.release), (Strings{"4: 0/46"}));
  const SessionModify& path = message.request.sessions[1];
  EXPECT_EQ(path.id, 3);
  EXPECT_TRUE(path.nas.empty());
  EXPECT_EQ(str(path.ambr), "7/8");
  EXPECT_EQ(str(path.ul), "a0a1a2a3a4a5a6a7a8a9aaabacadaeaf#00000009");
  EXPECT_EQ(str(path.security), "2/2/0/0");
  EXPECT_TRUE(path.add_or_modify.empty() && path.release.empty());
  // SD FFFFFF is none (TS 23.003 V17.11.0 28.4.2).
  ASSERT_EQ(message.slices.size(), 1U);
  EXPECT_EQ(message.slices[0].first, 3);
  EXPECT_EQ(str(message.slices[0].second), "3");
  EXPECT_TRUE(message.flows_without_qos.empty());
}

TEST(NgapDownlink, Paging) {
  const auto message = decoded<Paging>("Paging");
  EXPECT_EQ(str(message.request.tmsi), "3a5/2b/deadbeef");
  EXPECT_EQ(message.request.cycle_frames, 256);
  EXPECT_EQ(message.request.priority, 8);
  EXPECT_EQ(strs(message.areas), (Strings{"001-01/000001", "310-410/abcdef"}));
  const auto smallest = decoded<Paging>("paging_smallest");
  EXPECT_EQ(smallest.request.cycle_frames, 0);
  EXPECT_EQ(smallest.request.priority, 0);
}

TEST(NgapDownlink, UeRadioCapabilityCheckRequest) {
  const auto message = decoded<UeRadioCapabilityCheckRequest>("UERadioCapabilityCheckRequest");
  EXPECT_EQ(message.ue, kUe);
  EXPECT_EQ(message.request.radio_capability, (Bytes{6, 7}));
}

// --- Abnormal conditions that a message shows by itself (8.2.1.4, 8.2.3.4) --------------------

struct SetupCase {
  std::string name;
  Strings flows;  // of the one session that is left; none: no session is left
  Strings sessions, refused_flows;
};

TEST(NgapDownlink, AbnormalSetups) {
  const std::string data = "1: 9 p90 280ms 1e-6 arp8";
  for (const SetupCase& test : std::vector<SetupCase>{
           {"setup_twice", {data}, {"4: 0/28"}, {}},
           {"setup_without_ambr", {}, {"1: 0/23"}, {}},
           {"setup_gbr_without_rates", {data}, {}, {"1/2: 0/23"}},
           {"setup_delay_critical_without_burst", {data}, {}, {"1/2: 0/23"}},
           {"setup_unknown_5qi", {data}, {}, {"1/2: 0/34"}},
           {"setup_every_flow_refused", {}, {"1: 0/34"}, {}},
           {"setup_flow_twice", {data}, {}, {"1/2: 0/29"}},
           {"setup_without_effect", {data}, {}, {}},
       }) {
    SCOPED_TRACE(test.name);
    const auto message = decoded<PduSessionResourceSetupRequest>(test.name);
    EXPECT_EQ(findings(message.findings.sessions), test.sessions);
    EXPECT_EQ(findings(message.findings.flows), test.refused_flows);
    ASSERT_EQ(message.request.sessions.size(), test.flows.empty() ? 0U : 1U);
    if (!test.flows.empty()) {
      EXPECT_EQ(strs(message.request.sessions[0].flows), test.flows);
    }
  }
}

SessionSetup only_session(const std::string& name) {
  const auto message = decoded<PduSessionResourceSetupRequest>(name);
  EXPECT_TRUE(message.findings.sessions.empty() && message.findings.flows.empty());
  if (message.request.sessions.size() != 1) {
    ADD_FAILURE() << name << ": not one session";
    return {};
  }
  return message.request.sessions[0];
}

TEST(NgapDownlink, UnusualSetups) {
  // Ignored without a flow that they are for (9.3.4.1, 9.3.1.12)
  EXPECT_FALSE(only_session("setup_only_gbr").ambr);
  EXPECT_EQ(strs(only_session("setup_non_gbr_with_rates").flows),
            (Strings{"1: 9 p90 280ms 1e-6 arp8"}));
  // Without GBR information a dynamic 5QI is non-GBR. 121 * 0.5 ms less 20 ms, or 1 ms for the
  // delay-critical flow. The core uses up 15 and 20 ms; of 21 ms it leaves 1 ms.
  EXPECT_EQ(
      strs(only_session("setup_dynamic_flows").flows),
      (Strings{"1: 0 p25 40ms 3e-4 arp1", "2: 0 p25 59ms 3e-4 w2000 44100/44101 88200/88201n arp1",
               "3: 0 p25 1ms 3e-4 w2000 44100/44101 88200/88201n arp1", "4: 0 p25 1ms 3e-4 arp1",
               "5: 0 p25 1ms 3e-4 arp1"}));
  // TS 38.414 V17.0.0 5.3: the IPv4 address is in front.
  EXPECT_EQ(str(only_session("setup_dual_stack_upf").ul), "0a010203#0000000c");
  // 9.3.1.27: without a DL value the UL value counts for both.
  EXPECT_EQ(str(only_session("setup_uplink_limit_only").security), "0/2/64/64");
  EXPECT_EQ(str(only_session("setup_large_rates").ambr), "18446744073709551615/4000000000001");
}

// Outside the root a time is used as long as it fits (ran-protocols.md 8.3).
TEST(NgapDownlink, LongTimes) {
  EXPECT_EQ(strs(only_session("setup_longest_times").flows),
            (Strings{"1: 9 p90 280ms 1e-6 arp8",
                     "2: 1 p20 80ms 1e-2 w65535 44100/44101 88200/88201n arp8",
                     "3: 0 p25 32747ms 3e-4 arp1"}));
  for (const char* name : {"setup_too_long_window", "setup_too_long_budget"}) {
    SCOPED_TRACE(name);
    const auto message = decoded<PduSessionResourceSetupRequest>(name);
    EXPECT_TRUE(message.request.sessions.empty());
    EXPECT_EQ(findings(message.findings.sessions), (Strings{"1: 3/1 136:0:0"}));
  }
}

TEST(NgapDownlink, AbnormalModifications) {
  const auto twice = decoded<PduSessionResourceModifyRequest>("modify_twice");
  EXPECT_TRUE(twice.request.sessions.empty());
  EXPECT_EQ(findings(twice.findings.sessions), (Strings{"6: 0/28"}));

  const auto rates = decoded<PduSessionResourceModifyRequest>("modify_gbr_without_rates");
  ASSERT_EQ(rates.request.sessions.size(), 1U);
  EXPECT_EQ(strs(rates.request.sessions[0].add_or_modify), (Strings{"2: 5 p10 80ms 1e-6 arp8"}));
  EXPECT_EQ(findings(rates.findings.flows), (Strings{"1/1: 0/23"}));

  const auto none = decoded<PduSessionResourceModifyRequest>("modify_every_flow_refused");
  EXPECT_TRUE(none.request.sessions.empty());
  EXPECT_EQ(findings(none.findings.sessions), (Strings{"1: 0/23"}));
  EXPECT_TRUE(none.findings.flows.empty());

  // The flow in both lists fails and is not released.
  const auto both = decoded<PduSessionResourceModifyRequest>("modify_flow_in_both_lists");
  ASSERT_EQ(both.request.sessions.size(), 1U);
  EXPECT_EQ(strs(both.request.sessions[0].add_or_modify), (Strings{"1: 5 p10 80ms 1e-6 arp8"}));
  EXPECT_EQ(strs(both.request.sessions[0].release), (Strings{"3: 2/0"}));
  EXPECT_EQ(findings(both.findings.flows), (Strings{"1/2: 0/29"}));

  const auto bare = decoded<PduSessionResourceModifyRequest>("modify_without_parameters");
  ASSERT_EQ(bare.request.sessions.size(), 1U);
  EXPECT_TRUE(bare.request.sessions[0].add_or_modify.empty());
  ASSERT_EQ(bare.flows_without_qos.size(), 1U);
  EXPECT_EQ(bare.flows_without_qos[0], std::make_pair(PduSessionId{1}, Qfi{9}));

  const auto release = decoded<PduSessionResourceModifyRequest>("modify_release_only");
  ASSERT_EQ(release.request.sessions.size(), 1U);
  EXPECT_EQ(strs(release.request.sessions[0].release), (Strings{"3: 2/0"}));

  const auto tunnels = decoded<PduSessionResourceModifyRequest>("modify_two_tunnels");
  EXPECT_TRUE(tunnels.request.sessions.empty());
  EXPECT_EQ(findings(tunnels.findings.sessions), (Strings{"1: 3/1 140:0:0"}));
}

// A repetition does not hide what is wrong in the repeated item (10.3.1).
TEST(NgapDownlink, FaultsInRepeatedItems) {
  // The S-NSSAI belongs to the message.
  const Received slice = decode(vector_octets("downlink.txt", "setup_twice_bad_slice"));
  EXPECT_FALSE(slice.message);
  ASSERT_TRUE(slice.reply);
  const auto& error = std::get<ErrorIndication>(*slice.reply);
  EXPECT_EQ(str(error.cause), "3/1");
  EXPECT_EQ(strs(error.diagnostics->ies), (Strings{"65000:0:0"}));

  // The QoS parameters belong to the transfer, whose error comes before the repetition.
  const auto transfer = decoded<PduSessionResourceSetupRequest>("setup_twice_bad_transfer");
  ASSERT_EQ(transfer.request.sessions.size(), 1U);
  EXPECT_EQ(transfer.request.sessions[0].id, 5);
  EXPECT_EQ(findings(transfer.findings.sessions), (Strings{"4: 3/1 65000:0:0"}));
  const auto modify = decoded<PduSessionResourceModifyRequest>("modify_twice_bad");
  EXPECT_TRUE(modify.request.sessions.empty());
  EXPECT_EQ(findings(modify.findings.sessions), (Strings{"6: 3/1 65000:0:0"}));

  // An IE to notify of and refused flows leave the repetition as the reason.
  const auto others = decoded<PduSessionResourceSetupRequest>("setup_twice_other_faults");
  EXPECT_TRUE(others.request.sessions.empty());
  EXPECT_EQ(findings(others.findings.sessions), (Strings{"4: 0/28"}));
  EXPECT_TRUE(others.findings.flows.empty());
  EXPECT_EQ(strs(others.findings.ies), (Strings{"65000:2:0"}));

  const auto flow = decoded<PduSessionResourceSetupRequest>("setup_flow_twice_bad");
  EXPECT_TRUE(flow.request.sessions.empty());
  EXPECT_EQ(findings(flow.findings.sessions), (Strings{"1: 3/1 65000:0:0"}));
  EXPECT_EQ(
      findings(
          decoded<PduSessionResourceSetupRequest>("setup_flow_twice_later_5qi").findings.sessions),
      (Strings{"1: 3/1 136:0:0"}));
  const auto both = decoded<PduSessionResourceModifyRequest>("modify_flow_in_both_lists_bad");
  EXPECT_TRUE(both.request.sessions.empty());
  EXPECT_EQ(findings(both.findings.sessions), (Strings{"1: 3/1 65000:0:0"}));
}

TEST(NgapDownlink, IgnoredIesOfTransfersAreNamed) {
  // CommonNetworkInstance
  EXPECT_EQ(strs(decode(vector_octets("downlink.txt", "setup_without_effect")).ignored),
            (Strings{"166:1:0"}));
}

// --- Replies ----------------------------------------------------------------------------------

// 8.3.1.3: the failure names every session of the request.
TEST(NgapDownlink, RejectedContextSetupFailsEverySession) {
  for (const auto& fields : test::read_lines("criticality.txt")) {
    if (fields.at(0) != "InitialContextSetupRequest/later_reject") continue;
    const Received received = decode(test::parse_hex(fields.at(5)));
    ASSERT_TRUE(received.reply);
    const auto& reply = std::get<InitialContextSetupFailure>(*received.reply);
    EXPECT_EQ(findings(reply.findings.sessions), (Strings{"1: 3/1", "255: 3/1"}));
    return;
  }
  FAIL() << "no such vector";
}

// A report has room for 256 IEs (maxnoofErrors); one behind them still counts.
TEST(NgapDownlink, ManyUnknownIes) {
  constexpr uint16_t kIes = 300;
  const auto message = [](uint8_t last_criticality) {
    Bytes contents = {0x00, kIes >> 8, kIes & 0xFF};
    for (uint16_t i = 0; i < kIes; ++i) {
      const auto id = static_cast<uint16_t>(65000 + i);
      const uint8_t criticality = i + 1 == kIes ? last_criticality : 0x80;  // notify
      contents.insert(contents.end(), {static_cast<uint8_t>(id >> 8), static_cast<uint8_t>(id),
                                       criticality, 0x01, 0x00});
    }
    Bytes pdu = {0x00, 0x17, 0x40, static_cast<uint8_t>(0x80 | contents.size() >> 8),
                 static_cast<uint8_t>(contents.size())};  // OVERLOAD STOP
    pdu.insert(pdu.end(), contents.begin(), contents.end());
    return pdu;
  };
  for (const bool reject : {false, true}) {
    const Received received = decode(message(reject ? 0x00 : 0x80));
    EXPECT_EQ(received.message.has_value(), !reject);
    ASSERT_TRUE(received.reply);
    const auto& reply = std::get<ErrorIndication>(*received.reply);
    EXPECT_EQ(str(reply.cause), reject ? "3/1" : "3/2");
    EXPECT_EQ(reply.diagnostics->ies.size(), 256U);
    EXPECT_TRUE(encode(reply));
  }
}

// A session that decode() refused is in the failure too, with its own cause.
TEST(NgapDownlink, RejectedContextSetupKeepsRefusedSessions) {
  const Received received =
      decode(vector_octets("downlink.txt", "initial_context_setup_refused_session"));
  EXPECT_FALSE(received.message);
  ASSERT_TRUE(received.reply);
  const auto& reply = std::get<InitialContextSetupFailure>(*received.reply);
  EXPECT_EQ(str(reply.cause), "3/1");
  EXPECT_EQ(strs(reply.findings.ies), (Strings{"24:0:0"}));  // EmergencyFallbackIndicator
  EXPECT_EQ(findings(reply.findings.sessions), (Strings{"1: 0/34", "5: 3/1"}));
}

// 8.7.5.2: the ERROR INDICATION about a UE names it, also for a procedure that the gNB lacks.
TEST(NgapDownlink, UnsupportedProceduresNameTheUe) {
  int found = 0;
  for (const auto& fields : test::read_lines("criticality.txt")) {
    const bool handover = fields.at(0) == "procedure/HandoverRequest_own";
    if (!handover && fields.at(0) != "procedure/RerouteNASRequest_own") continue;
    ++found;
    const Received received = decode(test::parse_hex(fields.at(5)));
    ASSERT_TRUE(received.reply);
    const auto& reply = std::get<ErrorIndication>(*received.reply);
    EXPECT_EQ(reply.amf, 5U);
    EXPECT_EQ(reply.ran, handover ? std::nullopt : std::optional<RanUeId>(6));
  }
  EXPECT_EQ(found, 2);
}

// One transfer that is none fails the message, not only its session (10.2).
TEST(NgapDownlink, UndecodableTransfer) {
  for (const auto& [name, procedure] :
       {std::pair{"setup_undecodable_transfer", Procedure::PduSessionResourceSetup},
        std::pair{"modify_undecodable_transfer", Procedure::PduSessionResourceModify}}) {
    SCOPED_TRACE(name);
    const Received received = decode(vector_octets("downlink.txt", name));
    EXPECT_FALSE(received.message);
    ASSERT_TRUE(received.reply);
    const auto& reply = std::get<ErrorIndication>(*received.reply);
    EXPECT_EQ(str(reply.cause), "3/0");
    EXPECT_EQ(reply.diagnostics->procedure, procedure);
  }
  // read_transfer() does not rely on that check.
  std::array<uint8_t, 2> octets = {0xFF, 0xFF};
  OCTET_STRING_t damaged{};
  damaged.buf = octets.data();
  damaged.size = octets.size();
  TransferNotes notes;
  SessionSetup setup{};
  setup.id = 7;
  const auto refused_setup = read_transfer(damaged, setup, notes);
  ASSERT_TRUE(refused_setup);
  EXPECT_EQ(str(*refused_setup), "7: 3/0");
  SessionModify modify{};
  modify.id = 8;
  std::vector<Qfi> flows_without_qos;
  const auto refused_modify = read_transfer(damaged, modify, flows_without_qos, notes);
  ASSERT_TRUE(refused_modify);
  EXPECT_EQ(str(*refused_modify), "8: 3/0");
}

TEST(NgapDownlink, TransferSyntaxErrors) {  // 10.2
  const Bytes octets = vector_octets("downlink.txt", "UEContextModificationRequest");
  for (size_t size = 0; size < octets.size(); ++size) {
    const Received received = decode({octets.data(), size});
    EXPECT_FALSE(received.message);
    ASSERT_TRUE(received.reply);
    const auto& reply = std::get<ErrorIndication>(*received.reply);
    EXPECT_EQ(str(reply.cause), "3/0");
    EXPECT_EQ(reply.diagnostics.has_value(), received.header.has_value());
  }
  // The envelope is whole, its contents are not.
  const Bytes short_ie = {0x00, 0x29, 0x00, 0x04, 0x00, 0x00, 0x01, 0x00};
  const Received received = decode(short_ie);
  ASSERT_TRUE(received.header && received.reply);
  EXPECT_EQ(received.header->procedure, Procedure::UeContextRelease);
  const auto& reply = std::get<ErrorIndication>(*received.reply);
  EXPECT_EQ(str(reply.cause), "3/0");
  EXPECT_EQ(reply.diagnostics->procedure, Procedure::UeContextRelease);
}

TEST(NgapDownlink, DamagedErrorIndicationIsNotAnswered) {  // 10.5
  const Bytes damaged = {0x00, 0x09, 0x40, 0x04, 0x00, 0x00, 0x01, 0x00};
  const Received received = decode(damaged);
  EXPECT_FALSE(received.message || received.reply);
  EXPECT_TRUE(received.header);
}

TEST(NgapDownlink, UnknownTypeOfMessage) {  // 10.3.4.1A
  const Received received = decode(Bytes{0x80, 0x29, 0x00, 0x01, 0x00});
  EXPECT_FALSE(received.header || received.message);
  ASSERT_TRUE(received.reply);
  EXPECT_EQ(str(std::get<ErrorIndication>(*received.reply).cause), "3/0");
}

}  // namespace
}  // namespace gstack::ran::ngap
