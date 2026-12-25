#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "common/result.h"
#include "ran/ngap/codec/messages.h"

// NGAP between its octets and messages.h (ran-protocols.md 7.2, 8.3). Runs in ran-cp and allocates.
namespace gstack::ran::ngap {

// What TS 38.413 V17.15.0 10 makes of a PDU from the AMF.
struct Received {
  struct Header {
    Procedure procedure;  // may be a number that Procedure does not have
    TriggeringMessage type;
    Criticality criticality;
  };
  std::optional<Header> header;  // nullopt: not even that was readable

  // To be carried out. nullopt: do not execute the procedure; if the header is that of an outcome,
  // the procedure that the gNB started has failed (local error handling).
  std::optional<DownlinkMessage> message;

  // An answer that needs nobody else: the failure message of the procedure or an ERROR INDICATION.
  // About a UE it goes out when the requests before it are answered. Both this and `message` are
  // there if the AMF must hear of an IE that was left out and the procedure has no answer that
  // could tell it; otherwise the message has it in its findings.
  std::optional<UplinkMessage> reply;

  // As far as the PDU had them. An AP ID error comes before the reply (10.5, 10.6): whoever finds
  // one sends an ERROR INDICATION with its cause instead.
  std::optional<AmfUeId> amf_ue_id;
  std::optional<RanUeId> ran_ue_id;

  std::vector<IeDiagnostic> ignored;  // IEs left out without a report; for the log
};

Received decode(std::span<const uint8_t> pdu);

// Errc::invalid_argument: the message violates TS 38.413, e.g. an empty list of slices or a node
// name of more than 150 characters.
Result<Bytes> encode(const UplinkMessage& message);

}  // namespace gstack::ran::ngap
