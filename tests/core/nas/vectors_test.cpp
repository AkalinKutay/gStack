// The same messages as in gen_vectors.py, built with our structures: the encoder has to give the
// octets of pycrate and the decoder has to find in them what the encoder needs to repeat them. The
// names of the members and the values are written here by hand, so an element in the wrong member
// shows up.

#include <gtest/gtest.h>

#include <map>
#include <set>

#include "core/nas/qos.h"
#include "tests/core/nas/support.h"

namespace gstack::core::nas::test {
namespace {

using std::chrono::seconds;

const Plmn kHome = *Plmn::from({"001", "01"});
const Plmn kOther = *Plmn::from({"310", "410"});
const Guti kGuti = {kHome, 0x80, {0x155, 0x2A, 0xC0DE1234}};
const UeSecurityCapability kCapability = {{0xE0, 0x60, 0xA0, 0x20}, 4};
const SmHeader kHeader = {5, 7};
const Octets kEap = filler(0x78, 9);

template <class T>
T array_of(uint8_t first) {
  T out{};
  const Octets octets = filler(first, out.size());
  std::copy(octets.begin(), octets.end(), out.data());
  return out;
}
PduSessionSet sessions(std::initializer_list<unsigned> ids) {
  PduSessionSet set;
  for (const unsigned id : ids) {
    set.add(id);
  }
  return set;
}
template <class List>
List list(std::initializer_list<typename List::value_type> values) {
  List out;
  for (const auto& value : values) {
    out.push_back(value);
  }
  return out;
}
SliceId slice(uint8_t sst, uint32_t sd = SNssai::kNoSd, std::optional<SNssai> mapped = {}) {
  return {{sst, sd}, mapped};
}
TaiList one_tai(const Plmn& plmn, uint32_t tac) { return list<TaiList>({{plmn, tac}}); }

template <class Variant, class Message>
constexpr bool kHas = false;
template <class... M, class Message>
constexpr bool kHas<std::variant<M...>, Message> = (std::is_same_v<M, Message> || ...);

class Checker {
 public:
  Checker() {
    for (const Vector& vector : read_vectors()) {
      vectors_.emplace(vector.name, vector.pdu);
    }
  }
  // Every vector was used, and every element of the messages was in one of them.
  void expect_complete() const {
    EXPECT_EQ(checked_.size(), vectors_.size());
    for (const auto& [ie, present] : elements_) {
      EXPECT_TRUE(present) << ie->name;
    }
  }

  template <class Message>
  void operator()(const std::string& name, const Message& expected) {
    SCOPED_TRACE(name);
    ASSERT_TRUE(vectors_.contains(name));
    EXPECT_TRUE(checked_.insert(name).second);
    const Bytes& pdu = vectors_.at(name);

    Bytes encoded;
    const Result<void> appended = append(expected, encoded);
    ASSERT_TRUE(appended) << appended.error().message;
    EXPECT_EQ(to_hex(encoded), to_hex(pdu));
    for (const IeRow& ie : Message::kInfo.ies) {
      if (ie.present != nullptr) {
        elements_[&ie] = elements_[&ie] || ie.present(&expected);
      }
    }

    if constexpr (kHas<UplinkMm, Message>) {
      expect_decoded<Message>(decode_uplink_mm(pdu), pdu);
    }
    if constexpr (kHas<DownlinkMm, Message>) {
      expect_decoded<Message>(decode_downlink_mm(pdu), pdu);
    }
    if constexpr (kHas<UplinkSm, Message>) {
      expect_decoded<Message>(decode_uplink_sm(pdu), pdu);
    }
    if constexpr (kHas<DownlinkSm, Message>) {
      expect_decoded<Message>(decode_downlink_sm(pdu), pdu);
    }
  }

 private:
  template <class Message, class Variant>
  void expect_decoded(const Decoded<Variant>& decoded, const Bytes& pdu) {
    ASSERT_TRUE(decoded) << static_cast<int>(decoded.error.code) << " " << decoded.error.ie;
    EXPECT_TRUE(decoded.ignored.empty());
    const Message* const message = std::get_if<Message>(&*decoded.message);
    ASSERT_NE(message, nullptr);
    Bytes again;
    ASSERT_TRUE(append(*message, again));
    EXPECT_EQ(to_hex(again), to_hex(pdu));
  }

  std::map<std::string, Bytes> vectors_;
  std::set<std::string> checked_;
  std::map<const IeRow*, bool> elements_;
};

RegistrationRequest suci_registration(bool follow_on, const Plmn& home, const char* routing,
                                      uint8_t scheme, uint8_t key_id, BytesView output) {
  RegistrationRequest m;
  m.registration_type = {RegistrationKind::initial, follow_on};
  m.mobile_identity = SuciIdentity{home, *Text<4>::from(routing), scheme, key_id, output};
  return m;
}

RegistrationRequest full_registration_request() {
  RegistrationRequest m;
  m.registration_type = {RegistrationKind::mobility_updating, false};
  m.ngksi = {2, true};
  m.mobile_identity = kGuti;
  m.non_current_ngksi = {4, false};
  m.mm_capability = filler(0x10, 3);
  m.ue_security_capability = kCapability;
  m.requested_nssai =
      list<Nssai<8>>({slice(1), slice(2, SNssai::kNoSd, SNssai{3}), slice(1, 0x010203),
                      slice(1, 0x010203, SNssai{4}), slice(1, 5, SNssai{6, 0x070809})});
  m.last_visited_tai = {kOther, 0x123456};
  m.s1_ue_network_capability = filler(0x17, 7);
  m.uplink_data_status = sessions({1, 9});
  m.pdu_session_status = sessions({1, 2, 15});
  m.mico_indication = Nibble{2};
  m.ue_status = filler(3, 1);
  m.additional_guti = {kOther, 1, {2, 3, 4}};
  m.allowed_pdu_session_status = sessions({7, 8});
  m.usage_setting = UsageSetting::data_centric;
  m.requested_drx = DrxCycle::t128;
  m.eps_nas_message_container = filler(0x70, 5);
  m.ladn_indication = Octets{};
  m.payload_type = PayloadType::ue_policy_container;
  m.payload = filler(0x7B, 6);
  m.network_slicing_indication = Nibble{2};
  m.update_type = {true, true, 1, 2};
  m.mobile_station_classmark_2 = filler(0x41, 3);
  m.supported_codecs = filler(0x42, 4);
  m.nas_message_container = filler(0x71, 7);
  m.eps_bearer_context_status = filler(0x60, 2);
  m.requested_extended_drx = filler(0x6E, 2);
  m.t3324 = GprsTimer3::at_most(seconds{10});
  m.ue_radio_capability_id = filler(0x67, 2);
  m.requested_mapped_nssai = filler(0x35, 4);
  m.additional_information_requested = filler(0x48, 1);
  m.requested_wus_assistance = filler(0x1A, 2);
  m.n5gc_indication = Nibble{1};
  m.requested_nb_n1_drx = filler(0x30, 1);
  m.ue_request_type = filler(0x29, 1);
  m.paging_restriction = filler(0x28, 3);
  m.service_level_aa_container = filler(0x72, 4);
  m.nid = filler(0x32, 6);
  m.disaster_condition_plmn = filler(0x16, 3);
  m.requested_peips_assistance = filler(0x2A, 2);
  m.requested_t3512 = GprsTimer3::at_most(seconds{3000});
  return m;
}

RegistrationAccept full_registration_accept() {
  RegistrationAccept m;
  m.result = {AccessType::both, true, true, false, true};
  m.guti = kGuti;
  m.equivalent_plmns = filler(0x4A, 3);
  m.tai_list = list<TaiList>({{kHome, 1}, {kHome, 0xABCDEF}});
  m.allowed_nssai = list<Nssai<8>>({slice(1), slice(1, 0x010203)});
  m.rejected_nssai =
      list<RejectedNssai>({{{9}, SliceRejectCause::not_available_in_plmn},
                           {{8, 7}, SliceRejectCause::not_available_in_registration_area}});
  m.configured_nssai = list<Nssai<16>>({slice(1, 0x010203)});
  m.network_feature_support = NetworkFeatureSupport{
      .ims_voice_3gpp = true,
      .emergency_services = 1,
      .emergency_fallback = 2,
      .interworking_without_n26 = true,
      .octet4 = 0x20,  // N3 data
      .octet5 = 0x02,  // ATS-IND
  };
  m.pdu_session_status = sessions({5});
  m.reactivation_result = sessions({6});
  m.reactivation_errors = list<ReactivationErrors>(
      {{5, MmCause::restricted_service_area}, {6, MmCause::insufficient_user_plane_resources}});
  m.ladn_information = filler(0x79, 9);
  m.mico_indication = Nibble{1};
  m.network_slicing_indication = Nibble{1};
  m.service_area_list = filler(0x27, 4);
  m.t3512 = GprsTimer3{0x21};
  m.non_3gpp_deregistration_timer = GprsTimer::at_most(seconds{120});
  m.t3502 = GprsTimer::at_most(seconds{720});
  m.emergency_numbers = filler(0x34, 3);
  m.extended_emergency_numbers = filler(0x7A, 4);
  m.sor_transparent_container = filler(0x73, 17);
  m.eap_message = kEap;
  m.nssai_inclusion_mode = Nibble{2};
  m.access_category_definitions = Octets{};
  m.negotiated_drx = DrxCycle::t256;
  m.non_3gpp_nw_policies = Nibble{1};
  m.eps_bearer_context_status = filler(0x60, 2);
  m.negotiated_extended_drx = filler(0x6E, 1);
  m.t3447 = GprsTimer3::at_most(seconds{90});
  m.t3448 = GprsTimer::at_most(seconds{8});
  m.t3324 = GprsTimer3::at_most(seconds{10});
  m.ue_radio_capability_id = filler(0x67, 2);
  m.ue_radio_capability_id_deletion = Nibble{1};
  m.pending_nssai = list<Nssai<16>>({slice(3)});
  m.ciphering_key_data = filler(0x74, 31);
  m.cag_information_list = Octets{};
  m.truncated_s_tmsi_configuration = filler(0x1B, 1);
  m.negotiated_wus_assistance = filler(0x1C, 2);
  m.negotiated_nb_n1_drx = filler(0x29, 1);
  m.extended_rejected_nssai = filler(0x68, 3);
  m.service_level_aa_container = filler(0x7B, 4);
  m.negotiated_peips_assistance = filler(0x33, 2);
  m.additional_request_result = filler(0x35, 1);
  m.nssrg_information = filler(0x70, 5);
  m.disaster_roaming_wait_range = filler(0x14, 2);
  m.disaster_return_wait_range = filler(0x2C, 2);
  m.disaster_plmns = Octets{};
  m.forbidden_tais_roaming = one_tai(kHome, 2);
  m.forbidden_tais_regional = one_tai(kOther, 3);
  m.extended_cag_information_list = filler(0x71, 1);
  m.nsag_information = filler(0x7C, 7);
  return m;
}

ConfigurationUpdateCommand full_configuration_update_command() {
  ConfigurationUpdateCommand m;
  m.indication = {true, true};
  m.guti = kGuti;
  m.tai_list = list<TaiList>({{kHome, 1}, {kHome, 0xABCDEF}});
  m.allowed_nssai = list<Nssai<8>>({slice(1)});
  m.service_area_list = filler(0x27, 4);
  m.full_network_name = filler(0x43, 5);
  m.short_network_name = filler(0x45, 4);
  m.local_time_zone = filler(0x46, 1);
  m.universal_time = filler(0x47, 7);
  m.daylight_saving_time = filler(0x49, 1);
  m.ladn_information = Octets{};
  m.mico_indication = Nibble{0};
  m.network_slicing_indication = Nibble{1};
  m.configured_nssai = list<Nssai<16>>({slice(2)});
  m.rejected_nssai =
      list<RejectedNssai>({{{3}, SliceRejectCause::not_available_in_registration_area}});
  m.access_category_definitions = Octets{};
  m.sms_indication = Nibble{1};
  m.t3447 = GprsTimer3::at_most(seconds{90});
  m.cag_information_list = Octets{};
  m.ue_radio_capability_id = filler(0x67, 2);
  m.ue_radio_capability_id_deletion = Nibble{1};
  m.registration_result = {AccessType::access_3gpp, false, false, true, false};
  m.truncated_s_tmsi_configuration = filler(0x1B, 1);
  m.additional_indication = Nibble{1};
  m.extended_rejected_nssai = filler(0x68, 3);
  m.service_level_aa_container = filler(0x72, 4);
  m.nssrg_information = filler(0x70, 5);
  m.disaster_roaming_wait_range = filler(0x14, 2);
  m.disaster_return_wait_range = filler(0x2C, 2);
  m.disaster_plmns = Octets{};
  m.extended_cag_information_list = filler(0x71, 1);
  m.updated_peips_assistance = filler(0x1F, 2);
  m.nsag_information = filler(0x73, 7);
  m.priority_indicator = Nibble{1};
  return m;
}

QosRule rule(uint8_t id, bool is_default, uint8_t precedence, Qfi qfi, const PacketFilter& filter) {
  QosRule out;
  out.id = id;
  out.is_default = is_default;
  out.filters.push_back(filter);
  out.precedence = precedence;
  out.qfi = qfi;
  return out;
}
PacketFilter voice_filter(uint16_t port) {
  PacketFilter filter;
  filter.id = 1;
  filter.direction = FilterDirection::uplink;
  filter.remote_ipv4 = Ipv4Range{{0x0A2E0003}};
  filter.protocol = 17;
  filter.remote_port = PortRange{port, port};
  return filter;
}
// Rules a UE may ask for: every operation, and components that the network side does not send
std::vector<QosRule> requested_rules() {
  std::vector<QosRule> rules(4);
  PacketFilter filter;
  for (uint8_t i = 0; i < 16; ++i) {
    filter.remote_ipv6.emplace(filter.remote_ipv6.value_or(Ipv6Range{{}, 64})).address[i] = i;
  }
  filter.local_port = PortRange{5060, 5060};
  filter.remote_port = PortRange{1000, 2000};
  filter.traffic_class = TrafficClass{0xB8, 0xFC};
  filter.flow_label = 0xABCDE;
  rules[0].filters.push_back(filter);
  rules[0].precedence = 20;
  rules[0].qfi = 0;
  rules[0].segregation = true;
  rules[1].id = 4;
  rules[1].operation = QosRuleOperation::delete_filters;
  rules[1].filters.resize(2);
  rules[1].filters[0].id = 1;
  rules[1].filters[1].id = 2;
  rules[2].id = 5;
  rules[2].operation = QosRuleOperation::remove;
  rules[3].id = 6;
  rules[3].operation = QosRuleOperation::modify_without_filters;
  rules[3].precedence = 30;
  return rules;
}

// Contents that need a buffer of their own
template <class Encode>
Bytes written(const Encode& encode) {
  Bytes buffer(256);
  const Result<size_t> size = encode(std::span<uint8_t>(buffer));
  EXPECT_TRUE(size) << size.error().message;
  buffer.resize(size.value());
  return buffer;
}
Bytes rules_of(std::span<const QosRule> rules, Direction direction) {
  return written([&](std::span<uint8_t> out) { return encode_qos_rules(rules, direction, out); });
}
Bytes flows_of(std::span<const QosFlowDescription> flows, Direction direction) {
  return written(
      [&](std::span<uint8_t> out) { return encode_qos_flow_descriptions(flows, direction, out); });
}
Bytes pco_of(std::initializer_list<PcoUnit> units, Direction direction) {
  return written([&](std::span<uint8_t> out) {
    return encode_pco(std::span(units.begin(), units.size()), direction, out);
  });
}

void check_registration(Checker& check) {
  const auto output = [](std::initializer_list<Octets> parts) {
    Bytes out;
    for (const Octets& part : parts) {
      out.insert(out.end(), part.begin(), part.end());
    }
    return out;
  };
  const Bytes even = from_hex("1032547698");
  RegistrationRequest null_scheme = suci_registration(true, kHome, "0", 0, 0, even);
  null_scheme.ue_security_capability = kCapability;
  check("registration_request_suci_null", null_scheme);
  const Bytes odd = from_hex("10325476f8");
  check("registration_request_suci_odd", suci_registration(false, kOther, "567", 0, 0, odd));
  const Bytes profile_a = output({filler(0x10, 32), filler(0x40, 5), filler(0x80, 8)});
  check("registration_request_suci_a", suci_registration(true, kHome, "1234", 1, 27, profile_a));
  const Bytes profile_b = output({filler(0x02, 33), filler(0x40, 5), filler(0x80, 8)});
  check("registration_request_suci_b", suci_registration(true, kHome, "12", 2, 254, profile_b));
  check("registration_request_full", full_registration_request());
  check("registration_accept_full", full_registration_accept());
  RegistrationAccept accept;
  accept.guti = kGuti;
  accept.tai_list = list<TaiList>({{kHome, 1}, {kOther, 2}});
  accept.allowed_nssai = list<Nssai<8>>({slice(1)});
  accept.network_feature_support = NetworkFeatureSupport{.ims_voice_3gpp = true};
  check("registration_accept", accept);
  check("registration_complete", RegistrationComplete{filler(0x73, 17)});
  RegistrationReject reject;
  reject.cause = MmCause::congestion;
  reject.t3346 = GprsTimer{0x21};
  reject.t3502 = GprsTimer{0xE0};
  reject.eap_message = kEap;
  reject.rejected_nssai =
      list<RejectedNssai>({{{1, 2}, SliceRejectCause::slice_authentication_failed}});
  reject.cag_information_list = filler(0x75, 1);
  reject.extended_rejected_nssai = filler(0x68, 3);
  reject.disaster_return_wait_range = filler(0x2C, 2);
  reject.extended_cag_information_list = filler(0x71, 1);
  reject.lower_bound_timer = GprsTimer3{0xA6};
  reject.forbidden_tais_roaming = one_tai(kHome, 2);
  reject.forbidden_tais_regional = one_tai(kHome, 3);
  check("registration_reject", reject);
}

void check_authentication(Checker& check) {
  const Bytes abba(2);
  check("authentication_request",
        AuthenticationRequest{.ngksi = {3, false},
                              .abba = abba,
                              .rand = Rand{array_of<std::array<uint8_t, 16>>(0x21)},
                              .autn = Autn{array_of<std::array<uint8_t, 16>>(0x20)},
                              .eap_message = kEap});
  check("authentication_response",
        AuthenticationResponse{.res_star = array_of<Key128>(0x2D), .eap_message = kEap});
  check("authentication_failure",
        AuthenticationFailure{.cause = MmCause::synch_failure,
                              .auts = Auts{array_of<std::array<uint8_t, 14>>(0x30)}});
  check("authentication_reject", AuthenticationReject{.eap_message = kEap});

  check("identity_request", IdentityRequest{IdentityType::imeisv});
  check("identity_response_none", IdentityResponse{NoIdentity{}});
  check("identity_response_imei", IdentityResponse{Imei{*Text<16>::from("490154203237518")}});
  const Imeisv imeisv = {*Text<16>::from("4901542032375186")};
  check("identity_response_imeisv", IdentityResponse{imeisv});
  check("identity_response_s_tmsi", IdentityResponse{STmsi{1023, 63, 1}});
  check("identity_response_mac", IdentityResponse{MacAddress{{2, 3, 4, 5, 6, 7}, true}});
  check("identity_response_eui64",
        IdentityResponse{Eui64{{0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6A, 0x6B}}});

  check("security_mode_command",
        SecurityModeCommand{.algorithms = {.ciphering = 2, .integrity = 1},
                            .ngksi = {0, false},
                            .replayed_ue_security_capability = kCapability,
                            .imeisv_request = ImeisvRequest::requested,
                            .eps_security_algorithms = filler(0x57, 1),
                            .additional_information =
                                AdditionalSecurityInformation{.horizontal_derivation = false,
                                                              .retransmit_initial_message = true},
                            .eap_message = kEap,
                            .abba = abba,
                            .replayed_s1_ue_security_capability = filler(0x19, 4)});
  check("security_mode_complete",
        SecurityModeComplete{.imeisv = imeisv,
                             .nas_message_container = filler(0x71, 6),
                             .non_imeisv_pei = MacAddress{{2, 3, 4, 5, 6, 7}, false}});
  check("security_mode_reject", SecurityModeReject{MmCause::ue_security_capabilities_mismatch});
  check("mm_status", MmStatus{MmCause::message_type_not_implemented});
}

void check_mobility(Checker& check) {
  check("ul_nas_transport", UlNasTransport{.payload_type = PayloadType::n1_sm_information,
                                           .payload = filler(0xC1, 5),
                                           .pdu_session_id = 5,
                                           .old_pdu_session_id = 4,
                                           .request_type = RequestKind::initial,
                                           .snssai = slice(1, 0x010203),
                                           .dnn = Dnn::from("internet.mnc001.mcc001.gprs"),
                                           .additional_information = filler(0x24, 2),
                                           .ma_pdu_session_information = Nibble{1},
                                           .release_assistance = Nibble{2}});
  check("dl_nas_transport", DlNasTransport{.payload_type = PayloadType::n1_sm_information,
                                           .payload = filler(0xC2, 5),
                                           .pdu_session_id = 5,
                                           .additional_information = filler(0x24, 2),
                                           .cause = MmCause::payload_not_forwarded,
                                           .back_off_timer = GprsTimer3{0x81},
                                           .lower_bound_timer = GprsTimer3{0xA2}});

  check("ue_deregistration_request",
        UeDeregistrationRequest{.deregistration_type = {.switch_off = true},
                                .ngksi = {1, false},
                                .mobile_identity = kGuti});
  check("ue_deregistration_accept", UeDeregistrationAccept{});
  check("network_deregistration_request",
        NetworkDeregistrationRequest{
            .deregistration_type = {.re_registration_required = true, .access = AccessType::both},
            .cause = MmCause::services_not_allowed,
            .t3346 = GprsTimer{0x43},
            .rejected_nssai = list<RejectedNssai>({{{1}, SliceRejectCause::not_available_in_plmn}}),
            .cag_information_list = filler(0x75, 1),
            .extended_rejected_nssai = filler(0x68, 3),
            .disaster_return_wait_range = filler(0x2C, 2),
            .extended_cag_information_list = filler(0x71, 1),
            .lower_bound_timer = GprsTimer3{0xA6},
            .forbidden_tais_roaming = one_tai(kHome, 2),
            .forbidden_tais_regional = one_tai(kHome, 3)});
  check("network_deregistration_accept", NetworkDeregistrationAccept{});

  check("service_request", ServiceRequest{.ngksi = {1, false},
                                          .service_type = ServiceType::data,
                                          .s_tmsi = kGuti.s_tmsi,
                                          .uplink_data_status = sessions({1}),
                                          .pdu_session_status = sessions({1, 5}),
                                          .allowed_pdu_session_status = sessions({5}),
                                          .nas_message_container = filler(0x71, 6),
                                          .ue_request_type = filler(0x29, 1),
                                          .paging_restriction = filler(0x28, 1)});
  check("service_accept", ServiceAccept{.pdu_session_status = sessions({1}),
                                        .reactivation_result = sessions({5}),
                                        .reactivation_errors = list<ReactivationErrors>(
                                            {{5, MmCause::ladn_not_available}}),
                                        .eap_message = kEap,
                                        .t3448 = GprsTimer{4},
                                        .additional_request_result = filler(0x34, 1),
                                        .forbidden_tais_roaming = one_tai(kHome, 2),
                                        .forbidden_tais_regional = one_tai(kHome, 3)});
  check("service_reject", ServiceReject{.cause = MmCause::ue_identity_not_derived,
                                        .pdu_session_status = sessions({1}),
                                        .t3346 = GprsTimer{0x21},
                                        .eap_message = kEap,
                                        .t3448 = GprsTimer{4},
                                        .cag_information_list = filler(0x75, 1),
                                        .disaster_return_wait_range = filler(0x2C, 2),
                                        .extended_cag_information_list = filler(0x71, 1),
                                        .lower_bound_timer = GprsTimer3{0xA6},
                                        .forbidden_tais_roaming = one_tai(kHome, 2),
                                        .forbidden_tais_regional = one_tai(kHome, 3)});
  check("configuration_update_command", full_configuration_update_command());
  check("configuration_update_complete", ConfigurationUpdateComplete{});
}

void check_establishment(Checker& check) {
  const Bytes ipcp = from_hex("01000010810600000000830600000000");
  const Bytes request_pco = pco_of({{PcoId{0x8021}, ipcp},
                                    {PcoId{0x000A}, {}},
                                    {PcoId::dns_ipv4, {}},
                                    {PcoId::ipv4_link_mtu, {}},
                                    {PcoId{0x0023}, {}},
                                    {PcoId{0x0024}, {}}},
                                   Direction::ul);
  check("establishment_request",
        EstablishmentRequest{
            .header = kHeader,
            .integrity_rates = {.ul = UpIntegrityRate::full, .dl = UpIntegrityRate::kbps_64},
            .session_type = PduSessionType::ipv4v6,
            .ssc_mode = SscMode::mode1,
            .sm_capability = filler(0x28, 2),
            .max_packet_filters = MaxPacketFilters{1024},
            .always_on = AlwaysOnRequest::requested,
            .dn_request_container = filler(0x39, 4),
            .pco = Pco{request_pco},
            .ip_header_compression = filler(0x66, 3),
            .ds_tt_mac_address = filler(0x6E, 6),
            .ue_ds_tt_residence_time = filler(0x6F, 8),
            .port_management = filler(0x74, 5),
            .ethernet_header_compression = filler(0x1F, 1),
            .suggested_interface_id =
                PduAddress{.type = PduSessionType::ipv6,
                           .interface_id = array_of<std::array<uint8_t, 8>>(0x29)},
            .service_level_aa_container = filler(0x72, 4),
            .requested_mbs_container = filler(0x70, 5),
            .pdu_session_pair_id = filler(0x34, 1),
            .rsn = filler(0x35, 1)});

  PacketFilter all;
  all.id = 1;
  all.match_all = true;
  const std::array<QosRule, 1> default_rule = {rule(1, true, 255, 1, all)};
  const Bytes rules = rules_of(default_rule, Direction::dl);
  const std::array<QosFlowDescription, 1> data_flow = {{{.qfi = 1, .five_qi = 9}}};
  const Bytes flows = flows_of(data_flow, Direction::dl);
  const Bytes dns = from_hex("08080808");
  const Bytes mtu = from_hex("05a0");
  const Bytes accept_pco =
      pco_of({{PcoId::dns_ipv4, dns}, {PcoId::ipv4_link_mtu, mtu}}, Direction::dl);
  check("establishment_accept",
        EstablishmentAccept{.header = kHeader,
                            .session_type = PduSessionType::ipv4,
                            .ssc_mode = SscMode::mode1,
                            .authorized_qos_rules = rules,
                            .session_ambr = {.dl = 1'000'000'000, .ul = 50'000'000},
                            .cause = SmCause::ipv4_only_allowed,
                            .pdu_address = PduAddress{.ipv4 = {0x0A2D0002}},
                            .rq_timer = GprsTimer{0x21},
                            .snssai = slice(1),
                            .always_on = AlwaysOnIndication::not_allowed,
                            .mapped_eps_bearer_contexts = filler(0x75, 4),
                            .eap_message = kEap,
                            .authorized_qos_flow_descriptions = flows,
                            .pco = Pco{accept_pco},
                            .dnn = Dnn::from("internet"),
                            .network_feature_support = filler(0x17, 1),
                            .serving_plmn_rate_control = filler(0x18, 2),
                            .atsss_container = Octets{},
                            .control_plane_only = Nibble{1},
                            .ip_header_compression = filler(0x66, 3),
                            .ethernet_header_compression = filler(0x1F, 1),
                            .service_level_aa_container = filler(0x72, 4),
                            .received_mbs_container = filler(0x71, 6)});
  const Bytes pcscf = from_hex("0a2e0001");
  const Bytes pcscf_pco = pco_of({{PcoId::pcscf_ipv4, pcscf}}, Direction::dl);
  check("establishment_reject",
        EstablishmentReject{.header = kHeader,
                            .cause = SmCause::missing_or_unknown_dnn,
                            .back_off_timer = GprsTimer3{0x81},
                            .allowed_ssc_modes = AllowedSscModes{.mode1 = true},
                            .eap_message = kEap,
                            .congestion_reattempt = filler(0x61, 1),
                            .pco = Pco{pcscf_pco},
                            .reattempt = ReattemptIndicator{.not_in_s1_mode = true},
                            .service_level_aa_container = filler(0x72, 4)});
}

void check_modification(Checker& check) {
  const Bytes request_rules = rules_of(requested_rules(), Direction::ul);
  const std::array<QosFlowDescription, 2> request_flows = {{
      {.qfi = 0, .five_qi = 1, .averaging_window_ms = 2000},
      {.qfi = 7, .operation = QosFlowOperation::remove},
  }};
  const Bytes request_flow_octets = flows_of(request_flows, Direction::ul);
  const Bytes pcscf_request = pco_of({{PcoId::pcscf_ipv4, {}}}, Direction::ul);
  check("modification_request",
        ModificationRequest{.header = kHeader,
                            .sm_capability = filler(0x28, 1),
                            .cause = SmCause::semantic_error_in_packet_filter,
                            .max_packet_filters = MaxPacketFilters{17},
                            .always_on = AlwaysOnRequest::not_requested,
                            .integrity_rates = UpIntegrityRates{.ul = UpIntegrityRate::none,
                                                                .dl = UpIntegrityRate::full},
                            .requested_qos_rules = request_rules,
                            .requested_qos_flow_descriptions = request_flow_octets,
                            .mapped_eps_bearer_contexts = filler(0x75, 4),
                            .pco = Pco{pcscf_request},
                            .port_management = filler(0x74, 1),
                            .ip_header_compression = filler(0x66, 3),
                            .ethernet_header_compression = filler(0x1F, 1),
                            .requested_mbs_container = filler(0x70, 5),
                            .service_level_aa_container = filler(0x72, 4)});
  const Bytes ims = pco_of({{PcoId::ims_signalling_flag, {}}}, Direction::dl);
  check("modification_reject",
        ModificationReject{.header = kHeader,
                           .cause = SmCause::request_rejected,
                           .back_off_timer = GprsTimer3{0xA2},
                           .congestion_reattempt = filler(0x61, 1),
                           .pco = Pco{ims},
                           .reattempt = ReattemptIndicator{.not_in_equivalent_plmn = true}});

  // The voice flow of core-network.md 2.6
  const std::array<QosRule, 2> voice_rules = {rule(2, false, 10, 2, voice_filter(50000)),
                                              rule(3, false, 11, 2, voice_filter(50001))};
  const Bytes voice_rule_octets = rules_of(voice_rules, Direction::dl);
  const std::array<QosFlowDescription, 1> voice_flow = {{{.qfi = 2,
                                                          .five_qi = 1,
                                                          .gfbr_ul = 42'000,
                                                          .gfbr_dl = 42'000,
                                                          .mfbr_ul = 45'000,
                                                          .mfbr_dl = 45'000}}};
  const Bytes voice_flow_octets = flows_of(voice_flow, Direction::dl);
  const Bytes pcscf = from_hex("0a2e0001");
  const Bytes pcscf_pco = pco_of({{PcoId::pcscf_ipv4, pcscf}}, Direction::dl);
  check("modification_command",
        ModificationCommand{.header = kHeader,
                            .cause = SmCause::reactivation_requested,
                            .session_ambr = BitRates{.dl = 512'000, .ul = 256'000},
                            .rq_timer = GprsTimer{0xE0},
                            .always_on = AlwaysOnIndication::required,
                            .authorized_qos_rules = voice_rule_octets,
                            .mapped_eps_bearer_contexts = filler(0x75, 4),
                            .authorized_qos_flow_descriptions = voice_flow_octets,
                            .pco = Pco{pcscf_pco},
                            .atsss_container = Octets{},
                            .ip_header_compression = filler(0x66, 3),
                            .port_management = filler(0x74, 1),
                            .serving_plmn_rate_control = filler(0x1E, 2),
                            .ethernet_header_compression = filler(0x1F, 1),
                            .received_mbs_container = filler(0x71, 6),
                            .service_level_aa_container = filler(0x72, 4)});
  const Bytes reselection = pco_of({{PcoId::pcscf_reselection_support, {}}}, Direction::ul);
  check("modification_complete",
        ModificationComplete{
            .header = kHeader, .pco = Pco{reselection}, .port_management = filler(0x74, 1)});
  check("modification_command_reject",
        ModificationCommandReject{.header = kHeader,
                                  .cause = SmCause::syntactical_error_in_qos_operation,
                                  .pco = Pco{reselection}});

  check("release_request",
        ReleaseRequest{
            .header = kHeader, .cause = SmCause::regular_deactivation, .pco = Pco{reselection}});
  check("release_reject", ReleaseReject{.header = kHeader,
                                        .cause = SmCause::invalid_pdu_session_identity,
                                        .pco = Pco{pcscf_pco}});
  check("release_command", ReleaseCommand{.header = kHeader,
                                          .cause = SmCause::reactivation_requested,
                                          .back_off_timer = GprsTimer3::at_most(seconds{18}),
                                          .eap_message = kEap,
                                          .congestion_reattempt = filler(0x61, 1),
                                          .pco = Pco{pcscf_pco},
                                          .access_type = AccessType::access_3gpp,
                                          .service_level_aa_container = filler(0x72, 4)});
  check("release_complete",
        ReleaseComplete{
            .header = kHeader, .cause = SmCause::regular_deactivation, .pco = Pco{reselection}});
  check("sm_status", SmStatus{.header = kHeader, .cause = SmCause::pti_mismatch});
}

TEST(PycrateVectors, MatchInBothDirections) {
  Checker check;
  check_registration(check);
  check_authentication(check);
  check_mobility(check);
  check_establishment(check);
  check_modification(check);
  check.expect_complete();
}

}  // namespace
}  // namespace gstack::core::nas::test
