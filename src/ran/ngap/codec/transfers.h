#pragma once

#include <OCTET_STRING.h>

#include <optional>
#include <vector>

#include "ran/ngap/codec/messages.h"

namespace gstack::ran::ngap {

// What the transfers of a request add to the message around them.
struct TransferNotes {
  Findings findings;
  std::vector<IeDiagnostic> ignored;
};

// Read what the SMF says about one PDU session into `out`, which has its id already. A transfer is
// a container of its own: its abstract syntax errors (10.3) fail the session, not the message,
// because the answer has a transfer with Cause and Criticality Diagnostics for each session
// (TS 38.413 V17.15.0 9.3.4.16, 9.3.4.17). The abnormal conditions of 8.2.1.4 and 8.2.3.4 that show
// in the transfer alone are checked too. The return value refuses the session; `out` is then to be
// dropped.
// A transfer that cannot be decoded does not get here from decode(): asn1::decode_aper() checks the
// contents of OCTET STRING (CONTAINING ...), so the whole message is a transfer syntax error
// (10.2).
std::optional<Findings::Session> read_transfer(const OCTET_STRING_t& in, SessionSetup& out,
                                               TransferNotes& notes);
std::optional<Findings::Session> read_transfer(const OCTET_STRING_t& in, SessionModify& out,
                                               std::vector<Qfi>& flows_without_qos,
                                               TransferNotes& notes);

}  // namespace gstack::ran::ngap
