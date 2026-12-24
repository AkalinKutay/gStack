#pragma once

#include <optional>

#include "core/nas/codec.h"
#include "core/smf/session/session.h"

// What a 5GSM message of the UE means for a session, before its state counts.
namespace gstack::core::smf {

// Empty: a 5GSM STATUS without a reaction (TS 24.501 V17.18.1 6.5.3)
std::optional<SmEvent> classify(const Session&, const nas::UplinkSm&);

// Answers without a session; empty: the message is ignored.
// TS 24.501 V17.18.1 clause 7
std::optional<Bytes> answer_error(const nas::DecodeError&);
// 6.4.2.6 b, 6.4.3.6 a, 7.3.2 d
std::optional<Bytes> answer_without_session(const nas::UplinkSm&);

// The cause of the REJECT for a request to modify a session: the network alone modifies sessions
// (core-network.md 1.2), but an error in the requested rules or flows has its own cause, 6.4.2.4.1.
nas::SmCause refusal_cause(const nas::ModificationRequest&);

}  // namespace gstack::core::smf
