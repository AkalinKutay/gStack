#include "core/nas/tables.h"

#include "core/nas/ie_codec.h"
#include "core/nas/messages.h"

namespace gstack::core::nas {
namespace {

using enum Format;
using enum Presence;
constexpr uint32_t n = IeRow::kNoLimit;

template <class T>
struct MemberOf;
template <class M, class T>
struct MemberOf<T M::*> {
  using Message = M;
  using Type = T;
};
template <class T>
struct ValueOf {
  using Type = T;
  static constexpr bool kOptional = false;
};
template <class T>
struct ValueOf<std::optional<T>> {
  using Type = T;
  static constexpr bool kOptional = true;
};

template <auto Member>
struct Field {
  using Message = typename MemberOf<decltype(Member)>::Message;
  using Value = ValueOf<typename MemberOf<decltype(Member)>::Type>;

  static bool present(const void* message) noexcept {
    if constexpr (Value::kOptional) {
      return (static_cast<const Message*>(message)->*Member).has_value();
    } else {
      return true;
    }
  }
  static bool decode(void* message, Octets value, Direction direction) noexcept {
    auto& field = static_cast<Message*>(message)->*Member;
    if constexpr (Value::kOptional) {
      if (detail::decode_ie(value, direction, field.emplace())) {
        return true;
      }
      field.reset();
      return false;
    } else {
      return detail::decode_ie(value, direction, field);
    }
  }
  static bool encode(const void* message, Writer& out, Direction direction) noexcept {
    const auto& field = static_cast<const Message*>(message)->*Member;
    if constexpr (Value::kOptional) {
      return detail::encode_ie(out, direction, *field);
    } else {
      return detail::encode_ie(out, direction, field);
    }
  }
};

template <auto Member>
constexpr IeRow ie(uint8_t iei, const char* name, Presence presence, Format format, uint32_t min,
                   uint32_t max) {
  using F = Field<Member>;
  // A half octet reaches the codec in a temporary.
  constexpr bool kView = std::is_same_v<typename F::Value::Type, Octets>;
  const bool valid = F::Value::kOptional == (presence != mandatory) &&
                     !(kView && (format == half_v || format == half_tv));
  return {iei, name, presence, format, min, valid ? max : 0, F::present, F::decode, F::encode};
}

constexpr IeRow spare() {
  return {0, "Spare half octet", mandatory, half_v, 1, 1, nullptr, nullptr, nullptr};
}
// For elements that only earlier versions of the message have, see the notes below the tables: they
// do not follow the rules for unknown elements.
constexpr IeRow earlier(uint8_t iei, const char* name, Format format, uint32_t min, uint32_t max) {
  return {iei, name, optional, format, min, max, nullptr, nullptr, nullptr};
}

constexpr uint32_t header_size(Format format) {
  switch (format) {
    case half_v:
    case v:
      return 0;
    case lv:
    case half_tv:
    case tv:
      return 1;
    case lv_e:
    case tlv:
      return 2;
    case tlv_e:
      return 3;
  }
  return 0;
}

// Mistakes that the decoder could not handle do not compile.
constexpr bool is_consistent(std::span<const IeRow> rows) {
  size_t halves = 0;
  bool imperative = true;
  for (size_t i = 0; i < rows.size(); ++i) {
    const IeRow& row = rows[i];
    const bool has_iei = row.format >= half_tv;
    const bool one_octet = row.format == half_v || row.format == half_tv;
    const bool fixed = one_octet || row.format == v || row.format == tv;
    if (row.min > row.max || row.min < header_size(row.format) || (fixed && row.min != row.max) ||
        (one_octet && row.min != 1) || has_iei != (row.iei != 0) ||
        (row.format == half_tv && (row.iei & 0x8F) != 0x80) ||
        (has_iei && row.format != half_tv && row.iei >= 0x80) ||
        (has_iei && (row.presence == mandatory))) {
      return false;
    }
    if (has_iei) {
      imperative = false;
    } else if (!imperative || row.presence != mandatory) {
      return false;
    }
    if (row.format == half_v) {
      ++halves;
    } else if (halves % 2 != 0) {
      return false;
    }
    for (size_t j = 0; j < i; ++j) {
      if (has_iei && rows[j].iei == row.iei) {
        return false;
      }
    }
  }
  return halves % 2 == 0;
}

// 8.2.10.2, 8.2.11.2: the PDU session ID is there for these payloads.
template <class Message>
bool has_session_id_if_needed(const void* message) noexcept {
  const auto& transport = *static_cast<const Message*>(message);
  const bool needed = transport.payload_type == PayloadType::n1_sm_information ||
                      transport.payload_type == PayloadType::ciot_user_data;
  return !needed || transport.pdu_session_id.has_value();
}

constexpr IeRow kAuthenticationRequest[] = {
    ie<&AuthenticationRequest::ngksi>(0, "ngKSI", mandatory, half_v, 1, 1),
    spare(),
    ie<&AuthenticationRequest::abba>(0, "ABBA", mandatory, lv, 3, n),
    ie<&AuthenticationRequest::rand>(0x21,
                                     "Authentication parameter RAND (5G authentication "
                                     "challenge)",
                                     optional, tv, 17, 17),
    ie<&AuthenticationRequest::autn>(0x20,
                                     "Authentication parameter AUTN (5G authentication "
                                     "challenge)",
                                     optional, tlv, 18, 18),
    ie<&AuthenticationRequest::eap_message>(0x78, "EAP message", optional, tlv_e, 7, 1503),
};
constexpr IeRow kAuthenticationResponse[] = {
    ie<&AuthenticationResponse::res_star>(0x2D, "Authentication response parameter", optional, tlv,
                                          18, 18),
    ie<&AuthenticationResponse::eap_message>(0x78, "EAP message", optional, tlv_e, 7, 1503),
};
constexpr IeRow kAuthenticationFailure[] = {
    ie<&AuthenticationFailure::cause>(0, "5GMM cause", mandatory, v, 1, 1),
    ie<&AuthenticationFailure::auts>(0x30, "Authentication failure parameter", optional, tlv, 16,
                                     16),
};
constexpr IeRow kAuthenticationReject[] = {
    ie<&AuthenticationReject::eap_message>(0x78, "EAP message", optional, tlv_e, 7, 1503),
};

constexpr IeRow kRegistrationRequest[] = {
    ie<&RegistrationRequest::registration_type>(0, "5GS registration type", mandatory, half_v, 1,
                                                1),
    ie<&RegistrationRequest::ngksi>(0, "ngKSI", mandatory, half_v, 1, 1),
    ie<&RegistrationRequest::mobile_identity>(0, "5GS mobile identity", mandatory, lv_e, 6, n),
    ie<&RegistrationRequest::non_current_ngksi>(0xC0, "Non-current native NAS key set identifier",
                                                optional, half_tv, 1, 1),
    ie<&RegistrationRequest::mm_capability>(0x10, "5GMM capability", optional, tlv, 3, 15),
    ie<&RegistrationRequest::ue_security_capability>(0x2E, "UE security capability", optional, tlv,
                                                     4, 10),
    ie<&RegistrationRequest::requested_nssai>(0x2F, "Requested NSSAI", optional, tlv, 4, 74),
    ie<&RegistrationRequest::last_visited_tai>(0x52, "Last visited registered TAI", optional, tv, 7,
                                               7),
    ie<&RegistrationRequest::s1_ue_network_capability>(0x17, "S1 UE network capability", optional,
                                                       tlv, 4, 15),
    ie<&RegistrationRequest::uplink_data_status>(0x40, "Uplink data status", optional, tlv, 4, 34),
    ie<&RegistrationRequest::pdu_session_status>(0x50, "PDU session status", optional, tlv, 4, 34),
    ie<&RegistrationRequest::mico_indication>(0xB0, "MICO indication", optional, half_tv, 1, 1),
    ie<&RegistrationRequest::ue_status>(0x2B, "UE status", optional, tlv, 3, 3),
    ie<&RegistrationRequest::additional_guti>(0x77, "Additional GUTI", optional, tlv_e, 14, 14),
    ie<&RegistrationRequest::allowed_pdu_session_status>(0x25, "Allowed PDU session status",
                                                         optional, tlv, 4, 34),
    ie<&RegistrationRequest::usage_setting>(0x18, "UE's usage setting", optional, tlv, 3, 3),
    ie<&RegistrationRequest::requested_drx>(0x51, "Requested DRX parameters", optional, tlv, 3, 3),
    ie<&RegistrationRequest::eps_nas_message_container>(0x70, "EPS NAS message container", optional,
                                                        tlv_e, 4, n),
    ie<&RegistrationRequest::ladn_indication>(0x74, "LADN indication", optional, tlv_e, 3, 811),
    ie<&RegistrationRequest::payload_type>(0x80, "Payload container type", optional, half_tv, 1, 1),
    ie<&RegistrationRequest::payload>(0x7B, "Payload container", optional, tlv_e, 4, 65538),
    ie<&RegistrationRequest::network_slicing_indication>(0x90, "Network slicing indication",
                                                         optional, half_tv, 1, 1),
    ie<&RegistrationRequest::update_type>(0x53, "5GS update type", optional, tlv, 3, 3),
    ie<&RegistrationRequest::mobile_station_classmark_2>(0x41, "Mobile station classmark 2",
                                                         optional, tlv, 5, 5),
    ie<&RegistrationRequest::supported_codecs>(0x42, "Supported codecs", optional, tlv, 5, n),
    ie<&RegistrationRequest::nas_message_container>(0x71, "NAS message container", optional, tlv_e,
                                                    4, n),
    ie<&RegistrationRequest::eps_bearer_context_status>(0x60, "EPS bearer context status", optional,
                                                        tlv, 4, 4),
    ie<&RegistrationRequest::requested_extended_drx>(0x6E, "Requested extended DRX parameters",
                                                     optional, tlv, 3, 4),
    ie<&RegistrationRequest::t3324>(0x6A, "T3324 value", optional, tlv, 3, 3),
    ie<&RegistrationRequest::ue_radio_capability_id>(0x67, "UE radio capability ID", optional, tlv,
                                                     3, n),
    ie<&RegistrationRequest::requested_mapped_nssai>(0x35, "Requested mapped NSSAI", optional, tlv,
                                                     3, 42),
    ie<&RegistrationRequest::additional_information_requested>(
        0x48, "Additional information requested", optional, tlv, 3, 3),
    ie<&RegistrationRequest::requested_wus_assistance>(0x1A, "Requested WUS assistance information",
                                                       optional, tlv, 3, n),
    ie<&RegistrationRequest::n5gc_indication>(0xA0, "N5GC indication", optional, half_tv, 1, 1),
    ie<&RegistrationRequest::requested_nb_n1_drx>(0x30, "Requested NB-N1 mode DRX parameters",
                                                  optional, tlv, 3, 3),
    ie<&RegistrationRequest::ue_request_type>(0x29, "UE request type", optional, tlv, 3, 3),
    ie<&RegistrationRequest::paging_restriction>(0x28, "Paging restriction", optional, tlv, 3, 35),
    ie<&RegistrationRequest::service_level_aa_container>(0x72, "Service-level-AA container",
                                                         optional, tlv_e, 4, 65538),
    ie<&RegistrationRequest::nid>(0x32, "NID", optional, tlv, 8, 8),
    ie<&RegistrationRequest::disaster_condition_plmn>(
        0x16, "MS determined PLMN with disaster condition", optional, tlv, 5, 5),
    ie<&RegistrationRequest::requested_peips_assistance>(
        0x2A, "Requested PEIPS assistance information", optional, tlv, 3, n),
    ie<&RegistrationRequest::requested_t3512>(0x3B, "Requested T3512 value", optional, tlv, 3, 3),
};

constexpr IeRow kRegistrationAccept[] = {
    ie<&RegistrationAccept::result>(0, "5GS registration result", mandatory, lv, 2, 2),
    ie<&RegistrationAccept::guti>(0x77, "5G-GUTI", optional, tlv_e, 14, 14),
    ie<&RegistrationAccept::equivalent_plmns>(0x4A, "Equivalent PLMNs", optional, tlv, 5, 47),
    ie<&RegistrationAccept::tai_list>(0x54, "TAI list", optional, tlv, 9, 114),
    ie<&RegistrationAccept::allowed_nssai>(0x15, "Allowed NSSAI", optional, tlv, 4, 74),
    ie<&RegistrationAccept::rejected_nssai>(0x11, "Rejected NSSAI", optional, tlv, 4, 42),
    ie<&RegistrationAccept::configured_nssai>(0x31, "Configured NSSAI", optional, tlv, 4, 146),
    ie<&RegistrationAccept::network_feature_support>(0x21, "5GS network feature support", optional,
                                                     tlv, 3, 5),
    ie<&RegistrationAccept::pdu_session_status>(0x50, "PDU session status", optional, tlv, 4, 34),
    ie<&RegistrationAccept::reactivation_result>(0x26, "PDU session reactivation result", optional,
                                                 tlv, 4, 34),
    ie<&RegistrationAccept::reactivation_errors>(
        0x72, "PDU session reactivation result error cause", optional, tlv_e, 5, 515),
    ie<&RegistrationAccept::ladn_information>(0x79, "LADN information", optional, tlv_e, 12, 1715),
    ie<&RegistrationAccept::mico_indication>(0xB0, "MICO indication", optional, half_tv, 1, 1),
    ie<&RegistrationAccept::network_slicing_indication>(0x90, "Network slicing indication",
                                                        optional, half_tv, 1, 1),
    ie<&RegistrationAccept::service_area_list>(0x27, "Service area list", optional, tlv, 6, 114),
    ie<&RegistrationAccept::t3512>(0x5E, "T3512 value", optional, tlv, 3, 3),
    ie<&RegistrationAccept::non_3gpp_deregistration_timer>(
        0x5D, "Non-3GPP de-registration timer value", optional, tlv, 3, 3),
    ie<&RegistrationAccept::t3502>(0x16, "T3502 value", optional, tlv, 3, 3),
    ie<&RegistrationAccept::emergency_numbers>(0x34, "Emergency number list", optional, tlv, 5, 50),
    ie<&RegistrationAccept::extended_emergency_numbers>(0x7A, "Extended emergency number list",
                                                        optional, tlv_e, 7, 65538),
    ie<&RegistrationAccept::sor_transparent_container>(0x73, "SOR transparent container", optional,
                                                       tlv_e, 20, n),
    ie<&RegistrationAccept::eap_message>(0x78, "EAP message", optional, tlv_e, 7, 1503),
    ie<&RegistrationAccept::nssai_inclusion_mode>(0xA0, "NSSAI inclusion mode", optional, half_tv,
                                                  1, 1),
    ie<&RegistrationAccept::access_category_definitions>(
        0x76, "Operator-defined access category definitions", optional, tlv_e, 3, 8323),
    ie<&RegistrationAccept::negotiated_drx>(0x51, "Negotiated DRX parameters", optional, tlv, 3, 3),
    ie<&RegistrationAccept::non_3gpp_nw_policies>(0xD0, "Non-3GPP NW policies", optional, half_tv,
                                                  1, 1),
    ie<&RegistrationAccept::eps_bearer_context_status>(0x60, "EPS bearer context status", optional,
                                                       tlv, 4, 4),
    ie<&RegistrationAccept::negotiated_extended_drx>(0x6E, "Negotiated extended DRX parameters",
                                                     optional, tlv, 3, 4),
    ie<&RegistrationAccept::t3447>(0x6C, "T3447 value", optional, tlv, 3, 3),
    ie<&RegistrationAccept::t3448>(0x6B, "T3448 value", optional, tlv, 3, 3),
    ie<&RegistrationAccept::t3324>(0x6A, "T3324 value", optional, tlv, 3, 3),
    ie<&RegistrationAccept::ue_radio_capability_id>(0x67, "UE radio capability ID", optional, tlv,
                                                    3, n),
    ie<&RegistrationAccept::ue_radio_capability_id_deletion>(
        0xE0, "UE radio capability ID deletion indication", optional, half_tv, 1, 1),
    ie<&RegistrationAccept::pending_nssai>(0x39, "Pending NSSAI", optional, tlv, 4, 146),
    ie<&RegistrationAccept::ciphering_key_data>(0x74, "Ciphering key data", optional, tlv_e, 34, n),
    ie<&RegistrationAccept::cag_information_list>(0x75, "CAG information list", optional, tlv_e, 3,
                                                  n),
    ie<&RegistrationAccept::truncated_s_tmsi_configuration>(
        0x1B, "Truncated 5G-S-TMSI configuration", optional, tlv, 3, 3),
    ie<&RegistrationAccept::negotiated_wus_assistance>(
        0x1C, "Negotiated WUS assistance information", optional, tlv, 3, n),
    ie<&RegistrationAccept::negotiated_nb_n1_drx>(0x29, "Negotiated NB-N1 mode DRX parameters",
                                                  optional, tlv, 3, 3),
    ie<&RegistrationAccept::extended_rejected_nssai>(0x68, "Extended rejected NSSAI", optional, tlv,
                                                     5, 90),
    ie<&RegistrationAccept::service_level_aa_container>(0x7B, "Service-level-AA container",
                                                        optional, tlv_e, 4, 65538),
    ie<&RegistrationAccept::negotiated_peips_assistance>(
        0x33, "Negotiated PEIPS assistance information", optional, tlv, 3, n),
    ie<&RegistrationAccept::additional_request_result>(0x35, "5GS additional request result",
                                                       optional, tlv, 3, 3),
    ie<&RegistrationAccept::nssrg_information>(0x70, "NSSRG information", optional, tlv_e, 7, 4099),
    ie<&RegistrationAccept::disaster_roaming_wait_range>(0x14, "Disaster roaming wait range",
                                                         optional, tlv, 4, 4),
    ie<&RegistrationAccept::disaster_return_wait_range>(0x2C, "Disaster return wait range",
                                                        optional, tlv, 4, 4),
    ie<&RegistrationAccept::disaster_plmns>(0x13, "List of PLMNs to be used in disaster condition",
                                            optional, tlv, 2, n),
    ie<&RegistrationAccept::forbidden_tais_roaming>(
        0x1D, "Forbidden TAI(s) for the list of \"5GS forbidden tracking areas for roaming\"",
        optional, tlv, 9, 114),
    ie<&RegistrationAccept::forbidden_tais_regional>(
        0x1E,
        "Forbidden TAI(s) for the list of \"5GS forbidden tracking areas for regional provision of "
        "service\"",
        optional, tlv, 9, 114),
    ie<&RegistrationAccept::extended_cag_information_list>(0x71, "Extended CAG information list",
                                                           optional, tlv_e, 3, n),
    ie<&RegistrationAccept::nsag_information>(0x7C, "NSAG information", optional, tlv_e, 9, 3143),
};
constexpr IeRow kRegistrationComplete[] = {
    ie<&RegistrationComplete::sor_transparent_container>(0x73, "SOR transparent container",
                                                         optional, tlv_e, 20, 20),
};
constexpr IeRow kRegistrationReject[] = {
    ie<&RegistrationReject::cause>(0, "5GMM cause", mandatory, v, 1, 1),
    ie<&RegistrationReject::t3346>(0x5F, "T3346 value", optional, tlv, 3, 3),
    ie<&RegistrationReject::t3502>(0x16, "T3502 value", optional, tlv, 3, 3),
    ie<&RegistrationReject::eap_message>(0x78, "EAP message", optional, tlv_e, 7, 1503),
    ie<&RegistrationReject::rejected_nssai>(0x69, "Rejected NSSAI", optional, tlv, 4, 42),
    ie<&RegistrationReject::cag_information_list>(0x75, "CAG information list", optional, tlv_e, 3,
                                                  n),
    ie<&RegistrationReject::extended_rejected_nssai>(0x68, "Extended rejected NSSAI", optional, tlv,
                                                     5, 90),
    ie<&RegistrationReject::disaster_return_wait_range>(0x2C, "Disaster return wait range",
                                                        optional, tlv, 4, 4),
    ie<&RegistrationReject::extended_cag_information_list>(0x71, "Extended CAG information list",
                                                           optional, tlv_e, 3, n),
    ie<&RegistrationReject::lower_bound_timer>(0x3A, "Lower bound timer value", optional, tlv, 3,
                                               3),
    ie<&RegistrationReject::forbidden_tais_roaming>(
        0x1D, "Forbidden TAI(s) for the list of \"5GS forbidden tracking areas for roaming\"",
        optional, tlv, 9, 114),
    ie<&RegistrationReject::forbidden_tais_regional>(
        0x1E,
        "Forbidden TAI(s) for the list of \"5GS forbidden tracking areas for regional provision of "
        "service\"",
        optional, tlv, 9, 114),
};

constexpr IeRow kUlNasTransport[] = {
    ie<&UlNasTransport::payload_type>(0, "Payload container type", mandatory, half_v, 1, 1),
    spare(),
    ie<&UlNasTransport::payload>(0, "Payload container", mandatory, lv_e, 3, 65537),
    ie<&UlNasTransport::pdu_session_id>(0x12, "PDU session ID", conditional, tv, 2, 2),
    ie<&UlNasTransport::old_pdu_session_id>(0x59, "Old PDU session ID", optional, tv, 2, 2),
    ie<&UlNasTransport::request_type>(0x80, "Request type", optional, half_tv, 1, 1),
    ie<&UlNasTransport::snssai>(0x22, "S-NSSAI", optional, tlv, 3, 10),
    ie<&UlNasTransport::dnn>(0x25, "DNN", optional, tlv, 3, 102),
    ie<&UlNasTransport::additional_information>(0x24, "Additional information", optional, tlv, 3,
                                                n),
    ie<&UlNasTransport::ma_pdu_session_information>(0xA0, "MA PDU session information", optional,
                                                    half_tv, 1, 1),
    ie<&UlNasTransport::release_assistance>(0xF0, "Release assistance indication", optional,
                                            half_tv, 1, 1),
};
constexpr IeRow kDlNasTransport[] = {
    ie<&DlNasTransport::payload_type>(0, "Payload container type", mandatory, half_v, 1, 1),
    spare(),
    ie<&DlNasTransport::payload>(0, "Payload container", mandatory, lv_e, 3, 65537),
    ie<&DlNasTransport::pdu_session_id>(0x12, "PDU session ID", conditional, tv, 2, 2),
    ie<&DlNasTransport::additional_information>(0x24, "Additional information", optional, tlv, 3,
                                                n),
    ie<&DlNasTransport::cause>(0x58, "5GMM cause", optional, tv, 2, 2),
    ie<&DlNasTransport::back_off_timer>(0x37, "Back-off timer value", optional, tlv, 3, 3),
    ie<&DlNasTransport::lower_bound_timer>(0x3A, "Lower bound timer value", optional, tlv, 3, 3),
};

constexpr IeRow kUeDeregistrationRequest[] = {
    ie<&UeDeregistrationRequest::deregistration_type>(0, "De-registration type", mandatory, half_v,
                                                      1, 1),
    ie<&UeDeregistrationRequest::ngksi>(0, "ngKSI", mandatory, half_v, 1, 1),
    ie<&UeDeregistrationRequest::mobile_identity>(0, "5GS mobile identity", mandatory, lv_e, 6, n),
};
constexpr IeRow kNetworkDeregistrationRequest[] = {
    ie<&NetworkDeregistrationRequest::deregistration_type>(0, "De-registration type", mandatory,
                                                           half_v, 1, 1),
    spare(),
    ie<&NetworkDeregistrationRequest::cause>(0x58, "5GMM cause", optional, tv, 2, 2),
    ie<&NetworkDeregistrationRequest::t3346>(0x5F, "T3346 value", optional, tlv, 3, 3),
    ie<&NetworkDeregistrationRequest::rejected_nssai>(0x6D, "Rejected NSSAI", optional, tlv, 4, 42),
    ie<&NetworkDeregistrationRequest::cag_information_list>(0x75, "CAG information list", optional,
                                                            tlv_e, 3, n),
    ie<&NetworkDeregistrationRequest::extended_rejected_nssai>(0x68, "Extended rejected NSSAI",
                                                               optional, tlv, 5, 90),
    ie<&NetworkDeregistrationRequest::disaster_return_wait_range>(
        0x2C, "Disaster return wait range", optional, tlv, 4, 4),
    ie<&NetworkDeregistrationRequest::extended_cag_information_list>(
        0x71, "Extended CAG information list", optional, tlv_e, 3, n),
    ie<&NetworkDeregistrationRequest::lower_bound_timer>(0x3A, "Lower bound timer value", optional,
                                                         tlv, 3, 3),
    ie<&NetworkDeregistrationRequest::forbidden_tais_roaming>(
        0x1D, "Forbidden TAI(s) for the list of \"5GS forbidden tracking areas for roaming\"",
        optional, tlv, 9, 114),
    ie<&NetworkDeregistrationRequest::forbidden_tais_regional>(
        0x1E,
        "Forbidden TAI(s) for the list of \"5GS forbidden tracking areas for regional provision of "
        "service\"",
        optional, tlv, 9, 114),
};

constexpr IeRow kServiceRequest[] = {
    ie<&ServiceRequest::ngksi>(0, "ngKSI", mandatory, half_v, 1, 1),
    ie<&ServiceRequest::service_type>(0, "Service type", mandatory, half_v, 1, 1),
    ie<&ServiceRequest::s_tmsi>(0, "5G-S-TMSI", mandatory, lv_e, 9, 9),
    ie<&ServiceRequest::uplink_data_status>(0x40, "Uplink data status", optional, tlv, 4, 34),
    ie<&ServiceRequest::pdu_session_status>(0x50, "PDU session status", optional, tlv, 4, 34),
    ie<&ServiceRequest::allowed_pdu_session_status>(0x25, "Allowed PDU session status", optional,
                                                    tlv, 4, 34),
    ie<&ServiceRequest::nas_message_container>(0x71, "NAS message container", optional, tlv_e, 4,
                                               n),
    ie<&ServiceRequest::ue_request_type>(0x29, "UE request type", optional, tlv, 3, 3),
    ie<&ServiceRequest::paging_restriction>(0x28, "Paging restriction", optional, tlv, 3, 35),
};
constexpr IeRow kServiceAccept[] = {
    ie<&ServiceAccept::pdu_session_status>(0x50, "PDU session status", optional, tlv, 4, 34),
    ie<&ServiceAccept::reactivation_result>(0x26, "PDU session reactivation result", optional, tlv,
                                            4, 34),
    ie<&ServiceAccept::reactivation_errors>(0x72, "PDU session reactivation result error cause",
                                            optional, tlv_e, 5, 515),
    ie<&ServiceAccept::eap_message>(0x78, "EAP message", optional, tlv_e, 7, 1503),
    ie<&ServiceAccept::t3448>(0x6B, "T3448 value", optional, tlv, 3, 3),
    ie<&ServiceAccept::additional_request_result>(0x34, "5GS additional request result", optional,
                                                  tlv, 3, 3),
    ie<&ServiceAccept::forbidden_tais_roaming>(
        0x1D, "Forbidden TAI(s) for the list of \"5GS forbidden tracking areas for roaming\"",
        optional, tlv, 9, 114),
    ie<&ServiceAccept::forbidden_tais_regional>(
        0x1E,
        "Forbidden TAI(s) for the list of \"5GS forbidden tracking areas for regional provision of "
        "service\"",
        optional, tlv, 9, 114),
};
constexpr IeRow kServiceReject[] = {
    ie<&ServiceReject::cause>(0, "5GMM cause", mandatory, v, 1, 1),
    ie<&ServiceReject::pdu_session_status>(0x50, "PDU session status", optional, tlv, 4, 34),
    ie<&ServiceReject::t3346>(0x5F, "T3346 value", optional, tlv, 3, 3),
    ie<&ServiceReject::eap_message>(0x78, "EAP message", optional, tlv_e, 7, 1503),
    ie<&ServiceReject::t3448>(0x6B, "T3448 value", optional, tlv, 3, 3),
    ie<&ServiceReject::cag_information_list>(0x75, "CAG information list", optional, tlv_e, 3, n),
    ie<&ServiceReject::disaster_return_wait_range>(0x2C, "Disaster return wait range", optional,
                                                   tlv, 4, 4),
    ie<&ServiceReject::extended_cag_information_list>(0x71, "Extended CAG information list",
                                                      optional, tlv_e, 3, n),
    ie<&ServiceReject::lower_bound_timer>(0x3A, "Lower bound timer value", optional, tlv, 3, 3),
    ie<&ServiceReject::forbidden_tais_roaming>(
        0x1D, "Forbidden TAI(s) for the list of \"5GS forbidden tracking areas for roaming\"",
        optional, tlv, 9, 114),
    ie<&ServiceReject::forbidden_tais_regional>(
        0x1E,
        "Forbidden TAI(s) for the list of \"5GS forbidden tracking areas for regional provision of "
        "service\"",
        optional, tlv, 9, 114),
};

constexpr IeRow kConfigurationUpdateCommand[] = {
    ie<&ConfigurationUpdateCommand::indication>(0xD0, "Configuration update indication", optional,
                                                half_tv, 1, 1),
    ie<&ConfigurationUpdateCommand::guti>(0x77, "5G-GUTI", optional, tlv_e, 14, 14),
    ie<&ConfigurationUpdateCommand::tai_list>(0x54, "TAI list", optional, tlv, 9, 114),
    ie<&ConfigurationUpdateCommand::allowed_nssai>(0x15, "Allowed NSSAI", optional, tlv, 4, 74),
    ie<&ConfigurationUpdateCommand::service_area_list>(0x27, "Service area list", optional, tlv, 6,
                                                       114),
    ie<&ConfigurationUpdateCommand::full_network_name>(0x43, "Full name for network", optional, tlv,
                                                       3, n),
    ie<&ConfigurationUpdateCommand::short_network_name>(0x45, "Short name for network", optional,
                                                        tlv, 3, n),
    ie<&ConfigurationUpdateCommand::local_time_zone>(0x46, "Local time zone", optional, tv, 2, 2),
    ie<&ConfigurationUpdateCommand::universal_time>(0x47, "Universal time and local time zone",
                                                    optional, tv, 8, 8),
    ie<&ConfigurationUpdateCommand::daylight_saving_time>(0x49, "Network daylight saving time",
                                                          optional, tlv, 3, 3),
    ie<&ConfigurationUpdateCommand::ladn_information>(0x79, "LADN information", optional, tlv_e, 3,
                                                      1715),
    ie<&ConfigurationUpdateCommand::mico_indication>(0xB0, "MICO indication", optional, half_tv, 1,
                                                     1),
    ie<&ConfigurationUpdateCommand::network_slicing_indication>(0x90, "Network slicing indication",
                                                                optional, half_tv, 1, 1),
    ie<&ConfigurationUpdateCommand::configured_nssai>(0x31, "Configured NSSAI", optional, tlv, 4,
                                                      146),
    ie<&ConfigurationUpdateCommand::rejected_nssai>(0x11, "Rejected NSSAI", optional, tlv, 4, 42),
    ie<&ConfigurationUpdateCommand::access_category_definitions>(
        0x76, "Operator-defined access category definitions", optional, tlv_e, 3, 8323),
    ie<&ConfigurationUpdateCommand::sms_indication>(0xF0, "SMS indication", optional, half_tv, 1,
                                                    1),
    ie<&ConfigurationUpdateCommand::t3447>(0x6C, "T3447 value", optional, tlv, 3, 3),
    ie<&ConfigurationUpdateCommand::cag_information_list>(0x75, "CAG information list", optional,
                                                          tlv_e, 3, n),
    ie<&ConfigurationUpdateCommand::ue_radio_capability_id>(0x67, "UE radio capability ID",
                                                            optional, tlv, 3, n),
    ie<&ConfigurationUpdateCommand::ue_radio_capability_id_deletion>(
        0xA0, "UE radio capability ID deletion indication", optional, half_tv, 1, 1),
    ie<&ConfigurationUpdateCommand::registration_result>(0x44, "5GS registration result", optional,
                                                         tlv, 3, 3),
    ie<&ConfigurationUpdateCommand::truncated_s_tmsi_configuration>(
        0x1B, "Truncated 5G-S-TMSI configuration", optional, tlv, 3, 3),
    ie<&ConfigurationUpdateCommand::additional_indication>(
        0xC0, "Additional configuration indication", optional, half_tv, 1, 1),
    ie<&ConfigurationUpdateCommand::extended_rejected_nssai>(0x68, "Extended rejected NSSAI",
                                                             optional, tlv, 5, 90),
    ie<&ConfigurationUpdateCommand::service_level_aa_container>(0x72, "Service-level-AA container",
                                                                optional, tlv_e, 4, 65538),
    ie<&ConfigurationUpdateCommand::nssrg_information>(0x70, "NSSRG information", optional, tlv_e,
                                                       7, 4099),
    ie<&ConfigurationUpdateCommand::disaster_roaming_wait_range>(
        0x14, "Disaster roaming wait range", optional, tlv, 4, 4),
    ie<&ConfigurationUpdateCommand::disaster_return_wait_range>(0x2C, "Disaster return wait range",
                                                                optional, tlv, 4, 4),
    ie<&ConfigurationUpdateCommand::disaster_plmns>(
        0x13, "List of PLMNs to be used in disaster condition", optional, tlv, 2, n),
    ie<&ConfigurationUpdateCommand::extended_cag_information_list>(
        0x71, "Extended CAG information list", optional, tlv_e, 3, n),
    ie<&ConfigurationUpdateCommand::updated_peips_assistance>(
        0x1F, "Updated PEIPS assistance information", optional, tlv, 3, n),
    ie<&ConfigurationUpdateCommand::nsag_information>(0x73, "NSAG information", optional, tlv_e, 9,
                                                      3143),
    ie<&ConfigurationUpdateCommand::priority_indicator>(0xE0, "Priority indicator", optional,
                                                        half_tv, 1, 1),
};

constexpr IeRow kIdentityRequest[] = {
    ie<&IdentityRequest::identity_type>(0, "Identity type", mandatory, half_v, 1, 1),
    spare(),
};
constexpr IeRow kIdentityResponse[] = {
    ie<&IdentityResponse::mobile_identity>(0, "Mobile identity", mandatory, lv_e, 3, n),
};
constexpr IeRow kSecurityModeCommand[] = {
    ie<&SecurityModeCommand::algorithms>(0, "Selected NAS security algorithms", mandatory, v, 1, 1),
    ie<&SecurityModeCommand::ngksi>(0, "ngKSI", mandatory, half_v, 1, 1),
    spare(),
    ie<&SecurityModeCommand::replayed_ue_security_capability>(
        0, "Replayed UE security capabilities", mandatory, lv, 3, 9),
    ie<&SecurityModeCommand::imeisv_request>(0xE0, "IMEISV request", optional, half_tv, 1, 1),
    ie<&SecurityModeCommand::eps_security_algorithms>(0x57, "Selected EPS NAS security algorithms",
                                                      optional, tv, 2, 2),
    ie<&SecurityModeCommand::additional_information>(0x36, "Additional 5G security information",
                                                     optional, tlv, 3, 3),
    ie<&SecurityModeCommand::eap_message>(0x78, "EAP message", optional, tlv_e, 7, 1503),
    ie<&SecurityModeCommand::abba>(0x38, "ABBA", optional, tlv, 4, n),
    ie<&SecurityModeCommand::replayed_s1_ue_security_capability>(
        0x19, "Replayed S1 UE security capabilities", optional, tlv, 4, 7),
};
constexpr IeRow kSecurityModeComplete[] = {
    ie<&SecurityModeComplete::imeisv>(0x77, "IMEISV", optional, tlv_e, 12, 12),
    ie<&SecurityModeComplete::nas_message_container>(0x71, "NAS message container", optional, tlv_e,
                                                     4, n),
    ie<&SecurityModeComplete::non_imeisv_pei>(0x78, "non-IMEISV PEI", optional, tlv_e, 7, n),
};
constexpr IeRow kSecurityModeReject[] = {
    ie<&SecurityModeReject::cause>(0, "5GMM cause", mandatory, v, 1, 1),
};
constexpr IeRow kMmStatus[] = {
    ie<&MmStatus::cause>(0, "5GMM cause", mandatory, v, 1, 1),
};

constexpr IeRow kEstablishmentRequest[] = {
    ie<&EstablishmentRequest::integrity_rates>(0, "Integrity protection maximum data rate",
                                               mandatory, v, 2, 2),
    ie<&EstablishmentRequest::session_type>(0x90, "PDU session type", optional, half_tv, 1, 1),
    ie<&EstablishmentRequest::ssc_mode>(0xA0, "SSC mode", optional, half_tv, 1, 1),
    ie<&EstablishmentRequest::sm_capability>(0x28, "5GSM capability", optional, tlv, 3, 15),
    ie<&EstablishmentRequest::max_packet_filters>(
        0x55, "Maximum number of supported packet filters", optional, tv, 3, 3),
    ie<&EstablishmentRequest::always_on>(0xB0, "Always-on PDU session requested", optional, half_tv,
                                         1, 1),
    ie<&EstablishmentRequest::dn_request_container>(0x39, "SM PDU DN request container", optional,
                                                    tlv, 3, 255),
    ie<&EstablishmentRequest::pco>(0x7B, "Extended protocol configuration options", optional, tlv_e,
                                   4, 65538),
    ie<&EstablishmentRequest::ip_header_compression>(0x66, "IP header compression configuration",
                                                     optional, tlv, 5, 257),
    ie<&EstablishmentRequest::ds_tt_mac_address>(0x6E, "DS-TT Ethernet port MAC address", optional,
                                                 tlv, 8, 8),
    ie<&EstablishmentRequest::ue_ds_tt_residence_time>(0x6F, "UE-DS-TT residence time", optional,
                                                       tlv, 10, 10),
    ie<&EstablishmentRequest::port_management>(0x74, "Port management information container",
                                               optional, tlv_e, 8, 65538),
    ie<&EstablishmentRequest::ethernet_header_compression>(
        0x1F, "Ethernet header compression configuration", optional, tlv, 3, 3),
    ie<&EstablishmentRequest::suggested_interface_id>(0x29, "Suggested interface identifier",
                                                      optional, tlv, 11, 11),
    ie<&EstablishmentRequest::service_level_aa_container>(0x72, "Service-level-AA container",
                                                          optional, tlv_e, 4, 65538),
    ie<&EstablishmentRequest::requested_mbs_container>(0x70, "Requested MBS container", optional,
                                                       tlv_e, 8, 65538),
    ie<&EstablishmentRequest::pdu_session_pair_id>(0x34, "PDU session pair ID", optional, tlv, 3,
                                                   3),
    ie<&EstablishmentRequest::rsn>(0x35, "RSN", optional, tlv, 3, 3),
};
constexpr IeRow kEstablishmentAccept[] = {
    ie<&EstablishmentAccept::session_type>(0, "Selected PDU session type", mandatory, half_v, 1, 1),
    ie<&EstablishmentAccept::ssc_mode>(0, "Selected SSC mode", mandatory, half_v, 1, 1),
    ie<&EstablishmentAccept::authorized_qos_rules>(0, "Authorized QoS rules", mandatory, lv_e, 6,
                                                   65538),
    ie<&EstablishmentAccept::session_ambr>(0, "Session AMBR", mandatory, lv, 7, 7),
    ie<&EstablishmentAccept::cause>(0x59, "5GSM cause", optional, tv, 2, 2),
    ie<&EstablishmentAccept::pdu_address>(0x29, "PDU address", optional, tlv, 7, 31),
    ie<&EstablishmentAccept::rq_timer>(0x56, "RQ timer value", optional, tv, 2, 2),
    ie<&EstablishmentAccept::snssai>(0x22, "S-NSSAI", optional, tlv, 3, 10),
    ie<&EstablishmentAccept::always_on>(0x80, "Always-on PDU session indication", optional, half_tv,
                                        1, 1),
    ie<&EstablishmentAccept::mapped_eps_bearer_contexts>(0x75, "Mapped EPS bearer contexts",
                                                         optional, tlv_e, 7, 65538),
    ie<&EstablishmentAccept::eap_message>(0x78, "EAP message", optional, tlv_e, 7, 1503),
    ie<&EstablishmentAccept::authorized_qos_flow_descriptions>(
        0x79, "Authorized QoS flow descriptions", optional, tlv_e, 6, 65538),
    ie<&EstablishmentAccept::pco>(0x7B, "Extended protocol configuration options", optional, tlv_e,
                                  4, 65538),
    ie<&EstablishmentAccept::dnn>(0x25, "DNN", optional, tlv, 3, 102),
    ie<&EstablishmentAccept::network_feature_support>(0x17, "5GSM network feature support",
                                                      optional, tlv, 3, 15),
    ie<&EstablishmentAccept::serving_plmn_rate_control>(0x18, "Serving PLMN rate control", optional,
                                                        tlv, 4, 4),
    ie<&EstablishmentAccept::atsss_container>(0x77, "ATSSS container", optional, tlv_e, 3, 65538),
    ie<&EstablishmentAccept::control_plane_only>(0xC0, "Control plane only indication", optional,
                                                 half_tv, 1, 1),
    ie<&EstablishmentAccept::ip_header_compression>(0x66, "IP header compression configuration",
                                                    optional, tlv, 5, 257),
    ie<&EstablishmentAccept::ethernet_header_compression>(
        0x1F, "Ethernet header compression configuration", optional, tlv, 3, 3),
    ie<&EstablishmentAccept::service_level_aa_container>(0x72, "Service-level-AA container",
                                                         optional, tlv_e, 4, 65538),
    ie<&EstablishmentAccept::received_mbs_container>(0x71, "Received MBS container", optional,
                                                     tlv_e, 9, 65538),
};
constexpr IeRow kEstablishmentReject[] = {
    ie<&EstablishmentReject::cause>(0, "5GSM cause", mandatory, v, 1, 1),
    ie<&EstablishmentReject::back_off_timer>(0x37, "Back-off timer value", optional, tlv, 3, 3),
    ie<&EstablishmentReject::allowed_ssc_modes>(0xF0, "Allowed SSC mode", optional, half_tv, 1, 1),
    ie<&EstablishmentReject::eap_message>(0x78, "EAP message", optional, tlv_e, 7, 1503),
    ie<&EstablishmentReject::congestion_reattempt>(0x61, "5GSM congestion re-attempt indicator",
                                                   optional, tlv, 3, 3),
    ie<&EstablishmentReject::pco>(0x7B, "Extended protocol configuration options", optional, tlv_e,
                                  4, 65538),
    ie<&EstablishmentReject::reattempt>(0x1D, "Re-attempt indicator", optional, tlv, 3, 3),
    ie<&EstablishmentReject::service_level_aa_container>(0x72, "Service-level-AA container",
                                                         optional, tlv_e, 4, 65538),
};

constexpr IeRow kModificationRequest[] = {
    ie<&ModificationRequest::sm_capability>(0x28, "5GSM capability", optional, tlv, 3, 15),
    ie<&ModificationRequest::cause>(0x59, "5GSM cause", optional, tv, 2, 2),
    ie<&ModificationRequest::max_packet_filters>(0x55, "Maximum number of supported packet filters",
                                                 optional, tv, 3, 3),
    ie<&ModificationRequest::always_on>(0xB0, "Always-on PDU session requested", optional, half_tv,
                                        1, 1),
    ie<&ModificationRequest::integrity_rates>(0x13, "Integrity protection maximum data rate",
                                              optional, tv, 3, 3),
    ie<&ModificationRequest::requested_qos_rules>(0x7A, "Requested QoS rules", optional, tlv_e, 7,
                                                  65538),
    ie<&ModificationRequest::requested_qos_flow_descriptions>(
        0x79, "Requested QoS flow descriptions", optional, tlv_e, 6, 65538),
    ie<&ModificationRequest::mapped_eps_bearer_contexts>(0x75, "Mapped EPS bearer contexts",
                                                         optional, tlv_e, 7, 65538),
    earlier(0x7F, "Mapped EPS bearer contexts up to V15.2.1", tlv_e, 7, 65538),
    ie<&ModificationRequest::pco>(0x7B, "Extended protocol configuration options", optional, tlv_e,
                                  4, 65538),
    ie<&ModificationRequest::port_management>(0x74, "Port management information container",
                                              optional, tlv_e, 4, 65538),
    ie<&ModificationRequest::ip_header_compression>(0x66, "IP header compression configuration",
                                                    optional, tlv, 5, 257),
    ie<&ModificationRequest::ethernet_header_compression>(
        0x1F, "Ethernet header compression configuration", optional, tlv, 3, 3),
    ie<&ModificationRequest::requested_mbs_container>(0x70, "Requested MBS container", optional,
                                                      tlv_e, 8, 65538),
    ie<&ModificationRequest::service_level_aa_container>(0x72, "Service-level-AA container",
                                                         optional, tlv_e, 4, 65538),
};
constexpr IeRow kModificationReject[] = {
    ie<&ModificationReject::cause>(0, "5GSM cause", mandatory, v, 1, 1),
    ie<&ModificationReject::back_off_timer>(0x37, "Back-off timer value", optional, tlv, 3, 3),
    ie<&ModificationReject::congestion_reattempt>(0x61, "5GSM congestion re-attempt indicator",
                                                  optional, tlv, 3, 3),
    ie<&ModificationReject::pco>(0x7B, "Extended protocol configuration options", optional, tlv_e,
                                 4, 65538),
    ie<&ModificationReject::reattempt>(0x1D, "Re-attempt indicator", optional, tlv, 3, 3),
};
constexpr IeRow kModificationCommand[] = {
    ie<&ModificationCommand::cause>(0x59, "5GSM cause", optional, tv, 2, 2),
    ie<&ModificationCommand::session_ambr>(0x2A, "Session AMBR", optional, tlv, 8, 8),
    ie<&ModificationCommand::rq_timer>(0x56, "RQ timer value", optional, tv, 2, 2),
    ie<&ModificationCommand::always_on>(0x80, "Always-on PDU session indication", optional, half_tv,
                                        1, 1),
    ie<&ModificationCommand::authorized_qos_rules>(0x7A, "Authorized QoS rules", optional, tlv_e, 7,
                                                   65538),
    ie<&ModificationCommand::mapped_eps_bearer_contexts>(0x75, "Mapped EPS bearer contexts",
                                                         optional, tlv_e, 7, 65538),
    earlier(0x7F, "Mapped EPS bearer contexts up to V15.2.1", tlv_e, 7, 65538),
    ie<&ModificationCommand::authorized_qos_flow_descriptions>(
        0x79, "Authorized QoS flow descriptions", optional, tlv_e, 6, 65538),
    ie<&ModificationCommand::pco>(0x7B, "Extended protocol configuration options", optional, tlv_e,
                                  4, 65538),
    ie<&ModificationCommand::atsss_container>(0x77, "ATSSS container", optional, tlv_e, 3, 65538),
    ie<&ModificationCommand::ip_header_compression>(0x66, "IP header compression configuration",
                                                    optional, tlv, 5, 257),
    ie<&ModificationCommand::port_management>(0x74, "Port management information container",
                                              optional, tlv_e, 4, 65538),
    ie<&ModificationCommand::serving_plmn_rate_control>(0x1E, "Serving PLMN rate control", optional,
                                                        tlv, 4, 4),
    ie<&ModificationCommand::ethernet_header_compression>(
        0x1F, "Ethernet header compression configuration", optional, tlv, 3, 3),
    ie<&ModificationCommand::received_mbs_container>(0x71, "Received MBS container", optional,
                                                     tlv_e, 9, 65538),
    ie<&ModificationCommand::service_level_aa_container>(0x72, "Service-level-AA container",
                                                         optional, tlv_e, 4, 65538),
};
constexpr IeRow kModificationComplete[] = {
    ie<&ModificationComplete::pco>(0x7B, "Extended protocol configuration options", optional, tlv_e,
                                   4, 65538),
    ie<&ModificationComplete::port_management>(0x74, "Port management information container",
                                               optional, tlv_e, 4, 65538),
    earlier(0x59, "5GSM cause of V15.3.0", tv, 2, 2),
};
constexpr IeRow kModificationCommandReject[] = {
    ie<&ModificationCommandReject::cause>(0, "5GSM cause", mandatory, v, 1, 1),
    ie<&ModificationCommandReject::pco>(0x7B, "Extended protocol configuration options", optional,
                                        tlv_e, 4, 65538),
};
constexpr IeRow kReleaseRequest[] = {
    ie<&ReleaseRequest::cause>(0x59, "5GSM cause", optional, tv, 2, 2),
    ie<&ReleaseRequest::pco>(0x7B, "Extended protocol configuration options", optional, tlv_e, 4,
                             65538),
};
constexpr IeRow kReleaseReject[] = {
    ie<&ReleaseReject::cause>(0, "5GSM cause", mandatory, v, 1, 1),
    ie<&ReleaseReject::pco>(0x7B, "Extended protocol configuration options", optional, tlv_e, 4,
                            65538),
};
constexpr IeRow kReleaseCommand[] = {
    ie<&ReleaseCommand::cause>(0, "5GSM cause", mandatory, v, 1, 1),
    ie<&ReleaseCommand::back_off_timer>(0x37, "Back-off timer value", optional, tlv, 3, 3),
    ie<&ReleaseCommand::eap_message>(0x78, "EAP message", optional, tlv_e, 7, 1503),
    ie<&ReleaseCommand::congestion_reattempt>(0x61, "5GSM congestion re-attempt indicator",
                                              optional, tlv, 3, 3),
    ie<&ReleaseCommand::pco>(0x7B, "Extended protocol configuration options", optional, tlv_e, 4,
                             65538),
    ie<&ReleaseCommand::access_type>(0xD0, "Access type", optional, half_tv, 1, 1),
    ie<&ReleaseCommand::service_level_aa_container>(0x72, "Service-level-AA container", optional,
                                                    tlv_e, 4, 65538),
};
constexpr IeRow kReleaseComplete[] = {
    ie<&ReleaseComplete::cause>(0x59, "5GSM cause", optional, tv, 2, 2),
    ie<&ReleaseComplete::pco>(0x7B, "Extended protocol configuration options", optional, tlv_e, 4,
                              65538),
};
constexpr IeRow kSmStatus[] = {
    ie<&SmStatus::cause>(0, "5GSM cause", mandatory, v, 1, 1),
};

constexpr MessageInfo uplink(const char* name, std::span<const IeRow> ies) {
  return {name, true, false, ies, nullptr};
}
constexpr MessageInfo downlink(const char* name, std::span<const IeRow> ies) {
  return {name, false, true, ies, nullptr};
}
constexpr MessageInfo both(const char* name, std::span<const IeRow> ies) {
  return {name, true, true, ies, nullptr};
}

}  // namespace

static_assert(is_consistent(kAuthenticationRequest) && is_consistent(kAuthenticationResponse) &&
              is_consistent(kAuthenticationFailure) && is_consistent(kAuthenticationReject) &&
              is_consistent(kRegistrationRequest) && is_consistent(kRegistrationAccept) &&
              is_consistent(kRegistrationComplete) && is_consistent(kRegistrationReject) &&
              is_consistent(kUlNasTransport) && is_consistent(kDlNasTransport) &&
              is_consistent(kUeDeregistrationRequest) &&
              is_consistent(kNetworkDeregistrationRequest) && is_consistent(kServiceRequest) &&
              is_consistent(kServiceAccept) && is_consistent(kServiceReject) &&
              is_consistent(kConfigurationUpdateCommand) && is_consistent(kIdentityRequest) &&
              is_consistent(kIdentityResponse) && is_consistent(kSecurityModeCommand) &&
              is_consistent(kSecurityModeComplete) && is_consistent(kSecurityModeReject) &&
              is_consistent(kMmStatus));
static_assert(is_consistent(kEstablishmentRequest) && is_consistent(kEstablishmentAccept) &&
              is_consistent(kEstablishmentReject) && is_consistent(kModificationRequest) &&
              is_consistent(kModificationReject) && is_consistent(kModificationCommand) &&
              is_consistent(kModificationComplete) && is_consistent(kModificationCommandReject) &&
              is_consistent(kReleaseRequest) && is_consistent(kReleaseReject) &&
              is_consistent(kReleaseCommand) && is_consistent(kReleaseComplete) &&
              is_consistent(kSmStatus));

constinit const MessageInfo AuthenticationRequest::kInfo =
    downlink("AUTHENTICATION REQUEST", kAuthenticationRequest);
constinit const MessageInfo AuthenticationResponse::kInfo =
    uplink("AUTHENTICATION RESPONSE", kAuthenticationResponse);
constinit const MessageInfo AuthenticationFailure::kInfo =
    uplink("AUTHENTICATION FAILURE", kAuthenticationFailure);
constinit const MessageInfo AuthenticationReject::kInfo =
    downlink("AUTHENTICATION REJECT", kAuthenticationReject);
constinit const MessageInfo RegistrationRequest::kInfo =
    uplink("REGISTRATION REQUEST", kRegistrationRequest);
constinit const MessageInfo RegistrationAccept::kInfo =
    downlink("REGISTRATION ACCEPT", kRegistrationAccept);
constinit const MessageInfo RegistrationComplete::kInfo =
    uplink("REGISTRATION COMPLETE", kRegistrationComplete);
constinit const MessageInfo RegistrationReject::kInfo =
    downlink("REGISTRATION REJECT", kRegistrationReject);
constinit const MessageInfo UlNasTransport::kInfo = {
    "UL NAS TRANSPORT", true, false, kUlNasTransport, has_session_id_if_needed<UlNasTransport>};
constinit const MessageInfo DlNasTransport::kInfo = {
    "DL NAS TRANSPORT", false, true, kDlNasTransport, has_session_id_if_needed<DlNasTransport>};
constinit const MessageInfo UeDeregistrationRequest::kInfo =
    uplink("DEREGISTRATION REQUEST (UE originating)", kUeDeregistrationRequest);
constinit const MessageInfo UeDeregistrationAccept::kInfo =
    downlink("DEREGISTRATION ACCEPT (UE originating)", {});
constinit const MessageInfo NetworkDeregistrationRequest::kInfo =
    downlink("DEREGISTRATION REQUEST (UE terminated)", kNetworkDeregistrationRequest);
constinit const MessageInfo NetworkDeregistrationAccept::kInfo =
    uplink("DEREGISTRATION ACCEPT (UE terminated)", {});
constinit const MessageInfo ServiceRequest::kInfo = uplink("SERVICE REQUEST", kServiceRequest);
constinit const MessageInfo ServiceAccept::kInfo = downlink("SERVICE ACCEPT", kServiceAccept);
constinit const MessageInfo ServiceReject::kInfo = downlink("SERVICE REJECT", kServiceReject);
constinit const MessageInfo ConfigurationUpdateCommand::kInfo =
    downlink("CONFIGURATION UPDATE COMMAND", kConfigurationUpdateCommand);
constinit const MessageInfo ConfigurationUpdateComplete::kInfo =
    uplink("CONFIGURATION UPDATE COMPLETE", {});
constinit const MessageInfo IdentityRequest::kInfo = downlink("IDENTITY REQUEST", kIdentityRequest);
constinit const MessageInfo IdentityResponse::kInfo =
    uplink("IDENTITY RESPONSE", kIdentityResponse);
constinit const MessageInfo SecurityModeCommand::kInfo =
    downlink("SECURITY MODE COMMAND", kSecurityModeCommand);
constinit const MessageInfo SecurityModeComplete::kInfo =
    uplink("SECURITY MODE COMPLETE", kSecurityModeComplete);
constinit const MessageInfo SecurityModeReject::kInfo =
    uplink("SECURITY MODE REJECT", kSecurityModeReject);
constinit const MessageInfo MmStatus::kInfo = both("5GMM STATUS", kMmStatus);

constinit const MessageInfo EstablishmentRequest::kInfo =
    uplink("PDU SESSION ESTABLISHMENT REQUEST", kEstablishmentRequest);
constinit const MessageInfo EstablishmentAccept::kInfo =
    downlink("PDU SESSION ESTABLISHMENT ACCEPT", kEstablishmentAccept);
constinit const MessageInfo EstablishmentReject::kInfo =
    downlink("PDU SESSION ESTABLISHMENT REJECT", kEstablishmentReject);
constinit const MessageInfo ModificationRequest::kInfo =
    uplink("PDU SESSION MODIFICATION REQUEST", kModificationRequest);
constinit const MessageInfo ModificationReject::kInfo =
    downlink("PDU SESSION MODIFICATION REJECT", kModificationReject);
constinit const MessageInfo ModificationCommand::kInfo =
    downlink("PDU SESSION MODIFICATION COMMAND", kModificationCommand);
constinit const MessageInfo ModificationComplete::kInfo =
    uplink("PDU SESSION MODIFICATION COMPLETE", kModificationComplete);
constinit const MessageInfo ModificationCommandReject::kInfo =
    uplink("PDU SESSION MODIFICATION COMMAND REJECT", kModificationCommandReject);
constinit const MessageInfo ReleaseRequest::kInfo =
    uplink("PDU SESSION RELEASE REQUEST", kReleaseRequest);
constinit const MessageInfo ReleaseReject::kInfo =
    downlink("PDU SESSION RELEASE REJECT", kReleaseReject);
constinit const MessageInfo ReleaseCommand::kInfo =
    downlink("PDU SESSION RELEASE COMMAND", kReleaseCommand);
constinit const MessageInfo ReleaseComplete::kInfo =
    uplink("PDU SESSION RELEASE COMPLETE", kReleaseComplete);
constinit const MessageInfo SmStatus::kInfo = both("5GSM STATUS", kSmStatus);

}  // namespace gstack::core::nas
