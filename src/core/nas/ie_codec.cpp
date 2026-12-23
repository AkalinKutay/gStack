#include "core/nas/ie_codec.h"

#include "core/nas/bit_rate.h"

namespace gstack::core::nas::detail {
namespace {

constexpr uint32_t bit(bool value, unsigned position) noexcept {
  return static_cast<uint32_t>(value) << position;
}
constexpr bool test(uint32_t octet, unsigned position) noexcept {
  return (octet >> position & 1U) != 0;
}
template <class Enum>
constexpr uint8_t raw(Enum value) noexcept {
  return static_cast<uint8_t>(value);
}

// Table 9.11.3.2.1. A switch, so that the compiler names a cause that is missing here.
constexpr bool is_defined(MmCause cause) noexcept {
  using enum MmCause;
  switch (cause) {
    case illegal_ue:
    case pei_not_accepted:
    case illegal_me:
    case services_not_allowed:
    case ue_identity_not_derived:
    case implicitly_deregistered:
    case plmn_not_allowed:
    case tracking_area_not_allowed:
    case roaming_not_allowed_in_tracking_area:
    case no_suitable_cells_in_tracking_area:
    case mac_failure:
    case synch_failure:
    case congestion:
    case ue_security_capabilities_mismatch:
    case security_mode_rejected:
    case non_5g_authentication_unacceptable:
    case n1_mode_not_allowed:
    case restricted_service_area:
    case redirection_to_epc_required:
    case iab_node_not_authorized:
    case ladn_not_available:
    case no_network_slices_available:
    case maximum_pdu_sessions_reached:
    case insufficient_resources_for_slice_and_dnn:
    case insufficient_resources_for_slice:
    case ngksi_already_in_use:
    case non_3gpp_access_not_allowed:
    case serving_network_not_authorized:
    case temporarily_not_authorized_for_snpn:
    case permanently_not_authorized_for_snpn:
    case not_authorized_for_cag:
    case wireline_access_area_not_allowed:
    case plmn_not_allowed_at_ue_location:
    case uas_services_not_allowed:
    case disaster_roaming_not_allowed:
    case payload_not_forwarded:
    case dnn_not_supported_in_slice:
    case insufficient_user_plane_resources:
    case onboarding_services_terminated:
    case semantically_incorrect_message:
    case invalid_mandatory_information:
    case message_type_not_implemented:
    case message_type_not_compatible_with_state:
    case ie_not_implemented:
    case conditional_ie_error:
    case message_not_compatible_with_state:
    case protocol_error:
      return true;
  }
  return false;
}
// Table 9.11.4.2.1. A switch, so that the compiler names a cause that is missing here.
constexpr bool is_defined(SmCause cause) noexcept {
  using enum SmCause;
  switch (cause) {
    case operator_determined_barring:
    case insufficient_resources:
    case missing_or_unknown_dnn:
    case unknown_pdu_session_type:
    case user_authentication_failed:
    case request_rejected:
    case service_option_not_supported:
    case service_option_not_subscribed:
    case pti_already_in_use:
    case regular_deactivation:
    case qos_not_accepted:
    case network_failure:
    case reactivation_requested:
    case semantic_error_in_tft:
    case syntactical_error_in_tft:
    case invalid_pdu_session_identity:
    case semantic_error_in_packet_filter:
    case syntactical_error_in_packet_filter:
    case out_of_ladn_service_area:
    case pti_mismatch:
    case ipv4_only_allowed:
    case ipv6_only_allowed:
    case pdu_session_does_not_exist:
    case ipv4v6_only_allowed:
    case unstructured_only_allowed:
    case unsupported_5qi:
    case ethernet_only_allowed:
    case insufficient_resources_for_slice_and_dnn:
    case ssc_mode_not_supported:
    case insufficient_resources_for_slice:
    case missing_or_unknown_dnn_in_slice:
    case invalid_pti:
    case up_integrity_rate_too_low:
    case semantic_error_in_qos_operation:
    case syntactical_error_in_qos_operation:
    case invalid_mapped_eps_bearer_identity:
    case uas_services_not_allowed:
    case semantically_incorrect_message:
    case invalid_mandatory_information:
    case message_type_not_implemented:
    case message_type_not_compatible_with_state:
    case ie_not_implemented:
    case conditional_ie_error:
    case message_not_compatible_with_state:
    case protocol_error:
      return true;
  }
  return false;
}
MmCause read_mm_cause(Reader& in) noexcept {
  const auto cause = static_cast<MmCause>(in.u8());
  return is_defined(cause) ? cause : MmCause::protocol_error;
}

template <size_t N>
bool decode_array(Octets in, std::array<uint8_t, N>& out) noexcept {
  Reader reader(in);
  out = reader.array<N>();
  return reader.ok();
}

}  // namespace

bool decode_ie(Octets in, Direction, uint8_t& ie) noexcept {
  Reader reader(in);
  ie = reader.u8();
  return reader.ok();
}
bool encode_ie(Writer& out, Direction, const uint8_t& ie) noexcept {
  out.u8(ie);
  return true;
}

bool decode_ie(Octets in, Direction, Octets& ie) noexcept {
  ie = in;
  return true;
}
bool encode_ie(Writer& out, Direction, const Octets& ie) noexcept {
  out.octets(ie);
  return true;
}

bool decode_ie(Octets in, Direction, Nibble& ie) noexcept {
  ie.value = in[0];
  return true;
}
bool encode_ie(Writer& out, Direction, const Nibble& ie) noexcept {
  out.u8(ie.value);
  return ie.value <= 15;
}

bool decode_ie(Octets in, Direction, MmCause& ie) noexcept {
  Reader reader(in);
  ie = read_mm_cause(reader);
  return reader.ok();
}
bool encode_ie(Writer& out, Direction, const MmCause& ie) noexcept {
  out.u8(raw(ie));
  return true;
}
bool decode_ie(Octets in, Direction direction, SmCause& ie) noexcept {
  Reader reader(in);
  const auto cause = static_cast<SmCause>(reader.u8());
  const SmCause other =
      direction == Direction::ul ? SmCause::protocol_error : SmCause::request_rejected;
  ie = is_defined(cause) ? cause : other;
  return reader.ok();
}
bool encode_ie(Writer& out, Direction, const SmCause& ie) noexcept {
  out.u8(raw(ie));
  return true;
}

bool decode_ie(Octets in, Direction, Key128& ie) noexcept {
  Reader reader(in);
  const Octets octets = reader.octets(ie.size());
  std::copy(octets.begin(), octets.end(), ie.data());
  return reader.ok();
}
bool encode_ie(Writer& out, Direction, const Key128& ie) noexcept {
  out.octets(ie.bytes());
  return true;
}
bool decode_ie(Octets in, Direction, Rand& ie) noexcept { return decode_array(in, ie.v); }
bool encode_ie(Writer& out, Direction, const Rand& ie) noexcept {
  out.octets(ie.v);
  return true;
}
bool decode_ie(Octets in, Direction, Autn& ie) noexcept { return decode_array(in, ie.v); }
bool encode_ie(Writer& out, Direction, const Autn& ie) noexcept {
  out.octets(ie.v);
  return true;
}
bool decode_ie(Octets in, Direction, Auts& ie) noexcept { return decode_array(in, ie.v); }
bool encode_ie(Writer& out, Direction, const Auts& ie) noexcept {
  out.octets(ie.v);
  return true;
}

// --- 9.11.2 --------------------------------------------------------------------------------------

bool decode_ie(Octets in, Direction, Dnn& ie) noexcept {
  Reader reader(in);
  Text<99> text;
  while (reader.left() > 0) {
    if (!text.view().empty() && !text.try_push_back('.')) {
      return false;
    }
    const uint8_t length = reader.u8();
    if (length == 0) {
      return false;
    }
    for (const uint8_t c : reader.octets(length)) {
      // A dot inside a label would look like two labels.
      if (c == '.' || !text.try_push_back(static_cast<char>(c))) {
        return false;
      }
    }
  }
  const std::optional<Dnn> dnn = Dnn::from(text.view());
  if (!reader.ok() || !dnn) {
    return false;
  }
  ie = *dnn;
  return true;
}
bool encode_ie(Writer& out, Direction, const Dnn& ie) noexcept {
  if (Dnn::from(ie.name.view()) != ie) {
    return false;
  }
  std::string_view rest = ie.name.view();
  while (!rest.empty()) {
    const std::string_view label = rest.substr(0, rest.find('.'));
    out.u8(static_cast<uint32_t>(label.size()));
    for (const char c : label) {
      out.u8(static_cast<uint8_t>(c));
    }
    rest.remove_prefix(std::min(label.size() + 1, rest.size()));
  }
  return true;
}

bool decode_ie(Octets in, Direction, SliceId& ie) noexcept {
  Reader reader(in);
  const size_t size = in.size();
  if (size != 1 && size != 2 && size != 4 && size != 5 && size != 8) {
    return false;
  }
  ie.snssai.sst = reader.u8();
  ie.snssai.sd = size >= 4 ? reader.u24() : SNssai::kNoSd;
  ie.mapped_hplmn.reset();
  if (reader.left() > 0) {
    ie.mapped_hplmn = SNssai{reader.u8(), SNssai::kNoSd};
    if (reader.left() > 0) {
      ie.mapped_hplmn->sd = reader.u24();
    }
  }
  return true;
}
bool encode_ie(Writer& out, Direction, const SliceId& ie) noexcept {
  const bool mapped_sd = ie.mapped_hplmn && ie.mapped_hplmn->sd != SNssai::kNoSd;
  out.u8(ie.snssai.sst);
  if (ie.snssai.sd != SNssai::kNoSd || mapped_sd) {
    out.u24(ie.snssai.sd);
  }
  if (ie.mapped_hplmn) {
    out.u8(ie.mapped_hplmn->sst);
  }
  if (mapped_sd) {
    out.u24(ie.mapped_hplmn->sd);
  }
  return ie.snssai.sd <= 0xFFFFFF && (!mapped_sd || ie.mapped_hplmn->sd <= 0xFFFFFF);
}

namespace {

template <size_t N>
bool decode_nssai(Octets in, Nssai<N>& ie) noexcept {
  Reader reader(in);
  ie.clear();
  while (reader.left() > 0 && !ie.full()) {
    SliceId slice;
    if (!decode_ie(reader.octets(reader.u8()), Direction::ul, slice)) {
      return false;
    }
    ie.push_back(slice);
  }
  return !ie.empty();
}
template <size_t N>
bool encode_nssai(Writer& out, const Nssai<N>& ie) noexcept {
  for (const SliceId& slice : ie) {
    const size_t length_at = out.size();
    out.u8(0);
    if (!encode_ie(out, Direction::ul, slice)) {
      return false;
    }
    out.set_u8(length_at, static_cast<uint32_t>(out.size() - length_at - 1));
  }
  return !ie.empty();
}

}  // namespace

bool decode_ie(Octets in, Direction, Nssai<8>& ie) noexcept { return decode_nssai(in, ie); }
bool encode_ie(Writer& out, Direction, const Nssai<8>& ie) noexcept {
  return encode_nssai(out, ie);
}
bool decode_ie(Octets in, Direction, Nssai<16>& ie) noexcept { return decode_nssai(in, ie); }
bool encode_ie(Writer& out, Direction, const Nssai<16>& ie) noexcept {
  return encode_nssai(out, ie);
}

bool decode_ie(Octets in, Direction, RejectedNssai& ie) noexcept {
  Reader reader(in);
  ie.clear();
  while (reader.left() > 0 && !ie.full()) {
    const uint8_t head = reader.u8();
    const unsigned length = head >> 4;
    const unsigned cause = head & 0x0F;
    if ((length != 1 && length != 4) || cause > 2) {
      return false;
    }
    RejectedSlice slice;
    slice.cause = static_cast<SliceRejectCause>(cause);
    slice.snssai.sst = reader.u8();
    slice.snssai.sd = length == 4 ? reader.u24() : SNssai::kNoSd;
    ie.push_back(slice);
  }
  return reader.ok() && !ie.empty();
}
bool encode_ie(Writer& out, Direction, const RejectedNssai& ie) noexcept {
  for (const RejectedSlice& slice : ie) {
    const bool has_sd = slice.snssai.sd != SNssai::kNoSd;
    if (raw(slice.cause) > 2 || slice.snssai.sd > 0xFFFFFF) {
      return false;
    }
    out.u8((has_sd ? 4U : 1U) << 4 | raw(slice.cause));
    out.u8(slice.snssai.sst);
    if (has_sd) {
      out.u24(slice.snssai.sd);
    }
  }
  return !ie.empty();
}

bool decode_ie(Octets in, Direction d, GprsTimer& ie) noexcept {
  return decode_ie(in, d, ie.octet);
}
bool encode_ie(Writer& out, Direction d, const GprsTimer& ie) noexcept {
  return encode_ie(out, d, ie.octet);
}
bool decode_ie(Octets in, Direction d, GprsTimer3& ie) noexcept {
  return decode_ie(in, d, ie.octet);
}
bool encode_ie(Writer& out, Direction d, const GprsTimer3& ie) noexcept {
  return encode_ie(out, d, ie.octet);
}

// --- 9.11.3 --------------------------------------------------------------------------------------

bool decode_ie(Octets in, Direction direction, KeySetId& ie) noexcept {
  ie = {static_cast<uint8_t>(in[0] & 7), test(in[0], 3)};
  return ie.value != KeySetId::kNone || direction == Direction::ul;
}
bool encode_ie(Writer& out, Direction direction, const KeySetId& ie) noexcept {
  out.u8(bit(ie.mapped, 3) | ie.value);
  return ie.value < KeySetId::kNone || (ie.value == KeySetId::kNone && direction == Direction::ul);
}

bool decode_ie(Octets in, Direction, Tai& ie) noexcept {
  Reader reader(in);
  ie.plmn.bcd = reader.array<3>();
  ie.tac = reader.u24();
  return reader.ok();
}
bool encode_ie(Writer& out, Direction, const Tai& ie) noexcept {
  out.octets(ie.plmn.bcd);
  out.u24(ie.tac);
  return ie.tac <= 0xFFFFFF;
}

bool decode_ie(Octets in, Direction, TaiList& ie) noexcept {
  Reader reader(in);
  ie.clear();
  while (reader.left() > 0 && !ie.full()) {
    const uint8_t head = reader.u8();
    const unsigned type = head >> 5 & 3;
    const size_t count = std::min((head & 0x1FU) + 1, 16U);
    Tai tai;
    for (size_t i = 0; i < count; ++i) {
      if (i == 0 || type == 2) {
        tai.plmn.bcd = reader.array<3>();
      }
      if (i > 0 && type == 1) {
        ++tai.tac;
      } else {
        tai.tac = reader.u24();
      }
      if (!reader.ok() || type == 3 || tai.tac > 0xFFFFFF) {
        return false;
      }
      if (!ie.try_push_back(tai)) {
        return true;
      }
    }
  }
  return !ie.empty();
}
bool encode_ie(Writer& out, Direction direction, const TaiList& ie) noexcept {
  if (ie.empty()) {
    return false;
  }
  const bool one_plmn =
      std::all_of(ie.begin(), ie.end(), [&](const Tai& tai) { return tai.plmn == ie[0].plmn; });
  out.u8((one_plmn ? 0U : 2U) << 5 | static_cast<uint32_t>(ie.size() - 1));
  if (one_plmn) {
    out.octets(ie[0].plmn.bcd);
  }
  for (const Tai& tai : ie) {
    if (one_plmn) {
      out.u24(tai.tac);
    } else {
      encode_ie(out, direction, tai);
    }
    if (tai.tac > 0xFFFFFF) {
      return false;
    }
  }
  return true;
}

namespace {

// Type of identity, 9.11.3.4
constexpr uint8_t kNoIdentity = 0;
constexpr uint8_t kGutiHead = 0xF2;
constexpr uint8_t kSTmsiHead = 0xF4;

// Digits from the low half of the first octet on. F fills the end, nothing may follow it.
template <size_t N>
bool read_digits(Octets in, Text<N>& digits) noexcept {
  bool filled = false;
  for (size_t i = 0; i < 2 * in.size(); ++i) {
    const unsigned octet = in[i / 2];
    const unsigned digit = i % 2 == 0 ? octet & 0xF : octet >> 4;
    if (digit == 0xF) {
      filled = true;
    } else if (digit > 9 || filled || !digits.try_push_back(static_cast<char>('0' + digit))) {
      return false;
    }
  }
  return true;
}
template <size_t N>
bool write_digits(Writer& out, const Text<N>& digits, size_t octets) noexcept {
  const std::string_view text = digits.view();
  for (size_t i = 0; i < 2 * octets; i += 2) {
    const auto digit = [&](size_t at) {
      return at < text.size() ? static_cast<uint32_t>(text[at] - '0') : 0xFU;
    };
    out.u8(digit(i) | digit(i + 1) << 4);
  }
  return text.size() <= 2 * octets &&
         std::all_of(text.begin(), text.end(), [](char c) { return c >= '0' && c <= '9'; });
}

// Null scheme: 1 to 10 digits, an IMSI has at most 15; only the last half octet may be filled.
bool is_msin(Octets output, size_t plmn_digits) noexcept {
  Text<10> msin;
  return read_digits(output, msin) && !msin.view().empty() &&
         (msin.view().size() + 1) / 2 == output.size() && msin.view().size() + plmn_digits <= 15;
}

bool is_valid(const SuciIdentity& suci) noexcept {
  const std::optional<PlmnId> home = suci.home.id();
  if (!home || suci.routing_indicator.view().empty() || suci.output.empty() || suci.key_id == 255 ||
      (suci.scheme >= 3 && suci.scheme <= 11) || suci.scheme > 15) {
    return false;
  }
  return suci.scheme != 0 || is_msin(suci.output, home->mcc.size() + home->mnc.size());
}

bool read_suci(Reader in, SuciIdentity& suci) noexcept {
  suci.home.bcd = in.array<3>();
  if (!read_digits(in.octets(2), suci.routing_indicator)) {
    return false;
  }
  suci.scheme = in.u8() & 0x0F;
  suci.key_id = in.u8();
  suci.output = in.rest();
  return in.ok() && is_valid(suci);
}

bool read_s_tmsi(Reader& in, STmsi& tmsi) noexcept {
  const uint16_t set_and_pointer = in.u16();
  tmsi.amf_set_id = static_cast<uint16_t>(set_and_pointer >> 6);
  tmsi.amf_pointer = set_and_pointer & 0x3F;
  tmsi.tmsi = in.u32();
  return in.ok();
}
bool write_s_tmsi(Writer& out, const STmsi& tmsi) noexcept {
  out.u16(static_cast<uint32_t>(tmsi.amf_set_id) << 6 | tmsi.amf_pointer);
  out.u32(tmsi.tmsi);
  return tmsi.amf_set_id < 1024 && tmsi.amf_pointer < 64;
}

// IMEI and IMEISV: digit 1 shares the first octet with the type; bit 4 is set for an odd number. An
// even number leaves half of the last octet to the end mark.
bool read_device_digits(Reader in, uint8_t head, Text<16>& digits) noexcept {
  const Octets rest = in.rest();
  const bool odd = test(head, 3);
  return (head >> 4) <= 9 && digits.try_push_back(static_cast<char>('0' + (head >> 4))) &&
         read_digits(rest, digits) && (digits.view().size() % 2 == 1) == odd &&
         digits.view().size() / 2 == rest.size();
}
bool write_device_digits(Writer& out, IdentityType type, const Text<16>& digits) noexcept {
  const std::string_view text = digits.view();
  if (text.empty() || text[0] < '0' || text[0] > '9') {
    return false;
  }
  out.u8(static_cast<uint32_t>(text[0] - '0') << 4 | bit(text.size() % 2 == 1, 3) | raw(type));
  const std::optional<Text<16>> rest = Text<16>::from(text.substr(1));
  return rest && write_digits(out, *rest, text.size() / 2);
}

struct IdentityWriter {
  Writer& out;

  bool operator()(const NoIdentity&) const noexcept {
    out.u8(kNoIdentity);
    return true;
  }
  bool operator()(const SuciIdentity& suci) const noexcept {
    out.u8(raw(IdentityType::suci));
    out.octets(suci.home.bcd);
    const bool digits = write_digits(out, suci.routing_indicator, 2);
    out.u8(suci.scheme);
    out.u8(suci.key_id);
    out.octets(suci.output);
    return digits && is_valid(suci);
  }
  bool operator()(const NaiIdentity& nai) const noexcept {
    out.u8(static_cast<uint32_t>(nai.supi_format) << 4 | raw(IdentityType::suci));
    out.octets(nai.nai);
    return nai.supi_format >= 1 && nai.supi_format <= 3 && !nai.nai.empty();
  }
  bool operator()(const Guti& guti) const noexcept {
    out.u8(kGutiHead);
    out.octets(guti.plmn.bcd);
    out.u8(guti.amf_region_id);
    return write_s_tmsi(out, guti.s_tmsi);
  }
  bool operator()(const STmsi& tmsi) const noexcept {
    out.u8(kSTmsiHead);
    return write_s_tmsi(out, tmsi);
  }
  bool operator()(const Imei& imei) const noexcept {
    return write_device_digits(out, IdentityType::imei, imei.digits);
  }
  bool operator()(const Imeisv& imeisv) const noexcept {
    return write_device_digits(out, IdentityType::imeisv, imeisv.digits);
  }
  bool operator()(const MacAddress& mac) const noexcept {
    out.u8(bit(mac.usage_restricted, 3) | raw(IdentityType::mac_address));
    out.octets(mac.address);
    return true;
  }
  bool operator()(const Eui64& eui) const noexcept {
    out.u8(raw(IdentityType::eui64));
    out.octets(eui.address);
    return true;
  }
};

}  // namespace

// Assigning a whole variant keeps these functions free of throwing paths; so does get_if.
static_assert(std::is_trivially_copyable_v<MobileIdentity>);

bool decode_ie(Octets in, Direction, MobileIdentity& ie) noexcept {
  Reader reader(in);
  const uint8_t head = reader.u8();
  if (!reader.ok()) {
    return false;
  }
  if ((head & 7) == kNoIdentity) {
    ie = MobileIdentity(NoIdentity{});
    return in.size() == 1;  // "shall be set to 1": too short where an identity is required
  }
  bool valid = false;
  switch (static_cast<IdentityType>(head & 7)) {
    case IdentityType::suci: {
      const unsigned format = head >> 4 & 7;
      if (format >= 1 && format <= 3) {
        ie = MobileIdentity(NaiIdentity{static_cast<uint8_t>(format), reader.rest()});
        return in.size() > 1;
      }
      SuciIdentity suci;
      valid = read_suci(reader, suci);
      ie = MobileIdentity(suci);
      break;
    }
    case IdentityType::guti: {
      Guti guti;
      guti.plmn.bcd = reader.array<3>();
      guti.amf_region_id = reader.u8();
      valid = read_s_tmsi(reader, guti.s_tmsi);
      ie = MobileIdentity(guti);
      break;
    }
    case IdentityType::imei: {
      Imei imei;
      valid = read_device_digits(reader, head, imei.digits);
      ie = MobileIdentity(imei);
      break;
    }
    case IdentityType::s_tmsi: {
      STmsi tmsi;
      valid = read_s_tmsi(reader, tmsi);
      ie = MobileIdentity(tmsi);
      break;
    }
    case IdentityType::imeisv: {
      Imeisv imeisv;
      valid = read_device_digits(reader, head, imeisv.digits);
      ie = MobileIdentity(imeisv);
      break;
    }
    case IdentityType::mac_address:
      ie = MobileIdentity(MacAddress{reader.array<6>(), test(head, 3)});
      valid = reader.ok();
      break;
    case IdentityType::eui64:
      ie = MobileIdentity(Eui64{reader.array<8>()});
      valid = reader.ok();
      break;
  }
  return valid;
}

namespace {

template <size_t... I>
bool write_identity(Writer& out, const MobileIdentity& ie, std::index_sequence<I...>) noexcept {
  bool valid = false;
  const auto write = [&](const auto* identity) {
    if (identity != nullptr) {
      valid = IdentityWriter{out}(*identity);
    }
  };
  (write(std::get_if<I>(&ie)), ...);
  return valid;
}

}  // namespace

bool encode_ie(Writer& out, Direction, const MobileIdentity& ie) noexcept {
  return write_identity(out, ie, std::make_index_sequence<std::variant_size_v<MobileIdentity>>());
}

namespace {

// For elements that allow one type of identity only
template <class T>
bool decode_identity(Octets in, Direction direction, T& ie) noexcept {
  MobileIdentity identity;
  if (!decode_ie(in, direction, identity)) {
    return false;
  }
  const T* const wanted = std::get_if<T>(&identity);
  if (wanted == nullptr) {
    return false;
  }
  ie = *wanted;
  return true;
}

}  // namespace

bool decode_ie(Octets in, Direction d, Guti& ie) noexcept { return decode_identity(in, d, ie); }
bool encode_ie(Writer& out, Direction, const Guti& ie) noexcept { return IdentityWriter{out}(ie); }
bool decode_ie(Octets in, Direction d, STmsi& ie) noexcept { return decode_identity(in, d, ie); }
bool encode_ie(Writer& out, Direction, const STmsi& ie) noexcept { return IdentityWriter{out}(ie); }
bool decode_ie(Octets in, Direction d, Imeisv& ie) noexcept { return decode_identity(in, d, ie); }
bool encode_ie(Writer& out, Direction, const Imeisv& ie) noexcept {
  return IdentityWriter{out}(ie);
}

bool decode_ie(Octets in, Direction, IdentityType& ie) noexcept {
  const unsigned type = in[0] & 7;
  ie = type == 0 ? IdentityType::suci : static_cast<IdentityType>(type);
  return true;
}
bool encode_ie(Writer& out, Direction, const IdentityType& ie) noexcept {
  out.u8(raw(ie));
  return raw(ie) >= 1 && raw(ie) <= 7;
}

bool decode_ie(Octets in, Direction, AccessType& ie) noexcept {
  ie = static_cast<AccessType>(in[0] & 3);
  return ie == AccessType::access_3gpp || ie == AccessType::access_non_3gpp;
}
bool encode_ie(Writer& out, Direction, const AccessType& ie) noexcept {
  out.u8(raw(ie));
  return ie == AccessType::access_3gpp || ie == AccessType::access_non_3gpp;
}

bool decode_ie(Octets in, Direction, RegistrationType& ie) noexcept {
  const unsigned kind = in[0] & 7;
  ie.kind = kind == 0 ? RegistrationKind::initial : static_cast<RegistrationKind>(kind);
  ie.follow_on_request = test(in[0], 3);
  return true;
}
bool encode_ie(Writer& out, Direction, const RegistrationType& ie) noexcept {
  out.u8(bit(ie.follow_on_request, 3) | raw(ie.kind));
  return raw(ie.kind) >= 1 && raw(ie.kind) <= 7;
}

bool decode_ie(Octets in, Direction, RegistrationResult& ie) noexcept {
  Reader reader(in);
  const uint8_t octet = reader.u8();
  const unsigned access = octet & 7;
  ie.access =
      access >= 1 && access <= 3 ? static_cast<AccessType>(access) : AccessType::access_3gpp;
  ie.sms_allowed = test(octet, 3);
  ie.slice_authentication_pending = test(octet, 4);
  ie.emergency_registered = test(octet, 5);
  ie.not_for_disaster_roaming = test(octet, 6);
  return reader.ok() && access != 7;
}
bool encode_ie(Writer& out, Direction, const RegistrationResult& ie) noexcept {
  out.u8(bit(ie.not_for_disaster_roaming, 6) | bit(ie.emergency_registered, 5) |
         bit(ie.slice_authentication_pending, 4) | bit(ie.sms_allowed, 3) | raw(ie.access));
  return raw(ie.access) >= 1 && raw(ie.access) <= 3;
}

bool decode_ie(Octets in, Direction, UpdateType& ie) noexcept {
  Reader reader(in);
  const uint8_t octet = reader.u8();
  ie.sms_requested = test(octet, 0);
  ie.radio_capability_update = test(octet, 1);
  ie.ciot_5gs = octet >> 2 & 3;
  ie.ciot_eps = octet >> 4 & 3;
  return reader.ok() && ie.ciot_5gs != 3 && ie.ciot_eps != 3;
}
bool encode_ie(Writer& out, Direction, const UpdateType& ie) noexcept {
  out.u8(static_cast<uint32_t>(ie.ciot_eps) << 4 | static_cast<uint32_t>(ie.ciot_5gs) << 2 |
         bit(ie.radio_capability_update, 1) | bit(ie.sms_requested, 0));
  return ie.ciot_5gs < 3 && ie.ciot_eps < 3;
}

bool decode_ie(Octets in, Direction direction, DeregistrationType& ie) noexcept {
  ie.switch_off = direction == Direction::ul && test(in[0], 3);
  ie.re_registration_required = direction == Direction::dl && test(in[0], 2);
  ie.access = static_cast<AccessType>(in[0] & 3);
  return raw(ie.access) != 0;
}
bool encode_ie(Writer& out, Direction direction, const DeregistrationType& ie) noexcept {
  out.u8(bit(ie.switch_off, 3) | bit(ie.re_registration_required, 2) | raw(ie.access));
  return raw(ie.access) >= 1 && raw(ie.access) <= 3 &&
         !(direction == Direction::ul ? ie.re_registration_required : ie.switch_off);
}

bool decode_ie(Octets in, Direction, ServiceType& ie) noexcept {
  const unsigned type = in[0];
  // 7 and 8 count as signalling, 9 to 11 as data; the rest is reserved.
  ie = type <= 6   ? static_cast<ServiceType>(type)
       : type <= 8 ? ServiceType::signalling
                   : ServiceType::data;
  return type <= 11;
}
bool encode_ie(Writer& out, Direction, const ServiceType& ie) noexcept {
  out.u8(raw(ie));
  return raw(ie) <= 6;
}

bool decode_ie(Octets in, Direction, UsageSetting& ie) noexcept {
  Reader reader(in);
  ie = static_cast<UsageSetting>(reader.u8() & 1);
  return reader.ok();
}
bool encode_ie(Writer& out, Direction, const UsageSetting& ie) noexcept {
  out.u8(raw(ie));
  return raw(ie) <= 1;
}

bool decode_ie(Octets in, Direction, DrxCycle& ie) noexcept {
  Reader reader(in);
  const unsigned value = reader.u8() & 0x0F;
  ie = value <= 4 ? static_cast<DrxCycle>(value) : DrxCycle::not_specified;
  return reader.ok();
}
bool encode_ie(Writer& out, Direction, const DrxCycle& ie) noexcept {
  out.u8(raw(ie));
  return raw(ie) <= 4;
}

bool decode_ie(Octets in, Direction, PduSessionSet& ie) noexcept {
  Reader reader(in);
  const unsigned low = reader.u8();  // PSI(7) to PSI(0)
  const unsigned high = reader.u8();
  ie.bits = static_cast<uint16_t>((high << 8 | low) & 0xFFFEU);
  return reader.ok();
}
bool encode_ie(Writer& out, Direction, const PduSessionSet& ie) noexcept {
  out.u8(ie.bits & 0xFFU);
  out.u8(static_cast<uint32_t>(ie.bits) >> 8);
  return (ie.bits & 1) == 0;
}

bool decode_ie(Octets in, Direction, ReactivationErrors& ie) noexcept {
  Reader reader(in);
  ie.clear();
  while (reader.left() > 0 && !ie.full()) {
    const uint8_t id = reader.u8();
    ie.push_back({id, read_mm_cause(reader)});
  }
  return reader.ok() && !ie.empty();
}
bool encode_ie(Writer& out, Direction, const ReactivationErrors& ie) noexcept {
  for (const ReactivationError& error : ie) {
    out.u8(error.pdu_session_id);
    out.u8(raw(error.cause));
  }
  return !ie.empty();
}

bool decode_ie(Octets in, Direction, NetworkFeatureSupport& ie) noexcept {
  Reader reader(in);
  const uint8_t octet = reader.u8();
  ie.ims_voice_3gpp = test(octet, 0);
  ie.ims_voice_non_3gpp = test(octet, 1);
  ie.emergency_services = octet >> 2 & 3;
  ie.emergency_fallback = octet >> 4 & 3;
  ie.interworking_without_n26 = test(octet, 6);
  ie.mps_valid = test(octet, 7);
  const bool ok = reader.ok();
  ie.octet4 = reader.left() > 0 ? reader.u8() : uint8_t{0};
  ie.octet5 = reader.left() > 0 ? reader.u8() : uint8_t{0};
  return ok;
}
bool encode_ie(Writer& out, Direction, const NetworkFeatureSupport& ie) noexcept {
  out.u8(bit(ie.mps_valid, 7) | bit(ie.interworking_without_n26, 6) |
         static_cast<uint32_t>(ie.emergency_fallback) << 4 |
         static_cast<uint32_t>(ie.emergency_services) << 2 | bit(ie.ims_voice_non_3gpp, 1) |
         bit(ie.ims_voice_3gpp, 0));
  if (ie.octet4 != 0 || ie.octet5 != 0) {
    out.u8(ie.octet4);
    out.u8(ie.octet5);
  }
  return ie.emergency_services <= 3 && ie.emergency_fallback <= 3;
}

bool decode_ie(Octets in, Direction, ConfigurationUpdateIndication& ie) noexcept {
  ie = {test(in[0], 0), test(in[0], 1)};
  return true;
}
bool encode_ie(Writer& out, Direction, const ConfigurationUpdateIndication& ie) noexcept {
  out.u8(bit(ie.registration_requested, 1) | bit(ie.acknowledgement_requested, 0));
  return true;
}

bool decode_ie(Octets in, Direction, UeSecurityCapability& ie) noexcept {
  const size_t size = std::min(in.size(), ie.octets.size());
  ie = {};
  std::copy_n(in.begin(), size, ie.octets.begin());
  ie.size = static_cast<uint8_t>(size);
  // Octets 5 and 6, 7 and 8, 9 and 10 come in pairs.
  return size >= 2 && size % 2 == 0;
}
bool encode_ie(Writer& out, Direction, const UeSecurityCapability& ie) noexcept {
  if (ie.size < 2 || ie.size > ie.octets.size() || ie.size % 2 != 0) {
    return false;
  }
  out.octets(BytesView(ie.octets).first(ie.size));
  return true;
}

bool decode_ie(Octets in, Direction, SecurityAlgorithms& ie) noexcept {
  Reader reader(in);
  const uint8_t octet = reader.u8();
  ie = {static_cast<uint8_t>(octet >> 4), static_cast<uint8_t>(octet & 0x0F)};
  return reader.ok() && ie.ciphering <= 7 && ie.integrity <= 7;
}
bool encode_ie(Writer& out, Direction, const SecurityAlgorithms& ie) noexcept {
  out.u8(static_cast<uint32_t>(ie.ciphering) << 4 | ie.integrity);
  return ie.ciphering <= 7 && ie.integrity <= 7;
}

bool decode_ie(Octets in, Direction, AdditionalSecurityInformation& ie) noexcept {
  Reader reader(in);
  const uint8_t octet = reader.u8();
  ie = {test(octet, 0), test(octet, 1)};
  return reader.ok();
}
bool encode_ie(Writer& out, Direction, const AdditionalSecurityInformation& ie) noexcept {
  out.u8(bit(ie.retransmit_initial_message, 1) | bit(ie.horizontal_derivation, 0));
  return true;
}

bool decode_ie(Octets in, Direction, ImeisvRequest& ie) noexcept {
  ie = (in[0] & 7) == 1 ? ImeisvRequest::requested : ImeisvRequest::not_requested;
  return true;
}
bool encode_ie(Writer& out, Direction, const ImeisvRequest& ie) noexcept {
  out.u8(raw(ie));
  return raw(ie) <= 1;
}

namespace {
constexpr bool is_payload_type(unsigned value) noexcept {
  return (value >= 1 && value <= 10) || value == 15;
}
}  // namespace

bool decode_ie(Octets in, Direction, PayloadType& ie) noexcept {
  ie = static_cast<PayloadType>(in[0]);
  return is_payload_type(in[0]);
}
bool encode_ie(Writer& out, Direction, const PayloadType& ie) noexcept {
  out.u8(raw(ie));
  return is_payload_type(raw(ie));
}

bool decode_ie(Octets in, Direction, RequestKind& ie) noexcept {
  const unsigned kind = in[0] & 7;
  // A network without MA PDU sessions, as ours, takes 6 for an initial request.
  const bool initial = kind == 0 || kind == static_cast<unsigned>(RequestKind::ma_pdu);
  ie = initial ? RequestKind::initial : static_cast<RequestKind>(kind);
  return kind != 7;
}
bool encode_ie(Writer& out, Direction, const RequestKind& ie) noexcept {
  out.u8(raw(ie));
  return raw(ie) >= 1 && raw(ie) <= 6;
}

// --- 9.11.4 --------------------------------------------------------------------------------------

bool decode_ie(Octets in, Direction, PduSessionType& ie) noexcept {
  const unsigned type = in[0] & 7;
  ie = type >= 1 && type <= 5 ? static_cast<PduSessionType>(type) : PduSessionType::ipv4v6;
  return type != 7;
}
bool encode_ie(Writer& out, Direction, const PduSessionType& ie) noexcept {
  out.u8(raw(ie));
  return raw(ie) >= 1 && raw(ie) <= 5;
}

bool decode_ie(Octets in, Direction direction, SscMode& ie) noexcept {
  const unsigned mode = in[0] & 7;
  // The network takes the unused values 4 to 6 for modes 1 to 3.
  ie = static_cast<SscMode>(mode > 3 ? mode - 3 : mode);
  return mode >= 1 && mode <= (direction == Direction::ul ? 6U : 3U);
}
bool encode_ie(Writer& out, Direction, const SscMode& ie) noexcept {
  out.u8(raw(ie));
  return raw(ie) >= 1 && raw(ie) <= 3;
}

bool decode_ie(Octets in, Direction, AllowedSscModes& ie) noexcept {
  ie = {test(in[0], 0), test(in[0], 1), test(in[0], 2)};
  return true;
}
bool encode_ie(Writer& out, Direction, const AllowedSscModes& ie) noexcept {
  out.u8(bit(ie.mode3, 2) | bit(ie.mode2, 1) | bit(ie.mode1, 0));
  return true;
}

bool decode_ie(Octets in, Direction, UpIntegrityRates& ie) noexcept {
  Reader reader(in);
  const auto rate = [](uint8_t value) {
    return value == 1 || value == 255 ? static_cast<UpIntegrityRate>(value)
                                      : UpIntegrityRate::kbps_64;
  };
  ie.ul = rate(reader.u8());
  ie.dl = rate(reader.u8());
  return reader.ok();
}
bool encode_ie(Writer& out, Direction, const UpIntegrityRates& ie) noexcept {
  out.u8(raw(ie.ul));
  out.u8(raw(ie.dl));
  const auto valid = [](UpIntegrityRate rate) { return raw(rate) <= 1 || raw(rate) == 255; };
  return valid(ie.ul) && valid(ie.dl);
}

namespace {
// The UE only suggests an interface identifier.
constexpr bool is_pdu_address(PduSessionType type, Direction direction) noexcept {
  return type == PduSessionType::ipv6 ||
         (direction == Direction::dl &&
          (type == PduSessionType::ipv4 || type == PduSessionType::ipv4v6));
}
}  // namespace

bool decode_ie(Octets in, Direction direction, PduAddress& ie) noexcept {
  Reader reader(in);
  const uint8_t head = reader.u8();
  ie = {};
  ie.type = static_cast<PduSessionType>(head & 7);
  if (!is_pdu_address(ie.type, direction)) {
    return false;
  }
  if (ie.type != PduSessionType::ipv4) {
    ie.interface_id = reader.array<8>();
  }
  if (ie.type != PduSessionType::ipv6) {
    ie.ipv4.addr = reader.u32();
  }
  if (test(head, 3)) {
    ie.smf_link_local = reader.array<16>();
  }
  return reader.ok();
}
bool encode_ie(Writer& out, Direction direction, const PduAddress& ie) noexcept {
  out.u8(bit(ie.smf_link_local.has_value(), 3) | raw(ie.type));
  if (ie.type != PduSessionType::ipv4) {
    out.octets(ie.interface_id);
  }
  if (ie.type != PduSessionType::ipv6) {
    out.u32(ie.ipv4.addr);
  }
  if (ie.smf_link_local) {
    out.octets(*ie.smf_link_local);
  }
  return is_pdu_address(ie.type, direction) && !(ie.smf_link_local && direction == Direction::ul);
}

bool decode_ie(Octets in, Direction, AlwaysOnIndication& ie) noexcept {
  ie = static_cast<AlwaysOnIndication>(in[0] & 1);
  return true;
}
bool encode_ie(Writer& out, Direction, const AlwaysOnIndication& ie) noexcept {
  out.u8(raw(ie));
  return raw(ie) <= 1;
}
bool decode_ie(Octets in, Direction, AlwaysOnRequest& ie) noexcept {
  ie = static_cast<AlwaysOnRequest>(in[0] & 1);
  return true;
}
bool encode_ie(Writer& out, Direction, const AlwaysOnRequest& ie) noexcept {
  out.u8(raw(ie));
  return raw(ie) <= 1;
}

bool decode_ie(Octets in, Direction, MaxPacketFilters& ie) noexcept {
  Reader reader(in);
  ie.count = static_cast<uint16_t>(reader.u16() >> 5);
  return reader.ok() && ie.count >= 17 && ie.count <= 1024;
}
bool encode_ie(Writer& out, Direction, const MaxPacketFilters& ie) noexcept {
  out.u16(static_cast<uint32_t>(ie.count) << 5);
  return ie.count >= 17 && ie.count <= 1024;
}

bool decode_ie(Octets in, Direction, ReattemptIndicator& ie) noexcept {
  Reader reader(in);
  const uint8_t octet = reader.u8();
  ie = {test(octet, 0), test(octet, 1)};
  return reader.ok();
}
bool encode_ie(Writer& out, Direction, const ReattemptIndicator& ie) noexcept {
  out.u8(bit(ie.not_in_equivalent_plmn, 1) | bit(ie.not_in_s1_mode, 0));
  return true;
}

bool decode_ie(Octets in, Direction, BitRates& ie) noexcept {
  Reader reader(in);
  ie.dl = decode_bit_rate(reader);
  ie.ul = decode_bit_rate(reader);
  return reader.ok();
}
bool encode_ie(Writer& out, Direction, const BitRates& ie) noexcept {
  encode_bit_rate(out, ie.dl);
  encode_bit_rate(out, ie.ul);
  return true;
}

bool decode_ie(Octets in, Direction direction, Pco& ie) noexcept {
  ie.contents = in;
  PcoReader reader(ie, direction);
  PcoUnit unit;
  while (reader.next(unit)) {
  }
  return reader.ok();
}
bool encode_ie(Writer& out, Direction direction, const Pco& ie) noexcept {
  Pco checked;
  if (!decode_ie(ie.contents, direction, checked)) {
    return false;
  }
  out.octets(ie.contents);
  return true;
}

}  // namespace gstack::core::nas::detail
