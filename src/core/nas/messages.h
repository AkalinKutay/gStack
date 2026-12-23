#pragma once

#include "core/nas/ie.h"
#include "core/nas/pco.h"

// The messages of core-network.md 2.1. The members follow the order of the tables in TS 24.501
// V17.18.1 clauses 8.2 and 8.3; the coding of each of them is in tables.cpp. All of them have an
// initializer: g++ 11 warns if designated initializers leave one out that has none.
namespace gstack::core::nas {

struct MessageInfo;

// Table 9.7.1. "ue" and "network" name the side that starts the de-registration.
enum class MmType : uint8_t {
  registration_request = 0x41,
  registration_accept = 0x42,
  registration_complete = 0x43,
  registration_reject = 0x44,
  ue_deregistration_request = 0x45,
  ue_deregistration_accept = 0x46,
  network_deregistration_request = 0x47,
  network_deregistration_accept = 0x48,
  service_request = 0x4C,
  service_reject = 0x4D,
  service_accept = 0x4E,
  configuration_update_command = 0x54,
  configuration_update_complete = 0x55,
  authentication_request = 0x56,
  authentication_response = 0x57,
  authentication_reject = 0x58,
  authentication_failure = 0x59,
  identity_request = 0x5B,
  identity_response = 0x5C,
  security_mode_command = 0x5D,
  security_mode_complete = 0x5E,
  security_mode_reject = 0x5F,
  mm_status = 0x64,
  ul_nas_transport = 0x67,
  dl_nas_transport = 0x68
};
// Table 9.7.2
enum class SmType : uint8_t {
  establishment_request = 0xC1,
  establishment_accept = 0xC2,
  establishment_reject = 0xC3,
  modification_request = 0xC9,
  modification_reject = 0xCA,
  modification_command = 0xCB,
  modification_complete = 0xCC,
  modification_command_reject = 0xCD,
  release_request = 0xD1,
  release_reject = 0xD2,
  release_command = 0xD3,
  release_complete = 0xD4,
  sm_status = 0xD6
};

// 8.2.1
struct AuthenticationRequest {
  static constexpr MmType kType = MmType::authentication_request;
  static const MessageInfo kInfo;
  KeySetId ngksi{};
  Octets abba{};
  std::optional<Rand> rand{};
  std::optional<Autn> autn{};
  std::optional<Octets> eap_message{};
};
// 8.2.2
struct AuthenticationResponse {
  static constexpr MmType kType = MmType::authentication_response;
  static const MessageInfo kInfo;
  std::optional<Key128> res_star{};
  std::optional<Octets> eap_message{};
};
// 8.2.4
struct AuthenticationFailure {
  static constexpr MmType kType = MmType::authentication_failure;
  static const MessageInfo kInfo;
  MmCause cause = MmCause::protocol_error;
  std::optional<Auts> auts{};
};
// 8.2.5
struct AuthenticationReject {
  static constexpr MmType kType = MmType::authentication_reject;
  static const MessageInfo kInfo;
  std::optional<Octets> eap_message{};
};
// 8.2.6
struct RegistrationRequest {
  static constexpr MmType kType = MmType::registration_request;
  static const MessageInfo kInfo;
  RegistrationType registration_type{};
  KeySetId ngksi{};
  MobileIdentity mobile_identity{};
  std::optional<KeySetId> non_current_ngksi{};
  std::optional<Octets> mm_capability{};
  std::optional<UeSecurityCapability> ue_security_capability{};
  std::optional<Nssai<8>> requested_nssai{};
  std::optional<Tai> last_visited_tai{};
  std::optional<Octets> s1_ue_network_capability{};
  std::optional<PduSessionSet> uplink_data_status{};
  std::optional<PduSessionSet> pdu_session_status{};
  std::optional<Nibble> mico_indication{};
  std::optional<Octets> ue_status{};
  std::optional<Guti> additional_guti{};
  std::optional<PduSessionSet> allowed_pdu_session_status{};
  std::optional<UsageSetting> usage_setting{};
  std::optional<DrxCycle> requested_drx{};
  std::optional<Octets> eps_nas_message_container{};
  std::optional<Octets> ladn_indication{};
  std::optional<PayloadType> payload_type{};
  std::optional<Octets> payload{};
  std::optional<Nibble> network_slicing_indication{};
  std::optional<UpdateType> update_type{};
  std::optional<Octets> mobile_station_classmark_2{};
  std::optional<Octets> supported_codecs{};
  std::optional<Octets> nas_message_container{};
  std::optional<Octets> eps_bearer_context_status{};
  std::optional<Octets> requested_extended_drx{};
  std::optional<GprsTimer3> t3324{};
  std::optional<Octets> ue_radio_capability_id{};
  std::optional<Octets> requested_mapped_nssai{};
  std::optional<Octets> additional_information_requested{};
  std::optional<Octets> requested_wus_assistance{};
  std::optional<Nibble> n5gc_indication{};
  std::optional<Octets> requested_nb_n1_drx{};
  std::optional<Octets> ue_request_type{};
  std::optional<Octets> paging_restriction{};
  std::optional<Octets> service_level_aa_container{};
  std::optional<Octets> nid{};
  std::optional<Octets> disaster_condition_plmn{};
  std::optional<Octets> requested_peips_assistance{};
  std::optional<GprsTimer3> requested_t3512{};
};
// 8.2.7
struct RegistrationAccept {
  static constexpr MmType kType = MmType::registration_accept;
  static const MessageInfo kInfo;
  RegistrationResult result{};
  std::optional<Guti> guti{};
  std::optional<Octets> equivalent_plmns{};
  std::optional<TaiList> tai_list{};
  std::optional<Nssai<8>> allowed_nssai{};
  std::optional<RejectedNssai> rejected_nssai{};
  std::optional<Nssai<16>> configured_nssai{};
  std::optional<NetworkFeatureSupport> network_feature_support{};
  std::optional<PduSessionSet> pdu_session_status{};
  std::optional<PduSessionSet> reactivation_result{};
  std::optional<ReactivationErrors> reactivation_errors{};
  std::optional<Octets> ladn_information{};
  std::optional<Nibble> mico_indication{};
  std::optional<Nibble> network_slicing_indication{};
  std::optional<Octets> service_area_list{};
  std::optional<GprsTimer3> t3512{};
  std::optional<GprsTimer> non_3gpp_deregistration_timer{};
  std::optional<GprsTimer> t3502{};
  std::optional<Octets> emergency_numbers{};
  std::optional<Octets> extended_emergency_numbers{};
  std::optional<Octets> sor_transparent_container{};
  std::optional<Octets> eap_message{};
  std::optional<Nibble> nssai_inclusion_mode{};
  std::optional<Octets> access_category_definitions{};
  std::optional<DrxCycle> negotiated_drx{};
  std::optional<Nibble> non_3gpp_nw_policies{};
  std::optional<Octets> eps_bearer_context_status{};
  std::optional<Octets> negotiated_extended_drx{};
  std::optional<GprsTimer3> t3447{};
  std::optional<GprsTimer> t3448{};
  std::optional<GprsTimer3> t3324{};
  std::optional<Octets> ue_radio_capability_id{};
  std::optional<Nibble> ue_radio_capability_id_deletion{};
  std::optional<Nssai<16>> pending_nssai{};
  std::optional<Octets> ciphering_key_data{};
  std::optional<Octets> cag_information_list{};
  std::optional<Octets> truncated_s_tmsi_configuration{};
  std::optional<Octets> negotiated_wus_assistance{};
  std::optional<Octets> negotiated_nb_n1_drx{};
  std::optional<Octets> extended_rejected_nssai{};
  std::optional<Octets> service_level_aa_container{};
  std::optional<Octets> negotiated_peips_assistance{};
  std::optional<Octets> additional_request_result{};
  std::optional<Octets> nssrg_information{};
  std::optional<Octets> disaster_roaming_wait_range{};
  std::optional<Octets> disaster_return_wait_range{};
  std::optional<Octets> disaster_plmns{};
  std::optional<TaiList> forbidden_tais_roaming{};
  std::optional<TaiList> forbidden_tais_regional{};
  std::optional<Octets> extended_cag_information_list{};
  std::optional<Octets> nsag_information{};
};
// 8.2.8
struct RegistrationComplete {
  static constexpr MmType kType = MmType::registration_complete;
  static const MessageInfo kInfo;
  std::optional<Octets> sor_transparent_container{};
};
// 8.2.9
struct RegistrationReject {
  static constexpr MmType kType = MmType::registration_reject;
  static const MessageInfo kInfo;
  MmCause cause = MmCause::protocol_error;
  std::optional<GprsTimer> t3346{};
  std::optional<GprsTimer> t3502{};
  std::optional<Octets> eap_message{};
  std::optional<RejectedNssai> rejected_nssai{};
  std::optional<Octets> cag_information_list{};
  std::optional<Octets> extended_rejected_nssai{};
  std::optional<Octets> disaster_return_wait_range{};
  std::optional<Octets> extended_cag_information_list{};
  std::optional<GprsTimer3> lower_bound_timer{};
  std::optional<TaiList> forbidden_tais_roaming{};
  std::optional<TaiList> forbidden_tais_regional{};
};
// 8.2.10
struct UlNasTransport {
  static constexpr MmType kType = MmType::ul_nas_transport;
  static const MessageInfo kInfo;
  PayloadType payload_type = PayloadType::n1_sm_information;
  Octets payload{};
  // As received; 0 and values above 15 have their own reaction (7.3.2 c).
  std::optional<uint8_t> pdu_session_id{};
  std::optional<uint8_t> old_pdu_session_id{};
  std::optional<RequestKind> request_type{};
  std::optional<SliceId> snssai{};
  std::optional<Dnn> dnn{};
  std::optional<Octets> additional_information{};
  std::optional<Nibble> ma_pdu_session_information{};
  std::optional<Nibble> release_assistance{};
};
// 8.2.11
struct DlNasTransport {
  static constexpr MmType kType = MmType::dl_nas_transport;
  static const MessageInfo kInfo;
  PayloadType payload_type = PayloadType::n1_sm_information;
  Octets payload{};
  std::optional<uint8_t> pdu_session_id{};
  std::optional<Octets> additional_information{};
  std::optional<MmCause> cause{};
  std::optional<GprsTimer3> back_off_timer{};
  std::optional<GprsTimer3> lower_bound_timer{};
};
// 8.2.12
struct UeDeregistrationRequest {
  static constexpr MmType kType = MmType::ue_deregistration_request;
  static const MessageInfo kInfo;
  DeregistrationType deregistration_type{};
  KeySetId ngksi{};
  MobileIdentity mobile_identity{};
};
// 8.2.13
struct UeDeregistrationAccept {
  static constexpr MmType kType = MmType::ue_deregistration_accept;
  static const MessageInfo kInfo;
};
// 8.2.14
struct NetworkDeregistrationRequest {
  static constexpr MmType kType = MmType::network_deregistration_request;
  static const MessageInfo kInfo;
  DeregistrationType deregistration_type{};
  std::optional<MmCause> cause{};
  std::optional<GprsTimer> t3346{};
  std::optional<RejectedNssai> rejected_nssai{};
  std::optional<Octets> cag_information_list{};
  std::optional<Octets> extended_rejected_nssai{};
  std::optional<Octets> disaster_return_wait_range{};
  std::optional<Octets> extended_cag_information_list{};
  std::optional<GprsTimer3> lower_bound_timer{};
  std::optional<TaiList> forbidden_tais_roaming{};
  std::optional<TaiList> forbidden_tais_regional{};
};
// 8.2.15
struct NetworkDeregistrationAccept {
  static constexpr MmType kType = MmType::network_deregistration_accept;
  static const MessageInfo kInfo;
};
// 8.2.16
struct ServiceRequest {
  static constexpr MmType kType = MmType::service_request;
  static const MessageInfo kInfo;
  KeySetId ngksi{};
  ServiceType service_type = ServiceType::signalling;
  STmsi s_tmsi{};
  std::optional<PduSessionSet> uplink_data_status{};
  std::optional<PduSessionSet> pdu_session_status{};
  std::optional<PduSessionSet> allowed_pdu_session_status{};
  std::optional<Octets> nas_message_container{};
  std::optional<Octets> ue_request_type{};
  std::optional<Octets> paging_restriction{};
};
// 8.2.17
struct ServiceAccept {
  static constexpr MmType kType = MmType::service_accept;
  static const MessageInfo kInfo;
  std::optional<PduSessionSet> pdu_session_status{};
  std::optional<PduSessionSet> reactivation_result{};
  std::optional<ReactivationErrors> reactivation_errors{};
  std::optional<Octets> eap_message{};
  std::optional<GprsTimer> t3448{};
  std::optional<Octets> additional_request_result{};
  std::optional<TaiList> forbidden_tais_roaming{};
  std::optional<TaiList> forbidden_tais_regional{};
};
// 8.2.18
struct ServiceReject {
  static constexpr MmType kType = MmType::service_reject;
  static const MessageInfo kInfo;
  MmCause cause = MmCause::protocol_error;
  std::optional<PduSessionSet> pdu_session_status{};
  std::optional<GprsTimer> t3346{};
  std::optional<Octets> eap_message{};
  std::optional<GprsTimer> t3448{};
  std::optional<Octets> cag_information_list{};
  std::optional<Octets> disaster_return_wait_range{};
  std::optional<Octets> extended_cag_information_list{};
  std::optional<GprsTimer3> lower_bound_timer{};
  std::optional<TaiList> forbidden_tais_roaming{};
  std::optional<TaiList> forbidden_tais_regional{};
};
// 8.2.19
struct ConfigurationUpdateCommand {
  static constexpr MmType kType = MmType::configuration_update_command;
  static const MessageInfo kInfo;
  std::optional<ConfigurationUpdateIndication> indication{};
  std::optional<Guti> guti{};
  std::optional<TaiList> tai_list{};
  std::optional<Nssai<8>> allowed_nssai{};
  std::optional<Octets> service_area_list{};
  std::optional<Octets> full_network_name{};
  std::optional<Octets> short_network_name{};
  std::optional<Octets> local_time_zone{};
  std::optional<Octets> universal_time{};
  std::optional<Octets> daylight_saving_time{};
  std::optional<Octets> ladn_information{};
  std::optional<Nibble> mico_indication{};
  std::optional<Nibble> network_slicing_indication{};
  std::optional<Nssai<16>> configured_nssai{};
  std::optional<RejectedNssai> rejected_nssai{};
  std::optional<Octets> access_category_definitions{};
  std::optional<Nibble> sms_indication{};
  std::optional<GprsTimer3> t3447{};
  std::optional<Octets> cag_information_list{};
  std::optional<Octets> ue_radio_capability_id{};
  std::optional<Nibble> ue_radio_capability_id_deletion{};
  std::optional<RegistrationResult> registration_result{};
  std::optional<Octets> truncated_s_tmsi_configuration{};
  std::optional<Nibble> additional_indication{};
  std::optional<Octets> extended_rejected_nssai{};
  std::optional<Octets> service_level_aa_container{};
  std::optional<Octets> nssrg_information{};
  std::optional<Octets> disaster_roaming_wait_range{};
  std::optional<Octets> disaster_return_wait_range{};
  std::optional<Octets> disaster_plmns{};
  std::optional<Octets> extended_cag_information_list{};
  std::optional<Octets> updated_peips_assistance{};
  std::optional<Octets> nsag_information{};
  std::optional<Nibble> priority_indicator{};
};
// 8.2.20
struct ConfigurationUpdateComplete {
  static constexpr MmType kType = MmType::configuration_update_complete;
  static const MessageInfo kInfo;
};
// 8.2.21
struct IdentityRequest {
  static constexpr MmType kType = MmType::identity_request;
  static const MessageInfo kInfo;
  IdentityType identity_type = IdentityType::suci;
};
// 8.2.22
struct IdentityResponse {
  static constexpr MmType kType = MmType::identity_response;
  static const MessageInfo kInfo;
  MobileIdentity mobile_identity{};
};
// 8.2.25
struct SecurityModeCommand {
  static constexpr MmType kType = MmType::security_mode_command;
  static const MessageInfo kInfo;
  SecurityAlgorithms algorithms{};
  KeySetId ngksi{};
  UeSecurityCapability replayed_ue_security_capability{};
  std::optional<ImeisvRequest> imeisv_request{};
  std::optional<Octets> eps_security_algorithms{};
  std::optional<AdditionalSecurityInformation> additional_information{};
  std::optional<Octets> eap_message{};
  std::optional<Octets> abba{};
  std::optional<Octets> replayed_s1_ue_security_capability{};
};
// 8.2.26
struct SecurityModeComplete {
  static constexpr MmType kType = MmType::security_mode_complete;
  static const MessageInfo kInfo;
  std::optional<Imeisv> imeisv{};
  std::optional<Octets> nas_message_container{};
  std::optional<MobileIdentity> non_imeisv_pei{};
};
// 8.2.27
struct SecurityModeReject {
  static constexpr MmType kType = MmType::security_mode_reject;
  static const MessageInfo kInfo;
  MmCause cause = MmCause::protocol_error;
};
// 8.2.29
struct MmStatus {
  static constexpr MmType kType = MmType::mm_status;
  static const MessageInfo kInfo;
  MmCause cause = MmCause::protocol_error;
};

struct SmHeader {
  uint8_t pdu_session_id = 0;  // 1 to 15
  uint8_t pti = 0;             // 1 to 254; 0: not assigned
  friend constexpr bool operator==(const SmHeader&, const SmHeader&) = default;
};
// 8.3.1
struct EstablishmentRequest {
  static constexpr SmType kType = SmType::establishment_request;
  static const MessageInfo kInfo;
  SmHeader header{};
  UpIntegrityRates integrity_rates{};
  std::optional<PduSessionType> session_type{};
  std::optional<SscMode> ssc_mode{};
  std::optional<Octets> sm_capability{};
  std::optional<MaxPacketFilters> max_packet_filters{};
  std::optional<AlwaysOnRequest> always_on{};
  std::optional<Octets> dn_request_container{};
  std::optional<Pco> pco{};
  std::optional<Octets> ip_header_compression{};
  std::optional<Octets> ds_tt_mac_address{};
  std::optional<Octets> ue_ds_tt_residence_time{};
  std::optional<Octets> port_management{};
  std::optional<Octets> ethernet_header_compression{};
  std::optional<PduAddress> suggested_interface_id{};
  std::optional<Octets> service_level_aa_container{};
  std::optional<Octets> requested_mbs_container{};
  std::optional<Octets> pdu_session_pair_id{};
  std::optional<Octets> rsn{};
};
// 8.3.2
struct EstablishmentAccept {
  static constexpr SmType kType = SmType::establishment_accept;
  static const MessageInfo kInfo;
  SmHeader header{};
  PduSessionType session_type = PduSessionType::ipv4;
  SscMode ssc_mode = SscMode::mode1;
  Octets authorized_qos_rules{};  // qos.h
  BitRates session_ambr{};
  std::optional<SmCause> cause{};
  std::optional<PduAddress> pdu_address{};
  std::optional<GprsTimer> rq_timer{};
  std::optional<SliceId> snssai{};
  std::optional<AlwaysOnIndication> always_on{};
  std::optional<Octets> mapped_eps_bearer_contexts{};
  std::optional<Octets> eap_message{};
  std::optional<Octets> authorized_qos_flow_descriptions{};  // qos.h
  std::optional<Pco> pco{};
  std::optional<Dnn> dnn{};
  std::optional<Octets> network_feature_support{};
  std::optional<Octets> serving_plmn_rate_control{};
  std::optional<Octets> atsss_container{};
  std::optional<Nibble> control_plane_only{};
  std::optional<Octets> ip_header_compression{};
  std::optional<Octets> ethernet_header_compression{};
  std::optional<Octets> service_level_aa_container{};
  std::optional<Octets> received_mbs_container{};
};
// 8.3.3
struct EstablishmentReject {
  static constexpr SmType kType = SmType::establishment_reject;
  static const MessageInfo kInfo;
  SmHeader header{};
  SmCause cause = SmCause::protocol_error;
  std::optional<GprsTimer3> back_off_timer{};
  std::optional<AllowedSscModes> allowed_ssc_modes{};
  std::optional<Octets> eap_message{};
  std::optional<Octets> congestion_reattempt{};
  std::optional<Pco> pco{};
  std::optional<ReattemptIndicator> reattempt{};
  std::optional<Octets> service_level_aa_container{};
};
// 8.3.7
struct ModificationRequest {
  static constexpr SmType kType = SmType::modification_request;
  static const MessageInfo kInfo;
  SmHeader header{};
  std::optional<Octets> sm_capability{};
  std::optional<SmCause> cause{};
  std::optional<MaxPacketFilters> max_packet_filters{};
  std::optional<AlwaysOnRequest> always_on{};
  std::optional<UpIntegrityRates> integrity_rates{};
  std::optional<Octets> requested_qos_rules{};              // qos.h
  std::optional<Octets> requested_qos_flow_descriptions{};  // qos.h
  std::optional<Octets> mapped_eps_bearer_contexts{};
  std::optional<Pco> pco{};
  std::optional<Octets> port_management{};
  std::optional<Octets> ip_header_compression{};
  std::optional<Octets> ethernet_header_compression{};
  std::optional<Octets> requested_mbs_container{};
  std::optional<Octets> service_level_aa_container{};
};
// 8.3.8
struct ModificationReject {
  static constexpr SmType kType = SmType::modification_reject;
  static const MessageInfo kInfo;
  SmHeader header{};
  SmCause cause = SmCause::protocol_error;
  std::optional<GprsTimer3> back_off_timer{};
  std::optional<Octets> congestion_reattempt{};
  std::optional<Pco> pco{};
  std::optional<ReattemptIndicator> reattempt{};
};
// 8.3.9
struct ModificationCommand {
  static constexpr SmType kType = SmType::modification_command;
  static const MessageInfo kInfo;
  SmHeader header{};
  std::optional<SmCause> cause{};
  std::optional<BitRates> session_ambr{};
  std::optional<GprsTimer> rq_timer{};
  std::optional<AlwaysOnIndication> always_on{};
  std::optional<Octets> authorized_qos_rules{};  // qos.h
  std::optional<Octets> mapped_eps_bearer_contexts{};
  std::optional<Octets> authorized_qos_flow_descriptions{};  // qos.h
  std::optional<Pco> pco{};
  std::optional<Octets> atsss_container{};
  std::optional<Octets> ip_header_compression{};
  std::optional<Octets> port_management{};
  std::optional<Octets> serving_plmn_rate_control{};
  std::optional<Octets> ethernet_header_compression{};
  std::optional<Octets> received_mbs_container{};
  std::optional<Octets> service_level_aa_container{};
};
// 8.3.10
struct ModificationComplete {
  static constexpr SmType kType = SmType::modification_complete;
  static const MessageInfo kInfo;
  SmHeader header{};
  std::optional<Pco> pco{};
  std::optional<Octets> port_management{};
};
// 8.3.11
struct ModificationCommandReject {
  static constexpr SmType kType = SmType::modification_command_reject;
  static const MessageInfo kInfo;
  SmHeader header{};
  SmCause cause = SmCause::protocol_error;
  std::optional<Pco> pco{};
};
// 8.3.12
struct ReleaseRequest {
  static constexpr SmType kType = SmType::release_request;
  static const MessageInfo kInfo;
  SmHeader header{};
  std::optional<SmCause> cause{};
  std::optional<Pco> pco{};
};
// 8.3.13
struct ReleaseReject {
  static constexpr SmType kType = SmType::release_reject;
  static const MessageInfo kInfo;
  SmHeader header{};
  SmCause cause = SmCause::protocol_error;
  std::optional<Pco> pco{};
};
// 8.3.14
struct ReleaseCommand {
  static constexpr SmType kType = SmType::release_command;
  static const MessageInfo kInfo;
  SmHeader header{};
  SmCause cause = SmCause::protocol_error;
  std::optional<GprsTimer3> back_off_timer{};
  std::optional<Octets> eap_message{};
  std::optional<Octets> congestion_reattempt{};
  std::optional<Pco> pco{};
  std::optional<AccessType> access_type{};
  std::optional<Octets> service_level_aa_container{};
};
// 8.3.15
struct ReleaseComplete {
  static constexpr SmType kType = SmType::release_complete;
  static const MessageInfo kInfo;
  SmHeader header{};
  std::optional<SmCause> cause{};
  std::optional<Pco> pco{};
};
// 8.3.16
struct SmStatus {
  static constexpr SmType kType = SmType::sm_status;
  static const MessageInfo kInfo;
  SmHeader header{};
  SmCause cause = SmCause::protocol_error;
};

using UplinkMm =
    std::variant<RegistrationRequest, RegistrationComplete, UeDeregistrationRequest,
                 NetworkDeregistrationAccept, ServiceRequest, ConfigurationUpdateComplete,
                 AuthenticationResponse, AuthenticationFailure, IdentityResponse,
                 SecurityModeComplete, SecurityModeReject, MmStatus, UlNasTransport>;
using DownlinkMm =
    std::variant<RegistrationAccept, RegistrationReject, UeDeregistrationAccept,
                 NetworkDeregistrationRequest, ServiceReject, ServiceAccept,
                 ConfigurationUpdateCommand, AuthenticationRequest, AuthenticationReject,
                 IdentityRequest, SecurityModeCommand, MmStatus, DlNasTransport>;
using UplinkSm = std::variant<EstablishmentRequest, ModificationRequest, ModificationComplete,
                              ModificationCommandReject, ReleaseRequest, ReleaseComplete, SmStatus>;
using DownlinkSm = std::variant<EstablishmentAccept, EstablishmentReject, ModificationReject,
                                ModificationCommand, ReleaseReject, ReleaseCommand, SmStatus>;

}  // namespace gstack::core::nas
