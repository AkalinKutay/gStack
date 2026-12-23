#pragma once

#include <ngap_Criticality.h>
#include <ngap_ProcedureCode.h>
#include <ngap_TriggeringMessage.h>

#include <cstdint>
#include <span>

#include "common/result.h"

namespace gstack::asn1 {

// The part of an NGAP PDU in front of the message. It can be read when the procedure is unknown,
// and holds what an Error Indication then reports in its Criticality Diagnostics
// (TS 38.413 V17.15.0 10.3.4.1). The types are those of ngap_CriticalityDiagnostics.
struct NgapEnvelope {
  ngap_ProcedureCode_t procedure_code;
  ngap_TriggeringMessage_t triggering_message;
  ngap_Criticality_t procedure_criticality;
};

// Errc::parse_error: the envelope itself is damaged or the PDU is not complete.
Result<NgapEnvelope> read_ngap_envelope(std::span<const uint8_t> pdu);

// True if the envelope is complete and this release has no such message: the procedure code is
// unknown or the procedure has no message of this type.
bool is_unknown_ngap_procedure(std::span<const uint8_t> pdu);

}  // namespace gstack::asn1
