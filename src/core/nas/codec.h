#pragma once

#include "core/nas/messages.h"
#include "core/nas/tables.h"

// Decoder and encoder of plain 5GMM and 5GSM messages, TS 24.501 V17.18.1. They know no state, no
// timers and no security, and allocate nothing: a decoded message views the PDU.
namespace gstack::core::nas {

// The message is not processed. network_reaction() says what the standard wants instead.
enum class DecodeErrc : uint8_t {
  too_short,               // no complete message type
  unknown_protocol,        // neither 5GMM nor, for the 5GSM decoder, 5GSM
  security_protected,      // a 5GMM message with a security header where a plain one is expected
  pti_reserved,            // 255
  pti_unassigned,          // 0 in a message that needs an assigned one
  pti_mismatch,            // not in use; found by the SMF, see answers_pti()
  invalid_pdu_session_id,  // 5GSM header: 0 or above 15
  unknown_message_type,    // not implemented, or not defined for this direction
  mandatory_ie_error,
  comprehension_required,  // unknown or out of sequence element that must be understood
  conditional_ie_error,
  semantic_error  // found by the procedure
};

struct DecodeError {
  DecodeErrc code = DecodeErrc::too_short;
  uint8_t iei = 0;           // of the element at fault; 0: in the imperative part, or none
  const char* ie = nullptr;  // its name in the table, if it has one
  uint8_t message_type = 0;  // as far as it was read, like the header
  SmHeader header{};         // 5GSM only
};

// An element that was skipped; the rest of the message counts.
enum class IgnoreReason : uint8_t {
  unknown_optional_ie,
  out_of_sequence,
  repeated_ie,
  optional_ie_syntax_error
};
struct IgnoredIe {
  uint8_t iei = 0;
  IgnoreReason reason = IgnoreReason::unknown_optional_ie;
  friend constexpr bool operator==(const IgnoredIe&, const IgnoredIe&) = default;
};

// message: UplinkMm, DownlinkMm, UplinkSm or DownlinkSm
template <class Message>
struct Decoded {
  std::optional<Message> message{};  // empty: error
  DecodeError error{};
  StaticVector<IgnoredIe, 8> ignored{};  // the first ones, for the log
  explicit operator bool() const noexcept { return message.has_value(); }
};

// uplink: sent by the UE. A message type of the other direction is an unknown one (7.4).
Decoded<UplinkMm> decode_uplink_mm(BytesView pdu) noexcept;
Decoded<DownlinkMm> decode_downlink_mm(BytesView pdu) noexcept;
Decoded<UplinkSm> decode_uplink_sm(BytesView pdu) noexcept;
Decoded<DownlinkSm> decode_downlink_sm(BytesView pdu) noexcept;

// Reaction of the network to an uplink message, TS 24.501 clause 7
enum class Reaction : uint8_t {
  ignore,
  status,  // 5GMM STATUS or 5GSM STATUS, by the protocol of the message
  reject   // the REJECT of the PDU SESSION ... REQUEST
};
struct NetworkReaction {
  Reaction reaction = Reaction::ignore;
  uint8_t cause = 0;  // 5GMM or 5GSM cause
  friend constexpr bool operator==(const NetworkReaction&, const NetworkReaction&) = default;
};
NetworkReaction network_reaction(const DecodeError&) noexcept;

// 7.3.1 a: messages whose PTI must be the one of a command in progress, else pti_mismatch
constexpr bool answers_pti(SmType type) noexcept {
  return type == SmType::modification_complete || type == SmType::release_complete ||
         type == SmType::modification_command_reject;
}

namespace detail {

struct EncodeInput {
  const MessageInfo& info;
  const void* message;
  uint8_t type;
  const SmHeader* sm_header;  // null: 5GMM
};
// Null, or the name of the element that has no coding or breaks its length limits
const char* encode(const EncodeInput&, Writer&) noexcept;

template <class Message>
EncodeInput encode_input(const Message& message) noexcept {
  const SmHeader* header = nullptr;
  if constexpr (requires { message.header; }) {
    header = &message.header;
  }
  return {Message::kInfo, &message, static_cast<uint8_t>(Message::kType), header};
}

}  // namespace detail

// The size of the plain message. invalid_argument names an element without a coding or beyond its
// length limits.
template <class Message>
Result<size_t> encoded_size(const Message& message) {
  Writer writer({});
  if (const char* element = detail::encode(detail::encode_input(message), writer)) {
    return Error{Errc::invalid_argument, element};
  }
  return writer.size();
}
// Writes the plain message and returns its size; no_resource: out is too small.
template <class Message>
Result<size_t> encode(const Message& message, std::span<uint8_t> out) {
  Writer writer(out);
  if (const char* element = detail::encode(detail::encode_input(message), writer)) {
    return Error{Errc::invalid_argument, element};
  }
  if (!writer.fits()) {
    return Error{Errc::no_resource, "buffer too small for the message"};
  }
  return writer.size();
}
// Appends the plain message, for example to NasPduBuffer::data after its headroom.
template <class Message>
Result<void> append(const Message& message, Bytes& out) {
  const Result<size_t> size = encoded_size(message);
  if (!size) {
    return size.error();
  }
  const size_t start = out.size();
  out.resize(start + size.value());
  Writer writer(std::span<uint8_t>(out).subspan(start));
  detail::encode(detail::encode_input(message), writer);
  return {};
}

}  // namespace gstack::core::nas
