#include "core/nas/codec.h"

namespace gstack::core::nas {
namespace {

constexpr uint8_t kMmProtocol = 0x7E;  // TS 24.007 V17.5.0 table 11.2.3.1.1A.1
constexpr uint8_t kSmProtocol = 0x2E;

using IgnoredList = StaticVector<IgnoredIe, 8>;

void note(IgnoredList& ignored, uint8_t iei, IgnoreReason reason) noexcept {
  static_cast<void>(ignored.try_push_back({iei, reason}));
}

DecodeError element_error(DecodeErrc code, uint8_t iei, const char* name) noexcept {
  return {code, iei, name, 0, {}};
}

constexpr bool has_long_length(Format format) noexcept {
  return format == Format::lv_e || format == Format::tlv_e;
}
constexpr bool has_length(Format format) noexcept {
  return format == Format::lv || format == Format::tlv || has_long_length(format);
}

struct Element {
  Octets value;
  uint32_t size = 0;      // whole element, as in the tables
  bool complete = false;  // false: the message ends before the element does
};
// The IEI has been read.
Element read_element(Reader& in, Format format, uint32_t size_of_fixed) noexcept {
  const bool has_iei = format >= Format::half_tv;
  const uint32_t iei_size = has_iei ? 1 : 0;
  uint32_t value_size = size_of_fixed - iei_size;
  uint32_t length_size = 0;
  if (has_length(format)) {
    length_size = has_long_length(format) ? 2 : 1;
    value_size = has_long_length(format) ? in.u16() : in.u8();
  }
  const Octets value = in.octets(value_size);
  return {value, iei_size + length_size + value_size, in.ok()};
}

// TS 24.007 11.2.4: how to skip an element that the message does not have
constexpr Format unknown_format(uint8_t iei) noexcept {
  return (iei & 0x80) != 0 ? Format::half_tv : (iei & 0x70) == 0x70 ? Format::tlv_e : Format::tlv;
}
// TS 24.007 11.2.5
constexpr bool must_be_understood(uint8_t iei) noexcept {
  return (iei & 0xF0) == 0 || (iei & 0xFE) == 0x7E;
}

// 7.7.2: the messages have at most one conditional element.
const IeRow* missing_conditional(const MessageInfo& info, const void* message) noexcept {
  if (info.conditions_met == nullptr || info.conditions_met(message)) {
    return nullptr;
  }
  const auto row = std::find_if(info.ies.begin(), info.ies.end(), [](const IeRow& ie) {
    return ie.presence == Presence::conditional;
  });
  GSTACK_ASSERT(row != info.ies.end());
  return &*row;
}

bool decode_value(const IeRow& row, void* message, Element element, Direction direction) noexcept {
  if (!element.complete || element.size < row.min) {
    return false;
  }
  if (element.size > row.max) {  // not an error, TS 24.007 11.4.2
    element.value = element.value.first(element.value.size() - (element.size - row.max));
  }
  return row.decode(message, element.value, direction);
}

// Empty: the elements are fine.
std::optional<DecodeError> decode_elements(const MessageInfo& info, void* message, Reader in,
                                           Direction direction, IgnoredList& ignored) noexcept {
  const std::span<const IeRow> rows = info.ies;
  size_t row = 0;

  // Imperative part (7.5.1 a)
  bool high_half = false;
  uint8_t halves = 0;
  for (; row < rows.size() && rows[row].iei == 0; ++row) {
    const IeRow& ie = rows[row];
    bool valid = false;
    if (ie.format == Format::half_v) {
      if (!high_half) {
        halves = in.u8();
      }
      const uint8_t half = high_half ? halves >> 4 : halves & 0x0F;
      high_half = !high_half;
      valid = in.ok() && (ie.decode == nullptr || ie.decode(message, Octets(&half, 1), direction));
    } else {
      valid = decode_value(ie, message, read_element(in, ie.format, ie.min), direction);
    }
    if (!valid) {
      return element_error(DecodeErrc::mandatory_ie_error, 0, ie.name);
    }
  }

  // Non-imperative part. next: the first row that is still in sequence
  size_t next = row;
  uint64_t seen = 0;
  GSTACK_ASSERT(rows.size() <= 64);
  while (in.left() > 0) {
    const uint8_t octet = in.u8();
    size_t index = row;
    while (index < rows.size() && rows[index].iei != (octet & 0x80 ? octet & 0xF0 : octet)) {
      ++index;
    }
    if (index == rows.size()) {
      const bool half = (octet & 0x80) != 0;
      if (!half) {
        read_element(in, unknown_format(octet), 0);
      }
      if (must_be_understood(octet)) {
        return element_error(DecodeErrc::comprehension_required, octet, nullptr);
      }
      note(ignored, octet, IgnoreReason::unknown_optional_ie);
      continue;
    }

    const IeRow& ie = rows[index];
    Element element;
    uint8_t half = 0;
    if (ie.format == Format::half_tv) {
      half = octet & 0x0F;
      element = {Octets(&half, 1), 1, true};
    } else {
      element = read_element(in, ie.format, ie.min);
    }
    if (index < next) {
      const bool repeated = (seen >> index & 1) != 0;
      if (!repeated && must_be_understood(octet)) {
        return element_error(DecodeErrc::comprehension_required, octet, ie.name);
      }
      note(ignored, ie.iei, repeated ? IgnoreReason::repeated_ie : IgnoreReason::out_of_sequence);
      continue;
    }
    next = index + 1;
    seen |= uint64_t{1} << index;
    if (ie.decode != nullptr && !decode_value(ie, message, element, direction)) {
      if (ie.presence == Presence::conditional) {
        return element_error(DecodeErrc::conditional_ie_error, ie.iei, ie.name);
      }
      note(ignored, ie.iei, IgnoreReason::optional_ie_syntax_error);
    }
  }

  if (const IeRow* const missing = missing_conditional(info, message)) {
    return element_error(DecodeErrc::conditional_ie_error, missing->iei, missing->name);
  }
  return std::nullopt;
}

// Decodes into the alternative with this type. False: there is none.
template <class Message, size_t I = 0>
bool decode_type(uint8_t type, Reader in, Direction direction, Decoded<Message>& out) noexcept {
  if constexpr (I == std::variant_size_v<Message>) {
    return false;
  } else {
    using Alternative = std::variant_alternative_t<I, Message>;
    if (static_cast<uint8_t>(Alternative::kType) != type) {
      return decode_type<Message, I + 1>(type, in, direction, out);
    }
    Alternative* const message = std::get_if<I>(&out.message.emplace(std::in_place_index<I>));
    GSTACK_ASSERT(message != nullptr);
    if constexpr (requires { message->header; }) {
      message->header = out.error.header;
    }
    std::optional<DecodeError> error =
        decode_elements(Alternative::kInfo, message, in, direction, out.ignored);
    if (error) {
      error->message_type = type;
      error->header = out.error.header;
      out.error = *error;
      out.message.reset();
    }
    return true;
  }
}

template <class Message>
Decoded<Message> decode_mm(BytesView pdu, Direction direction) noexcept {
  Decoded<Message> out;
  if (pdu.size() < 3) {
    return out;
  }
  Reader in(pdu);
  const uint8_t protocol = in.u8();
  const uint8_t security_header = in.u8() & 0x0F;
  if (protocol != kMmProtocol) {
    out.error.code = DecodeErrc::unknown_protocol;
    return out;
  }
  if (security_header != 0) {
    out.error.code = DecodeErrc::security_protected;
    return out;
  }
  const uint8_t type = in.u8();
  out.error.message_type = type;
  if (!decode_type(type, in, direction, out)) {
    out.error.code = DecodeErrc::unknown_message_type;
  }
  return out;
}

// 7.3.1: network c, UE e
constexpr bool needs_pti(SmType type, Direction direction) noexcept {
  switch (type) {
    case SmType::establishment_request:
    case SmType::modification_request:
    case SmType::release_request:
      return direction == Direction::ul;
    case SmType::establishment_accept:
    case SmType::establishment_reject:
    case SmType::modification_reject:
    case SmType::release_reject:
      return direction == Direction::dl;
    default:
      return false;
  }
}

template <class Message>
Decoded<Message> decode_sm(BytesView pdu, Direction direction) noexcept {
  Decoded<Message> out;
  if (pdu.size() < 4) {
    return out;
  }
  Reader in(pdu);
  if (in.u8() != kSmProtocol) {
    out.error.code = DecodeErrc::unknown_protocol;
    return out;
  }
  SmHeader& header = out.error.header;
  header.pdu_session_id = in.u8();
  header.pti = in.u8();
  const uint8_t type = in.u8();
  out.error.message_type = type;
  // The order is that of clause 7.
  if (header.pti == 255) {
    out.error.code = DecodeErrc::pti_reserved;
  } else if (header.pti == 0 && needs_pti(static_cast<SmType>(type), direction)) {
    out.error.code = DecodeErrc::pti_unassigned;
  } else if (header.pdu_session_id < 1 || header.pdu_session_id > 15) {
    out.error.code = DecodeErrc::invalid_pdu_session_id;
  } else if (!decode_type(type, in, direction, out)) {
    out.error.code = DecodeErrc::unknown_message_type;
  }
  return out;
}

}  // namespace

Decoded<UplinkMm> decode_uplink_mm(BytesView pdu) noexcept {
  return decode_mm<UplinkMm>(pdu, Direction::ul);
}
Decoded<DownlinkMm> decode_downlink_mm(BytesView pdu) noexcept {
  return decode_mm<DownlinkMm>(pdu, Direction::dl);
}
Decoded<UplinkSm> decode_uplink_sm(BytesView pdu) noexcept {
  return decode_sm<UplinkSm>(pdu, Direction::ul);
}
Decoded<DownlinkSm> decode_downlink_sm(BytesView pdu) noexcept {
  return decode_sm<DownlinkSm>(pdu, Direction::dl);
}

NetworkReaction network_reaction(const DecodeError& error) noexcept {
  const auto type = static_cast<SmType>(error.message_type);
  const auto status = [](SmCause cause) {
    return NetworkReaction{Reaction::status, static_cast<uint8_t>(cause)};
  };
  const auto reject = [](SmCause cause) {
    return NetworkReaction{Reaction::reject, static_cast<uint8_t>(cause)};
  };
  switch (error.code) {
    case DecodeErrc::too_short:           // 7.2.1
    case DecodeErrc::unknown_protocol:    // TS 24.007 11.2.3.1.1A
    case DecodeErrc::security_protected:  // may not be nested, 9.9
    case DecodeErrc::pti_reserved:        // 7.3.1 d
    case DecodeErrc::semantic_error:      // 7.8
      return {};
    case DecodeErrc::pti_unassigned:  // 7.3.1 c
      return status(SmCause::invalid_pti);
    case DecodeErrc::pti_mismatch:  // 7.3.1 a
      return status(SmCause::pti_mismatch);
    case DecodeErrc::invalid_pdu_session_id:  // 7.3.2 a, b, d
      if (type == SmType::modification_request || type == SmType::release_request) {
        return reject(SmCause::invalid_pdu_session_identity);
      }
      return {};
    // From here on 5GMM and 5GSM have the same causes.
    case DecodeErrc::unknown_message_type:  // 7.4
      return status(SmCause::message_type_not_implemented);
    case DecodeErrc::mandatory_ie_error:      // 7.5.1, 7.5.3
    case DecodeErrc::comprehension_required:  // 7.5.1 b, c
      if (type == SmType::establishment_request || type == SmType::modification_request ||
          type == SmType::release_request) {
        return reject(SmCause::invalid_mandatory_information);
      }
      return status(SmCause::invalid_mandatory_information);
    case DecodeErrc::conditional_ie_error:  // 7.7.2 b
      return status(SmCause::conditional_ie_error);
  }
  return {};
}

namespace detail {

const char* encode(const EncodeInput& input, Writer& out) noexcept {
  const Direction direction = input.info.uplink ? Direction::ul : Direction::dl;
  if (input.sm_header != nullptr) {
    out.u8(kSmProtocol);
    out.u8(input.sm_header->pdu_session_id);
    out.u8(input.sm_header->pti);
  } else {
    out.u8(kMmProtocol);
    out.u8(0);  // plain
  }
  out.u8(input.type);

  bool high_half = false;
  uint32_t halves = 0;
  for (const IeRow& ie : input.info.ies) {
    const bool present = ie.present != nullptr && ie.present(input.message);
    if (ie.format == Format::half_v || ie.format == Format::half_tv) {
      std::array<uint8_t, 1> half{};
      Writer value(half);
      if (present && !ie.encode(input.message, value, direction)) {
        return ie.name;
      }
      if (ie.format == Format::half_tv) {
        if (present) {
          out.u8(static_cast<uint32_t>(ie.iei) | half[0]);
        }
      } else {
        // The first one of a pair takes the low bits; a spare one is 0.
        if (high_half) {
          out.u8(halves | static_cast<uint32_t>(half[0]) << 4);
        }
        halves = half[0];
        high_half = !high_half;
      }
      continue;
    }
    if (!present) {
      continue;
    }

    const size_t start = out.size();
    if (ie.iei != 0) {
      out.u8(ie.iei);
    }
    const size_t length_at = out.size();
    if (has_long_length(ie.format)) {
      out.u16(0);
    } else if (has_length(ie.format)) {
      out.u8(0);
    }
    const size_t value_at = out.size();
    if (!ie.encode(input.message, out, direction)) {
      return ie.name;
    }
    const size_t length = out.size() - value_at;
    const size_t size = out.size() - start;
    if (size < ie.min || size > ie.max || length > (has_long_length(ie.format) ? 0xFFFFU : 0xFFU)) {
      return ie.name;
    }
    if (has_long_length(ie.format)) {
      out.set_u16(length_at, static_cast<uint32_t>(length));
    } else if (has_length(ie.format)) {
      out.set_u8(length_at, static_cast<uint32_t>(length));
    }
  }
  const IeRow* const missing = missing_conditional(input.info, input.message);
  return missing != nullptr ? missing->name : nullptr;
}

}  // namespace detail

}  // namespace gstack::core::nas
