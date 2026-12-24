#include <gtest/gtest.h>

#include <map>
#include <set>
#include <string>
#include <variant>
#include <vector>

#include "tests/ran/ngap_codec/support.h"

// Messages of the gNB: the octets must be those of pycrate for the same contents, which are those
// of uplink_messages() in tests/vectors/ngap/gen_vectors.py.
namespace gstack::ran::ngap {
namespace {

constexpr UeIds kUe{(uint64_t{1} << 40) - 1, 0xFFFFFFFF};
constexpr Plmn kHome{1, 1, 2}, kOther{310, 410, 3};
constexpr Snssai kSlice{1, false, 0}, kSliceWithSd{2, true, 0x123456};
constexpr NgapCause kNoResources{NgapCause::Group::RadioNetwork, 22};
const Location kLocation{kHome, 0x123456789, {kOther, 0xABCDEF}};
const std::vector<IeDiagnostic> kReport = {{65000, Criticality::Notify, IeError::NotUnderstood}};
const Findings kFindings{kReport, {}, {}};
const Bytes kNas = {0x7e, 0x00, 0x41};
const std::vector<SupportedTa> kAreas = {
    {0xABCDEF, {{kHome, {kSlice, kSliceWithSd}}, {kOther, {kSlice}}}}};
const std::vector<LogicalConnection> kConnections = {{5, 6}, {7, {}}, {{}, 8}, {{}, {}}};
const FiveGSTmsi kTmsi{0x3A5, 0x2B, 0xDEADBEEF};

GtpTunnel ipv4_tunnel(uint32_t teid) { return {{{10, 1, 2, 3}, 4}, teid}; }
GtpTunnel ipv6_tunnel(uint32_t teid) {
  GtpTunnel tunnel{{{}, 16}, teid};
  for (uint8_t i = 0; i < 16; ++i) tunnel.peer.bytes[i] = static_cast<uint8_t>(0xA0 + i);
  return tunnel;
}

SessionResult failed_session(PduSessionId id, NgapCause cause) {
  SessionResult session{};
  session.id = id;
  session.cause = cause;
  return session;
}

// Sessions 1 and 2 are set up, 7 fails in RRC; 8 and flow 4 of session 1 are findings of decode().
std::vector<SessionResult> setup_results() {
  SessionResult data{};
  data.id = 1;
  data.ok = true;
  data.dl = ipv4_tunnel(0x80000001);
  data.security_reported = true;
  data.confidentiality_on = true;
  data.flows = {1, 2};
  data.failed = {{3, kNoResources}};
  SessionResult ims{};
  ims.id = 2;
  ims.ok = true;
  ims.dl = ipv6_tunnel(1);
  ims.flows = {5};
  return {data, failed_session(7, cause_of(RadioNetworkCause::SliceNotSupported)), ims};
}
std::vector<SessionResult> modify_results() {
  SessionResult call{};
  call.id = 1;
  call.ok = true;
  call.flows = {1, 2};
  call.failed = {{3, kNoResources}};
  SessionResult other{};
  other.id = 2;
  other.ok = true;
  return {call, failed_session(7, cause_of(RadioNetworkCause::SliceNotSupported)), other};
}
Findings session_findings() {
  return {kReport,
          {{8,
            cause_of(ProtocolCause::AbstractSyntaxErrorReject),
            {{134, Criticality::Reject, IeError::NotUnderstood}}}},
          {{1, 4, cause_of(RadioNetworkCause::NotSupported5qi)}}};
}

std::map<std::string, UplinkMessage> messages() {
  Bytes capability(20000);
  for (size_t i = 0; i < capability.size(); ++i) capability[i] = static_cast<uint8_t>(i % 251);
  const CriticalityDiagnostics report{Procedure::NgSetup,
                                      TriggeringMessage::Initiating,
                                      Criticality::Reject,
                                      {{82, Criticality::Notify, IeError::NotUnderstood},
                                       {102, Criticality::Reject, IeError::Missing}}};
  const SessionNotify changed{UeKey{UeIndex{1}, 1},
                              1,
                              {{1, false}, {2, true}},
                              {{3, cause_of(RadioNetworkCause::ReleaseDueToPreemption)}},
                              {}};
  const SessionNotify released{changed.ue, 2, {}, {}, kNoResources};
  return {
      {"ng_setup_request", NgSetupRequest{kHome, 0x2ABCDE, 22, "gStack gNB 1", kAreas, 128}},
      {"ng_setup_request_utf8_name",
       NgSetupRequest{kHome, 0x2ABCDE, 22, "gstack_\u011f", kAreas, 32}},
      {"ng_setup_request_without_name", NgSetupRequest{kOther, 0xFFFFFFFE, 32, "", kAreas, 256}},
      {"ran_configuration_update", RanConfigurationUpdate{"gStack gNB 1", kAreas, 64}},
      {"ran_configuration_update_name", RanConfigurationUpdate{"gstack_\u011f", {}, {}}},
      {"amf_configuration_update_acknowledge", AmfConfigurationUpdateAcknowledge{}},
      {"amf_configuration_update_acknowledge_report", AmfConfigurationUpdateAcknowledge{kFindings}},
      {"amf_configuration_update_failure",
       AmfConfigurationUpdateFailure{cause_of(ProtocolCause::AbstractSyntaxErrorReject),
                                     kFindings}},
      {"ng_reset_all", NgReset{{NgapCause::Group::Misc, 2}, {}, {}}},
      {"ng_reset_part", NgReset{{NgapCause::Group::Transport, 1}, kConnections, {}}},
      {"ng_reset_acknowledge", NgResetAcknowledge{}},
      {"ng_reset_acknowledge_part", NgResetAcknowledge{kConnections, kFindings}},
      {"error_indication_cause",
       ErrorIndication{{}, {}, cause_of(ProtocolCause::TransferSyntaxError), {}}},
      {"error_indication", ErrorIndication{kUe.amf, kUe.ran, kUnknownLocalUeNgapId, report}},
      {"initial_ue_message",
       InitialUeMessage{0, kNas, kLocation, EstablishmentCause::MoSignalling, {}, true}},
      {"initial_ue_message_tmsi",
       InitialUeMessage{kUe.ran, kNas, kLocation, EstablishmentCause::McsPriorityAccess, kTmsi,
                        false}},
      {"uplink_nas_transport", UplinkNasTransport{kUe, kNas, kLocation}},
      {"nas_non_delivery_indication",
       NasNonDeliveryIndication{kUe, kNas, cause_of(RadioNetworkCause::RadioConnectionWithUeLost)}},
      {"initial_context_setup_response", InitialContextSetupResponse{kUe, {}, {}}},
      {"initial_context_setup_response_sessions",
       InitialContextSetupResponse{kUe, setup_results(), session_findings()}},
      {"initial_context_setup_failure",
       InitialContextSetupFailure{
           kUe,
           cause_of(RadioNetworkCause::AlgorithmsNotSupported),
           {failed_session(7, cause_of(RadioNetworkCause::SliceNotSupported))},
           session_findings()}},
      {"ue_context_release_request",
       UeContextReleaseRequest{kUe, cause_of(RadioNetworkCause::UserInactivity), {1, 255}}},
      {"ue_context_release_request_idle",
       UeContextReleaseRequest{kUe, cause_of(RadioNetworkCause::UserInactivity), {}}},
      {"ue_context_release_complete",
       UeContextReleaseComplete{kUe, kLocation, {1, 255}, kFindings}},
      {"ue_context_modification_response", UeContextModificationResponse{kUe, kFindings}},
      {"ue_context_modification_failure",
       UeContextModificationFailure{
           kUe, cause_of(RadioNetworkCause::FailureInRadioInterfaceProcedure), kFindings}},
      {"pdu_session_resource_setup_response",
       PduSessionResourceSetupResponse{kUe, setup_results(), kLocation, session_findings()}},
      {"pdu_session_resource_release_response",
       PduSessionResourceReleaseResponse{kUe, {1, 9}, kLocation, kFindings}},
      {"pdu_session_resource_modify_response",
       PduSessionResourceModifyResponse{kUe, modify_results(), kLocation, session_findings()}},
      {"pdu_session_resource_notify",
       PduSessionResourceNotify{kUe, {released, changed}, kLocation}},
      {"ue_radio_capability_info_indication", UeRadioCapabilityInfoIndication{kUe, capability}},
      {"ue_radio_capability_check_response", UeRadioCapabilityCheckResponse{kUe, true, kFindings}},
      {"ue_radio_capability_check_response_no", UeRadioCapabilityCheckResponse{kUe, false, {}}},
  };
}

TEST(NgapUplink, OctetsAreThoseOfPycrate) {
  const auto built = messages();
  std::set<size_t> types;
  const auto lines = test::read_lines("uplink.txt");
  EXPECT_EQ(lines.size(), built.size());
  for (const auto& fields : lines) {
    const std::string& name = fields.at(0);
    ASSERT_TRUE(built.contains(name)) << name;
    types.insert(built.at(name).index());
    const auto octets = encode(built.at(name));
    ASSERT_TRUE(octets) << name << ": " << octets.error().message;
    EXPECT_EQ(octets.value(), test::parse_hex(fields.at(1))) << name;
  }
  EXPECT_EQ(types.size(), std::variant_size_v<UplinkMessage>);
}

Errc code(const UplinkMessage& message) {
  const auto octets = encode(message);
  EXPECT_FALSE(octets);
  return octets ? Errc::internal : octets.error().code;
}

// The largest value of every field that is wider here than in NGAP, and the first one behind it.
TEST(NgapUplink, ValuesThatDoNotFitAreRefused) {
  const auto setup = [](const Plmn& plmn, uint32_t gnb_id, uint8_t bits, uint32_t tac,
                        uint32_t sd) {
    const std::vector<SupportedTa> areas = {{tac, {{plmn, {{1, true, sd}}}}}};
    return NgSetupRequest{plmn, gnb_id, bits, "gNB", areas, 128};
  };
  constexpr uint32_t k24 = 0xFFFFFF;
  EXPECT_TRUE(encode(setup({999, 99, 2}, (1U << 22) - 1, 22, k24, k24)));
  EXPECT_TRUE(encode(setup({999, 999, 3}, 0xFFFFFFFF, 32, 0, 0)));
  EXPECT_EQ(code(setup(kHome, 1U << 22, 22, 0, 0)), Errc::invalid_argument);
  EXPECT_EQ(code(setup(kHome, 0, 33, 0, 0)), Errc::invalid_argument);
  EXPECT_EQ(code(setup(kHome, 0, 255, 0, 0)), Errc::invalid_argument);
  EXPECT_EQ(code(setup(kHome, 0, 22, k24 + 1, 0)), Errc::invalid_argument);
  EXPECT_EQ(code(setup(kHome, 0, 22, 0, k24 + 1)), Errc::invalid_argument);
  EXPECT_EQ(code(setup({1000, 1, 2}, 0, 22, 0, 0)), Errc::invalid_argument);
  EXPECT_EQ(code(setup({1, 100, 2}, 0, 22, 0, 0)), Errc::invalid_argument);
  EXPECT_EQ(code(setup({1, 1000, 3}, 0, 22, 0, 0)), Errc::invalid_argument);
  EXPECT_EQ(code(setup({1, 1, 1}, 0, 22, 0, 0)), Errc::invalid_argument);

  const auto initial = [](uint64_t cell, uint32_t tac, uint16_t set, uint8_t pointer) {
    const Location location{kHome, cell, {kHome, tac}};
    const FiveGSTmsi tmsi{set, pointer, 0xFFFFFFFF};
    return InitialUeMessage{0, kNas, location, EstablishmentCause::MoData, tmsi, true};
  };
  constexpr uint64_t kCells = uint64_t{1} << 36;
  EXPECT_TRUE(encode(initial(kCells - 1, k24, 0x3FF, 0x3F)));
  EXPECT_EQ(code(initial(kCells, 0, 0, 0)), Errc::invalid_argument);
  EXPECT_EQ(code(initial(0, k24 + 1, 0, 0)), Errc::invalid_argument);
  EXPECT_EQ(code(initial(0, 0, 0x400, 0)), Errc::invalid_argument);
  EXPECT_EQ(code(initial(0, 0, 0, 0x40)), Errc::invalid_argument);

  for (const uint8_t length : {uint8_t{0}, uint8_t{5}, uint8_t{17}}) {
    SessionResult session = setup_results().front();
    session.dl.peer.len = length;
    EXPECT_EQ(code(PduSessionResourceSetupResponse{kUe, {session}, {}, {}}),
              Errc::invalid_argument);
  }
}

// 8.7.5.2: "at least either" of the two
TEST(NgapUplink, ErrorIndicationNeedsAReason) {
  EXPECT_EQ(code(ErrorIndication{kUe.amf, kUe.ran, {}, {}}), Errc::invalid_argument);
  const CriticalityDiagnostics diagnostics{Procedure::NgSetup, {}, {}, {}};
  EXPECT_TRUE(encode(ErrorIndication{{}, {}, {}, diagnostics}));
}

TEST(NgapUplink, InvalidMessagesAreRefused) {
  const std::vector<SupportedTa> no_slice = {{1, {{kHome, {}}}}};
  EXPECT_EQ(code(NgSetupRequest{kHome, 1, 21, "gNB", kAreas, 128}), Errc::invalid_argument);
  EXPECT_EQ(code(NgSetupRequest{kHome, 1, 22, "gNB", kAreas, 100}), Errc::invalid_argument);
  EXPECT_EQ(code(NgSetupRequest{kHome, 1, 22, "gNB", {}, 128}), Errc::invalid_argument);
  EXPECT_EQ(code(NgSetupRequest{kHome, 1, 22, "gNB", no_slice, 128}), Errc::invalid_argument);
  EXPECT_EQ(code(NgSetupRequest{kHome, 1, 22, std::string(151, 'a'), kAreas, 128}),
            Errc::invalid_argument);
  EXPECT_EQ(code(NgSetupRequest{kHome, 1, 22, "\xff", kAreas, 128}), Errc::invalid_argument);
  EXPECT_EQ(code(UplinkNasTransport{{uint64_t{1} << 40, 0}, kNas, kLocation}),
            Errc::invalid_argument);
  EXPECT_EQ(code(NasNonDeliveryIndication{kUe, kNas, {NgapCause::Group::Nas, 5}}),
            Errc::invalid_argument);
  EXPECT_EQ(code(PduSessionResourceReleaseResponse{kUe, {}, {}, {}}), Errc::invalid_argument);
  // In the transfer of a session: a success without a flow, and a QFI of more than 6 bits.
  SessionResult session = setup_results().front();
  session.flows.clear();
  EXPECT_EQ(code(PduSessionResourceSetupResponse{kUe, {session}, {}, {}}), Errc::invalid_argument);
  session.flows = {64};
  EXPECT_EQ(code(InitialContextSetupResponse{kUe, {session}, {}}), Errc::invalid_argument);
  // More than the peer accepts in one message (ran-protocols.md 7.1)
  EXPECT_EQ(code(UeRadioCapabilityInfoIndication{kUe, Bytes(size_t{256} * 1024)}),
            Errc::no_resource);
}

// maxnoofErrors is 256 (TS 38.413 V17.15.0 9.3.1.3).
TEST(NgapUplink, DiagnosticsAreCutAtTheMaximum) {
  Findings findings;
  findings.ies.assign(300, kReport.front());
  const auto many = encode(UeContextModificationResponse{kUe, findings});
  findings.ies.resize(256);
  const auto most = encode(UeContextModificationResponse{kUe, findings});
  ASSERT_TRUE(many && most);
  EXPECT_EQ(many.value(), most.value());
}

}  // namespace
}  // namespace gstack::ran::ngap
