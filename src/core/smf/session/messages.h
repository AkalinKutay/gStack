#pragma once

#include <chrono>
#include <optional>
#include <span>

#include "core/nas/messages.h"
#include "core/smf/session/session.h"

// 5GSM messages and N2 setup request of the SMF (core-network.md 1.3, 2.6).
namespace gstack::core::smf {

// What the UE asks for in the Extended PCO
struct PcoRequest {
  bool dns = false;
  bool mtu = false;
  bool pcscf = false;
  bool pcscf_reselection = false;
  bool ims_signalling = false;
};
PcoRequest read_pco(const nas::Pco&);

// nas::Pco::contents of an answer; empty: there is nothing to answer.
Bytes make_pco(std::span<const Ipv4> dns, std::optional<uint16_t> mtu, std::optional<Ipv4> pcscf);

struct AcceptOptions {
  bool only_ipv4 = false;            // the UE asked for IPv4v6: #50
  bool always_on_requested = false;  // answer: not allowed
  BytesView pco;
};
Bytes make_establishment_accept(const Session&, const AcceptOptions&);
Bytes make_establishment_reject(nas::SmHeader, nas::SmCause,
                                std::optional<std::chrono::seconds> back_off);
Bytes make_modification_reject(nas::SmHeader, nas::SmCause);
Bytes make_release_reject(nas::SmHeader, nas::SmCause);
Bytes make_release_command(nas::SmHeader, nas::SmCause);
Bytes make_status(nas::SmHeader, nas::SmCause);
// invalid_argument: a rule or a flow description without a coding
Result<Bytes> make_modification_command(uint8_t pdu_session_id, const Modification&);

// N2: the flows of the session and those of a modification in progress
N2SetupRequest make_setup_request(const Session&);

}  // namespace gstack::core::smf
