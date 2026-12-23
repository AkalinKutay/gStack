#pragma once

#include <chrono>

#include "core/nas/wire.h"

// Information elements of the 5GMM and 5GSM messages. Clauses without a document number are those
// of TS 24.501 V17.18.1. Elements that gStack does not use stay octets, or a Nibble if they are
// half an octet.
//
// The decoder maps a value that the standard tells the receiver to interpret as another one to that
// other value. A reserved value makes the element syntactically incorrect (TS 24.007 11.4.2).
namespace gstack::core::nas {

// 9.11.3.2; any other value counts as protocol_error
enum class MmCause : uint8_t {
  illegal_ue = 3,
  pei_not_accepted = 5,
  illegal_me = 6,
  services_not_allowed = 7,
  ue_identity_not_derived = 9,
  implicitly_deregistered = 10,
  plmn_not_allowed = 11,
  tracking_area_not_allowed = 12,
  roaming_not_allowed_in_tracking_area = 13,
  no_suitable_cells_in_tracking_area = 15,
  mac_failure = 20,
  synch_failure = 21,
  congestion = 22,
  ue_security_capabilities_mismatch = 23,
  security_mode_rejected = 24,
  non_5g_authentication_unacceptable = 26,
  n1_mode_not_allowed = 27,
  restricted_service_area = 28,
  redirection_to_epc_required = 31,
  iab_node_not_authorized = 36,
  ladn_not_available = 43,
  no_network_slices_available = 62,
  maximum_pdu_sessions_reached = 65,
  insufficient_resources_for_slice_and_dnn = 67,
  insufficient_resources_for_slice = 69,
  ngksi_already_in_use = 71,
  non_3gpp_access_not_allowed = 72,
  serving_network_not_authorized = 73,
  temporarily_not_authorized_for_snpn = 74,
  permanently_not_authorized_for_snpn = 75,
  not_authorized_for_cag = 76,
  wireline_access_area_not_allowed = 77,
  plmn_not_allowed_at_ue_location = 78,
  uas_services_not_allowed = 79,
  disaster_roaming_not_allowed = 80,
  payload_not_forwarded = 90,
  dnn_not_supported_in_slice = 91,
  insufficient_user_plane_resources = 92,
  onboarding_services_terminated = 93,
  semantically_incorrect_message = 95,
  invalid_mandatory_information = 96,
  message_type_not_implemented = 97,
  message_type_not_compatible_with_state = 98,
  ie_not_implemented = 99,
  conditional_ie_error = 100,
  message_not_compatible_with_state = 101,
  protocol_error = 111
};

// 9.11.4.2; any other value counts as protocol_error in the network, as request_rejected in the UE
enum class SmCause : uint8_t {
  operator_determined_barring = 8,
  insufficient_resources = 26,
  missing_or_unknown_dnn = 27,
  unknown_pdu_session_type = 28,
  user_authentication_failed = 29,
  request_rejected = 31,
  service_option_not_supported = 32,
  service_option_not_subscribed = 33,
  pti_already_in_use = 35,
  regular_deactivation = 36,
  qos_not_accepted = 37,
  network_failure = 38,
  reactivation_requested = 39,
  semantic_error_in_tft = 41,
  syntactical_error_in_tft = 42,
  invalid_pdu_session_identity = 43,
  semantic_error_in_packet_filter = 44,
  syntactical_error_in_packet_filter = 45,
  out_of_ladn_service_area = 46,
  pti_mismatch = 47,
  ipv4_only_allowed = 50,
  ipv6_only_allowed = 51,
  pdu_session_does_not_exist = 54,
  ipv4v6_only_allowed = 57,
  unstructured_only_allowed = 58,
  unsupported_5qi = 59,
  ethernet_only_allowed = 61,
  insufficient_resources_for_slice_and_dnn = 67,
  ssc_mode_not_supported = 68,
  insufficient_resources_for_slice = 69,
  missing_or_unknown_dnn_in_slice = 70,
  invalid_pti = 81,
  up_integrity_rate_too_low = 82,
  semantic_error_in_qos_operation = 83,
  syntactical_error_in_qos_operation = 84,
  invalid_mapped_eps_bearer_identity = 85,
  uas_services_not_allowed = 86,
  semantically_incorrect_message = 95,
  invalid_mandatory_information = 96,
  message_type_not_implemented = 97,
  message_type_not_compatible_with_state = 98,
  ie_not_implemented = 99,
  conditional_ie_error = 100,
  message_not_compatible_with_state = 101,
  protocol_error = 111
};

struct Nibble {
  uint8_t value = 0;  // 0 to 15
  friend constexpr bool operator==(const Nibble&, const Nibble&) = default;
};

template <size_t N>
class Text {
  static_assert(N > 0 && N < 256);

 public:
  constexpr Text() noexcept = default;
  static constexpr std::optional<Text> from(std::string_view text) noexcept {
    Text out;
    for (const char c : text) {
      if (!out.try_push_back(c)) {
        return std::nullopt;
      }
    }
    return out;
  }
  [[nodiscard]] constexpr bool try_push_back(char c) noexcept {
    if (size_ == N) {
      return false;
    }
    data_[size_++] = c;
    return true;
  }
  constexpr std::string_view view() const noexcept { return {data_.data(), size_}; }
  friend constexpr bool operator==(const Text& a, const Text& b) noexcept {
    return a.view() == b.view();
  }

 private:
  std::array<char, N> data_{};
  uint8_t size_ = 0;
};

// 9.11.2.1B, TS 23.003 9.1
struct Dnn {
  // Labels separated by dots. The case is not significant; the decoder gives lower case.
  Text<99> name{};
  static std::optional<Dnn> from(std::string_view name) noexcept;  // empty: not a DNN
  friend bool operator==(const Dnn&, const Dnn&) = default;
};

// 9.11.2.8
struct SliceId {
  SNssai snssai{};
  std::optional<SNssai> mapped_hplmn{};
  friend constexpr bool operator==(const SliceId&, const SliceId&) = default;
};
// 9.11.3.37: up to 8 requested or allowed, 16 configured or pending ones; the rest is ignored
template <size_t N>
using Nssai = StaticVector<SliceId, N>;

// 9.11.3.46
enum class SliceRejectCause : uint8_t {
  not_available_in_plmn = 0,
  not_available_in_registration_area = 1,
  slice_authentication_failed = 2
};
struct RejectedSlice {
  SNssai snssai{};
  SliceRejectCause cause = SliceRejectCause::not_available_in_plmn;
  friend constexpr bool operator==(const RejectedSlice&, const RejectedSlice&) = default;
};
using RejectedNssai = StaticVector<RejectedSlice, 8>;

// Octet 2 of TS 24.008 V17.9.0 10.5.7.3; also the value of GPRS timer 2 (10.5.7.4)
struct GprsTimer {
  uint8_t octet = 0;
  // The largest coded value that is not longer
  static GprsTimer at_most(std::chrono::seconds) noexcept;
  std::optional<std::chrono::seconds> duration() const noexcept;  // empty: deactivated
  friend constexpr bool operator==(const GprsTimer&, const GprsTimer&) = default;
};
// TS 24.008 V17.9.0 10.5.7.4a
struct GprsTimer3 {
  uint8_t octet = 0;
  // The largest coded value that is not longer, at most 310 hours
  static GprsTimer3 at_most(std::chrono::seconds) noexcept;
  // Empty: deactivated. Unit 6 gives 320 hours; by note 1 of table 10.5.163a it is 1 hour for the
  // UE if the message was not integrity protected, and for the network in N1 mode.
  std::optional<std::chrono::seconds> duration() const noexcept;
  friend constexpr bool operator==(const GprsTimer3&, const GprsTimer3&) = default;
};

// 9.11.3.32
struct KeySetId {
  static constexpr uint8_t kNone = 7;  // no key is available, UE to network only
  uint8_t value = kNone;
  bool mapped = false;  // mapped security context
  friend constexpr bool operator==(const KeySetId&, const KeySetId&) = default;
};

// MCC and MNC as coded in 9.11.3.4, 9.11.3.8 and 9.11.3.9
struct Plmn {
  std::array<uint8_t, 3> bcd{};
  static std::optional<Plmn> from(const PlmnId&) noexcept;  // empty: not 3 and 2 or 3 digits
  std::optional<PlmnId> id() const;                         // empty: not decimal digits
  friend constexpr bool operator==(const Plmn&, const Plmn&) = default;
};

// 9.11.3.8
struct Tai {
  Plmn plmn{};
  uint32_t tac = 0;  // 24 bits
  bool deleted() const noexcept;
  friend constexpr bool operator==(const Tai&, const Tai&) = default;
};
// 9.11.3.9; the rest is ignored
using TaiList = StaticVector<Tai, 16>;

// 9.11.3.4
struct NoIdentity {
  friend constexpr bool operator==(const NoIdentity&, const NoIdentity&) = default;
};
struct SuciIdentity {  // SUPI format IMSI
  Plmn home{};
  Text<4> routing_indicator{};
  uint8_t scheme = 0;
  uint8_t key_id = 0;
  Octets output{};
  Suci copy() const;
  friend bool operator==(const SuciIdentity&, const SuciIdentity&) = default;
};
struct NaiIdentity {
  uint8_t supi_format = 1;  // 1: network specific identifier, 2: GCI, 3: GLI
  Octets nai{};
  friend bool operator==(const NaiIdentity&, const NaiIdentity&) = default;
};
struct STmsi {
  uint16_t amf_set_id = 0;  // 10 bits
  uint8_t amf_pointer = 0;  // 6 bits
  uint32_t tmsi = 0;
  friend constexpr bool operator==(const STmsi&, const STmsi&) = default;
};
struct Guti {
  Plmn plmn{};
  uint8_t amf_region_id = 0;
  STmsi s_tmsi{};
  friend constexpr bool operator==(const Guti&, const Guti&) = default;
};
struct Imei {
  Text<16> digits{};
  friend bool operator==(const Imei&, const Imei&) = default;
};
struct Imeisv {
  Text<16> digits{};
  friend bool operator==(const Imeisv&, const Imeisv&) = default;
};
struct MacAddress {
  std::array<uint8_t, 6> address{};
  bool usage_restricted = false;  // not usable as an equipment identifier
  friend constexpr bool operator==(const MacAddress&, const MacAddress&) = default;
};
struct Eui64 {
  std::array<uint8_t, 8> address{};
  friend constexpr bool operator==(const Eui64&, const Eui64&) = default;
};
using MobileIdentity = std::variant<NoIdentity, SuciIdentity, NaiIdentity, Guti, STmsi, Imei,
                                    Imeisv, MacAddress, Eui64>;
// 9.11.3.3
enum class IdentityType : uint8_t {
  suci = 1,
  guti = 2,
  imei = 3,
  s_tmsi = 4,
  imeisv = 5,
  mac_address = 6,
  eui64 = 7
};

// 9.11.2.1A, 9.11.3.6, 9.11.3.20
enum class AccessType : uint8_t { access_3gpp = 1, access_non_3gpp = 2, both = 3 };

// 9.11.3.7
enum class RegistrationKind : uint8_t {
  initial = 1,
  mobility_updating = 2,
  periodic_updating = 3,
  emergency = 4,
  snpn_onboarding = 5,
  disaster_roaming_mobility_updating = 6,
  disaster_roaming_initial = 7
};
struct RegistrationType {
  RegistrationKind kind = RegistrationKind::initial;
  bool follow_on_request = false;
  friend constexpr bool operator==(const RegistrationType&, const RegistrationType&) = default;
};
// 9.11.3.6
struct RegistrationResult {
  AccessType access = AccessType::access_3gpp;
  bool sms_allowed = false;
  bool slice_authentication_pending = false;
  bool emergency_registered = false;
  bool not_for_disaster_roaming = false;
  friend constexpr bool operator==(const RegistrationResult&, const RegistrationResult&) = default;
};
// 9.11.3.9A
struct UpdateType {
  bool sms_requested = false;
  bool radio_capability_update = false;  // NG-RAN-RCU
  uint8_t ciot_5gs = 0, ciot_eps = 0;    // preferred CIoT network behaviour, 0 to 2
  friend constexpr bool operator==(const UpdateType&, const UpdateType&) = default;
};
// 9.11.3.20
struct DeregistrationType {
  bool switch_off = false;                // UE to network
  bool re_registration_required = false;  // network to UE
  AccessType access = AccessType::access_3gpp;
  friend constexpr bool operator==(const DeregistrationType&, const DeregistrationType&) = default;
};
// 9.11.3.50
enum class ServiceType : uint8_t {
  signalling = 0,
  data = 1,
  mobile_terminated = 2,
  emergency = 3,
  emergency_fallback = 4,
  high_priority_access = 5,
  elevated_signalling = 6
};
// 9.11.3.55
enum class UsageSetting : uint8_t { voice_centric = 0, data_centric = 1 };
// 9.11.3.2A
enum class DrxCycle : uint8_t { not_specified = 0, t32 = 1, t64 = 2, t128 = 3, t256 = 4 };

// 9.11.3.13, 9.11.3.42, 9.11.3.44, 9.11.3.57
struct PduSessionSet {
  uint16_t bits = 0;  // bit i: PDU session identity i, 1 to 15
  constexpr bool contains(unsigned id) const noexcept { return id < 16 && (bits >> id & 1U) != 0; }
  constexpr void add(unsigned id) noexcept {
    GSTACK_ASSERT(id >= 1 && id <= 15);
    bits = static_cast<uint16_t>(bits | 1U << id);
  }
  friend constexpr bool operator==(const PduSessionSet&, const PduSessionSet&) = default;
};
// 9.11.3.43
struct ReactivationError {
  uint8_t pdu_session_id = 0;
  MmCause cause = MmCause::protocol_error;
  friend constexpr bool operator==(const ReactivationError&, const ReactivationError&) = default;
};
using ReactivationErrors = StaticVector<ReactivationError, 16>;

// 9.11.3.5
struct NetworkFeatureSupport {
  bool ims_voice_3gpp = false;      // IMS-VoPS-3GPP
  bool ims_voice_non_3gpp = false;  // IMS-VoPS-N3GPP
  uint8_t emergency_services = 0;   // EMC, 0 to 3
  uint8_t emergency_fallback = 0;   // EMF, 0 to 3
  bool interworking_without_n26 = false;
  bool mps_valid = false;          // MPSI
  uint8_t octet4 = 0, octet5 = 0;  // CIoT, location services, ATSSS; 0: nothing of it
  friend constexpr bool operator==(const NetworkFeatureSupport&,
                                   const NetworkFeatureSupport&) = default;
};
// 9.11.3.18
struct ConfigurationUpdateIndication {
  bool acknowledgement_requested = false;
  bool registration_requested = false;
  friend constexpr bool operator==(const ConfigurationUpdateIndication&,
                                   const ConfigurationUpdateIndication&) = default;
};

// 9.11.3.54. SECURITY MODE COMMAND replays the octets as they were received.
struct UeSecurityCapability {
  std::array<uint8_t, 8> octets{};
  uint8_t size = 2;  // 2, 4, 6 or 8
  // The most significant bit is algorithm 0, the least significant one algorithm 7.
  constexpr uint8_t nr_ciphering() const noexcept { return octets[0]; }
  constexpr uint8_t nr_integrity() const noexcept { return octets[1]; }
  constexpr uint8_t eutra_ciphering() const noexcept { return size >= 4 ? octets[2] : 0; }
  constexpr uint8_t eutra_integrity() const noexcept { return size >= 4 ? octets[3] : 0; }
  friend constexpr bool operator==(const UeSecurityCapability&,
                                   const UeSecurityCapability&) = default;
};
// 9.11.3.34; 0 to 7
struct SecurityAlgorithms {
  uint8_t ciphering = 0, integrity = 0;
  friend constexpr bool operator==(const SecurityAlgorithms&, const SecurityAlgorithms&) = default;
};
// 9.11.3.12
struct AdditionalSecurityInformation {
  bool horizontal_derivation = false;       // HDP
  bool retransmit_initial_message = false;  // RINMR
  friend constexpr bool operator==(const AdditionalSecurityInformation&,
                                   const AdditionalSecurityInformation&) = default;
};
// 9.11.3.28, TS 24.008 V17.9.0 10.5.5.10
enum class ImeisvRequest : uint8_t { not_requested = 0, requested = 1 };

// 9.11.3.40
enum class PayloadType : uint8_t {
  n1_sm_information = 1,
  sms = 2,
  lpp = 3,
  sor_transparent_container = 4,
  ue_policy_container = 5,
  ue_parameters_update = 6,
  location_services = 7,
  ciot_user_data = 8,
  service_level_aa = 9,
  event_notification = 10,
  multiple_payloads = 15
};
// 9.11.3.47
enum class RequestKind : uint8_t {
  initial = 1,
  existing = 2,
  initial_emergency = 3,
  existing_emergency = 4,
  modification = 5,
  ma_pdu = 6
};

// 9.11.4.16
enum class SscMode : uint8_t { mode1 = 1, mode2 = 2, mode3 = 3 };
// 9.11.4.5
struct AllowedSscModes {
  bool mode1 = false, mode2 = false, mode3 = false;
  friend constexpr bool operator==(const AllowedSscModes&, const AllowedSscModes&) = default;
};
// 9.11.4.7
enum class UpIntegrityRate : uint8_t { kbps_64 = 0, none = 1, full = 255 };
struct UpIntegrityRates {
  UpIntegrityRate ul = UpIntegrityRate::full, dl = UpIntegrityRate::full;
  friend constexpr bool operator==(const UpIntegrityRates&, const UpIntegrityRates&) = default;
};
// 9.11.4.10
struct PduAddress {
  PduSessionType type = PduSessionType::ipv4;  // ipv4, ipv6 or ipv4v6
  Ipv4 ipv4{};
  std::array<uint8_t, 8> interface_id{};  // of the IPv6 link local address
  std::optional<std::array<uint8_t, 16>> smf_link_local{};
  friend constexpr bool operator==(const PduAddress&, const PduAddress&) = default;
};
// 9.11.4.3
enum class AlwaysOnIndication : uint8_t { not_allowed = 0, required = 1 };
// 9.11.4.4
enum class AlwaysOnRequest : uint8_t { not_requested = 0, requested = 1 };
// 9.11.4.9
struct MaxPacketFilters {
  uint16_t count = 17;  // 17 to 1024
  friend constexpr bool operator==(const MaxPacketFilters&, const MaxPacketFilters&) = default;
};
// 9.11.4.17
struct ReattemptIndicator {
  bool not_in_s1_mode = false;          // RATC
  bool not_in_equivalent_plmn = false;  // EPLMNC
  friend constexpr bool operator==(const ReattemptIndicator&, const ReattemptIndicator&) = default;
};

}  // namespace gstack::core::nas
