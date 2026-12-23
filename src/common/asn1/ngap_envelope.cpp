#include "common/asn1/ngap_envelope.h"

#include <ngap_InitiatingMessage.h>
#include <ngap_SuccessfulOutcome.h>
#include <ngap_UnsuccessfulOutcome.h>

namespace gstack::asn1 {
namespace {

Error envelope_error(const char* what) {
  return Error{Errc::parse_error, std::string("NGAP-PDU: ") + what};
}

// Length of the open type that starts with the length determinant of X.691 (02/2021) 11.9, in
// octets with all determinants; 0 if `in` ends before it does.
size_t open_type_size(std::span<const uint8_t> in) {
  constexpr size_t kFragment = 16384;
  size_t at = 0;
  while (at < in.size()) {
    const size_t first = in[at];
    size_t length = 0;
    if ((first & 0x80U) == 0) {
      length = 1 + first;
    } else if ((first & 0x40U) == 0) {
      if (at + 1 >= in.size()) return 0;
      length = 2 + ((first & 0x3fU) << 8 | in[at + 1]);
    } else {
      const size_t fragments = first & 0x3fU;
      if (fragments < 1 || fragments > 4) return 0;
      length = 1 + fragments * kFragment;
    }
    if (length > in.size() - at) return 0;
    at += length;
    if ((first & 0xc0U) != 0xc0U) return at;
  }
  return 0;
}

// The generated selector looks the message type up in NGAP-ELEMENTARY-PROCEDURES.
template <class Message>
bool is_defined(const asn_TYPE_descriptor_t& type, ngap_ProcedureCode_t procedure_code) {
  Message message{};
  message.procedureCode = procedure_code;
  constexpr size_t kValue = 2;  // SEQUENCE { procedureCode, criticality, value }
  return type.elements[kValue].type_selector(&type, &message).presence_index != 0;
}

}  // namespace

// NGAP-PDU is an extensible CHOICE of three SEQUENCEs without optional fields. ALIGNED PER puts
// the extension bit and the index into the first octet, procedureCode (0..255) into the second,
// criticality into the top bits of the third, and the message as an open type behind them.
Result<NgapEnvelope> read_ngap_envelope(std::span<const uint8_t> pdu) {
  constexpr size_t kHeader = 3;
  if (pdu.size() <= kHeader) return envelope_error("envelope is truncated");
  const unsigned type = pdu[0] >> 5U;
  const unsigned criticality = pdu[2] >> 6U;
  if (type > ngap_TriggeringMessage_unsuccessful_outcome) {
    return envelope_error("unknown type of message");
  }
  if (criticality > ngap_Criticality_notify) return envelope_error("invalid criticality");
  if (open_type_size(pdu.subspan(kHeader)) != pdu.size() - kHeader) {
    return envelope_error("message does not fill the PDU");
  }
  return NgapEnvelope{pdu[1], type, criticality};
}

bool is_unknown_ngap_procedure(std::span<const uint8_t> pdu) {
  const auto envelope = read_ngap_envelope(pdu);
  if (!envelope) return false;
  const ngap_ProcedureCode_t code = envelope.value().procedure_code;
  switch (envelope.value().triggering_message) {
    case ngap_TriggeringMessage_initiating_message:
      return !is_defined<ngap_InitiatingMessage_t>(asn_DEF_ngap_InitiatingMessage, code);
    case ngap_TriggeringMessage_successful_outcome:
      return !is_defined<ngap_SuccessfulOutcome_t>(asn_DEF_ngap_SuccessfulOutcome, code);
    default:
      return !is_defined<ngap_UnsuccessfulOutcome_t>(asn_DEF_ngap_UnsuccessfulOutcome, code);
  }
}

}  // namespace gstack::asn1
