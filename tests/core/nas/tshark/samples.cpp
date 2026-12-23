// Prints the messages that tshark_test.py gives to tshark: <name> <octets in hex>. Contents are
// those of a real network (core-network.md 1.3, 2.5, 2.6), so the dissector follows them to the
// end.

#include <cstdio>
#include <stdexcept>

#include "core/nas/codec.h"
#include "core/nas/qos.h"

namespace gstack::core::nas {
namespace {

using std::chrono::seconds;

const Plmn kHome = Plmn::from({"999", "70"}).value();
const Guti kGuti = {kHome, 1, {4, 2, 0xC0DE1234}};
const UeSecurityCapability kCapability = {{0xF0, 0x70, 0xF0, 0x70}, 4};
const SliceId kSlice = {{1, 0x010203}, {}};

template <class Message>
Bytes print(const char* name, const Message& message) {
  Bytes pdu;
  const Result<void> encoded = append(message, pdu);
  if (!encoded) {
    throw std::runtime_error(std::string(name) + ": " + encoded.error().message);
  }
  std::printf("%s ", name);
  for (const uint8_t octet : pdu) {
    std::printf("%02x", octet);
  }
  std::printf("\n");
  return pdu;
}

template <class List>
List list(std::initializer_list<typename List::value_type> values) {
  List out;
  for (const auto& value : values) {
    out.push_back(value);
  }
  return out;
}
PduSessionSet sessions(unsigned first, unsigned second) {
  PduSessionSet set;
  set.add(first);
  set.add(second);
  return set;
}
template <class Encode>
Bytes contents(const Encode& encode) {
  Bytes buffer(256);
  buffer.resize(encode(std::span<uint8_t>(buffer)).value());
  return buffer;
}
Bytes rules_of(std::span<const QosRule> rules) {
  return contents(
      [&](std::span<uint8_t> out) { return encode_qos_rules(rules, Direction::dl, out); });
}
Bytes flows_of(const QosFlowDescription& flow) {
  return contents([&](std::span<uint8_t> out) {
    return encode_qos_flow_descriptions({&flow, 1}, Direction::dl, out);
  });
}
Bytes pco_of(std::span<const PcoUnit> units, Direction direction) {
  return contents([&](std::span<uint8_t> out) { return encode_pco(units, direction, out); });
}

void registration() {
  const Bytes msin = {0x10, 0x32, 0x54, 0x76, 0x98};
  const SuciIdentity null_scheme = {kHome, *Text<4>::from("0"), 0, 0, msin};
  RegistrationRequest request;
  request.registration_type = {RegistrationKind::initial, true};
  request.mobile_identity = null_scheme;
  request.ue_security_capability = kCapability;
  print("registration_request_suci", request);
  Bytes profile_a(32 + 5 + 8);  // key, cipher text, MAC
  for (size_t i = 0; i < profile_a.size(); ++i) {
    profile_a[i] = static_cast<uint8_t>(i);
  }
  request.mobile_identity = SuciIdentity{kHome, *Text<4>::from("0678"), 1, 27, profile_a};
  print("registration_request_suci_a", request);

  const Bytes capability = {0x07};
  const Bytes s1_capability = {0xF0, 0xF0, 0xC0, 0x40, 0x19};
  RegistrationRequest whole = request;
  whole.registration_type = {RegistrationKind::mobility_updating, false};
  whole.ngksi = {3, false};
  whole.mobile_identity = kGuti;
  whole.mm_capability = capability;
  whole.requested_nssai = list<Nssai<8>>({kSlice, {{2}, {}}});
  whole.last_visited_tai = Tai{kHome, 7};
  whole.s1_ue_network_capability = s1_capability;
  whole.uplink_data_status = sessions(5, 9);
  whole.pdu_session_status = sessions(1, 5);
  whole.usage_setting = UsageSetting::data_centric;
  whole.requested_drx = DrxCycle::t128;
  whole.update_type = UpdateType{.radio_capability_update = true};
  const Bytes inner = print("registration_request_whole", whole);
  request.ngksi = {3, false};
  request.mobile_identity = kGuti;
  request.nas_message_container = inner;
  print("registration_request_container", request);

  RegistrationAccept accept;
  accept.guti = kGuti;
  accept.tai_list = list<TaiList>({{kHome, 7}, {kHome, 9}});
  accept.allowed_nssai = list<Nssai<8>>({kSlice, {{2}, {}}});
  accept.rejected_nssai =
      list<RejectedNssai>({{{3, 5}, SliceRejectCause::not_available_in_registration_area}});
  accept.network_feature_support = NetworkFeatureSupport{.ims_voice_3gpp = true};
  accept.pdu_session_status = sessions(1, 5);
  accept.reactivation_errors =
      list<ReactivationErrors>({{5, MmCause::insufficient_user_plane_resources}});
  accept.t3512 = GprsTimer3::at_most(seconds{54 * 60});
  accept.t3502 = GprsTimer::at_most(seconds{720});
  accept.negotiated_drx = DrxCycle::t64;
  print("registration_accept", accept);
  accept.tai_list = list<TaiList>({{kHome, 7}, {*Plmn::from({"310", "410"}), 9}});
  print("registration_accept_two_plmns", accept);
  print("registration_complete", RegistrationComplete{});
  print("registration_reject",
        RegistrationReject{.cause = MmCause::congestion, .t3346 = GprsTimer::at_most(seconds{60})});

  print("identity_request", IdentityRequest{});
  print("identity_response", IdentityResponse{null_scheme});
  const Imeisv imeisv = {*Text<16>::from("4901542032375186")};
  print("security_mode_command",
        SecurityModeCommand{.algorithms = {.ciphering = 2, .integrity = 1},
                            .ngksi = {4, false},
                            .replayed_ue_security_capability = kCapability,
                            .imeisv_request = ImeisvRequest::requested,
                            .additional_information =
                                AdditionalSecurityInformation{.retransmit_initial_message = true}});
  print("security_mode_complete",
        SecurityModeComplete{.imeisv = imeisv, .nas_message_container = inner});
  print("security_mode_reject", SecurityModeReject{MmCause::security_mode_rejected});
}

void mobility() {
  const Bytes abba(2);
  const Rand rand = {{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15}};
  const Autn autn = {{15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0}};
  print("authentication_request",
        AuthenticationRequest{.ngksi = {4, false}, .abba = abba, .rand = rand, .autn = autn});
  print("authentication_response", AuthenticationResponse{.res_star = Key128(std::span(rand.v))});
  print("authentication_failure",
        AuthenticationFailure{.cause = MmCause::synch_failure,
                              .auts = Auts{{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14}}});
  print("authentication_reject", AuthenticationReject{});

  print("ue_deregistration_request",
        UeDeregistrationRequest{.deregistration_type = {.switch_off = true},
                                .ngksi = {1, false},
                                .mobile_identity = kGuti});
  print("ue_deregistration_accept", UeDeregistrationAccept{});
  print("network_deregistration_request",
        NetworkDeregistrationRequest{.deregistration_type = {.re_registration_required = true},
                                     .cause = MmCause::implicitly_deregistered});
  print("network_deregistration_accept", NetworkDeregistrationAccept{});
  print("service_request", ServiceRequest{.ngksi = {1, false},
                                          .service_type = ServiceType::mobile_terminated,
                                          .s_tmsi = kGuti.s_tmsi,
                                          .uplink_data_status = sessions(5, 9),
                                          .pdu_session_status = sessions(1, 5)});
  print("service_accept",
        ServiceAccept{.pdu_session_status = sessions(1, 5), .reactivation_result = sessions(5, 9)});
  print("service_reject", ServiceReject{.cause = MmCause::ue_identity_not_derived});
  print("configuration_update_command",
        ConfigurationUpdateCommand{
            .indication = ConfigurationUpdateIndication{.acknowledgement_requested = true},
            .guti = kGuti});
  print("configuration_update_complete", ConfigurationUpdateComplete{});
  print("mm_status", MmStatus{MmCause::invalid_mandatory_information});
}

void sessions_of_ims() {
  const SmHeader header = {5, 1};
  const std::array<PcoUnit, 4> asked = {{{PcoId::dns_ipv4, {}},
                                         {PcoId::pcscf_ipv4, {}},
                                         {PcoId::pcscf_reselection_support, {}},
                                         {PcoId::ipv4_link_mtu, {}}}};
  const Bytes request_pco = pco_of(asked, Direction::ul);
  const Bytes request = print("establishment_request",
                              EstablishmentRequest{.header = header,
                                                   .session_type = PduSessionType::ipv4v6,
                                                   .ssc_mode = SscMode::mode1,
                                                   .max_packet_filters = MaxPacketFilters{1000},
                                                   .always_on = AlwaysOnRequest::requested,
                                                   .pco = Pco{request_pco}});
  print("ul_nas_transport", UlNasTransport{.payload = request,
                                           .pdu_session_id = 5,
                                           .request_type = RequestKind::initial,
                                           .snssai = kSlice,
                                           .dnn = Dnn::from("ims.mnc070.mcc999.gprs")});

  QosRule rule;
  rule.id = 1;
  rule.is_default = true;
  rule.filters.push_back({.id = 1, .match_all = true});
  rule.precedence = 255;
  rule.qfi = 5;
  const Bytes rules = rules_of({&rule, 1});
  const Bytes flows = flows_of({.qfi = 5, .five_qi = 5});
  const Bytes dns = {8, 8, 4, 4};
  const Bytes mtu = {0x05, 0x78};
  const Bytes pcscf = {10, 46, 0, 1};
  const std::array<PcoUnit, 3> given = {
      {{PcoId::dns_ipv4, dns}, {PcoId::ipv4_link_mtu, mtu}, {PcoId::pcscf_ipv4, pcscf}}};
  const Bytes accept_pco = pco_of(given, Direction::dl);
  const Bytes accept =
      print("establishment_accept",
            EstablishmentAccept{.header = header,
                                .authorized_qos_rules = rules,
                                .session_ambr = {.dl = 1'000'000'000, .ul = 50'000'000},
                                .cause = SmCause::ipv4_only_allowed,
                                .pdu_address = PduAddress{.ipv4 = {0x0A2E0002}},
                                .snssai = kSlice,
                                .always_on = AlwaysOnIndication::not_allowed,
                                .authorized_qos_flow_descriptions = flows,
                                .pco = Pco{accept_pco},
                                .dnn = Dnn::from("ims")});
  print("dl_nas_transport", DlNasTransport{.payload = accept, .pdu_session_id = 5});
  print("dl_nas_transport_not_forwarded",
        DlNasTransport{.payload = request,
                       .pdu_session_id = 5,
                       .cause = MmCause::payload_not_forwarded,
                       .back_off_timer = GprsTimer3::at_most(seconds{60})});
  print("establishment_reject",
        EstablishmentReject{.header = header,
                            .cause = SmCause::ssc_mode_not_supported,
                            .back_off_timer = GprsTimer3::at_most(seconds{30}),
                            .allowed_ssc_modes = AllowedSscModes{.mode1 = true}});
}

void voice_flow() {
  const SmHeader network = {5, 0};
  std::array<QosRule, 2> rules;
  for (size_t i = 0; i < rules.size(); ++i) {
    const auto port = static_cast<uint16_t>(50000 + i);
    rules[i].id = static_cast<uint8_t>(2 + i);
    rules[i].precedence = static_cast<uint8_t>(10 + i);
    rules[i].qfi = 2;
    rules[i].filters.push_back({.id = 1,
                                .direction = FilterDirection::uplink,
                                .remote_ipv4 = Ipv4Range{{0x0A2E0003}},
                                .protocol = 17,
                                .remote_port = PortRange{port, port}});
  }
  const Bytes create_rules = rules_of(rules);
  const Bytes create_flow = flows_of({.qfi = 2,
                                      .five_qi = 1,
                                      .gfbr_ul = 41'000,
                                      .gfbr_dl = 42'000,
                                      .mfbr_ul = 43'000,
                                      .mfbr_dl = 44'000});
  print("modification_command_create",
        ModificationCommand{.header = network,
                            .authorized_qos_rules = create_rules,
                            .authorized_qos_flow_descriptions = create_flow});
  QosRule removed;
  removed.id = 2;
  removed.operation = QosRuleOperation::remove;
  const Bytes remove_rules = rules_of({&removed, 1});
  const Bytes remove_flow = flows_of({.qfi = 2, .operation = QosFlowOperation::remove});
  print("modification_command_remove",
        ModificationCommand{.header = network,
                            .session_ambr = BitRates{.dl = 100'000'000, .ul = 2'000'000'000'000},
                            .authorized_qos_rules = remove_rules,
                            .authorized_qos_flow_descriptions = remove_flow});
  print("modification_complete", ModificationComplete{.header = network});
  print("modification_command_reject",
        ModificationCommandReject{.header = network,
                                  .cause = SmCause::syntactical_error_in_qos_operation});
  const SmHeader ue = {5, 3};
  print("modification_request",
        ModificationRequest{.header = ue, .cause = SmCause::semantic_error_in_packet_filter});
  print("modification_reject",
        ModificationReject{.header = ue, .cause = SmCause::service_option_not_supported});
  print("release_request", ReleaseRequest{.header = ue, .cause = SmCause::regular_deactivation});
  print("release_reject",
        ReleaseReject{.header = ue, .cause = SmCause::invalid_pdu_session_identity});
  print("release_command", ReleaseCommand{.header = ue,
                                          .cause = SmCause::reactivation_requested,
                                          .access_type = AccessType::access_3gpp});
  print("release_complete", ReleaseComplete{.header = ue});
  print("sm_status", SmStatus{.header = ue, .cause = SmCause::pti_mismatch});
}

}  // namespace
}  // namespace gstack::core::nas

int main() {
  try {
    gstack::core::nas::registration();
    gstack::core::nas::mobility();
    gstack::core::nas::sessions_of_ims();
    gstack::core::nas::voice_flow();
  } catch (const std::exception& error) {
    std::fprintf(stderr, "%s\n", error.what());
    return 1;
  }
  return 0;
}
