#pragma once

#include <cstdint>
#include <optional>
#include <span>

#include "common/result.h"
#include "ran/rrc/codec/messages.h"

// UL-CCCH and UL-DCCH messages (ran-protocols.md 6.3). What a later release adds to them is
// skipped. Errc::parse_error: a broken message; Errc::unsupported: a message or a critical
// extension that the gNB does not use, named in the text.
namespace gstack::ran::rrc {

Result<UlCcchMessage> decode_ul_ccch(std::span<const uint8_t> pdu);
Result<UlDcchMessage> decode_ul_dcch(std::span<const uint8_t> pdu);

// The 5G-S-TMSI, which comes whole in the SetupComplete or in two parts. nullopt: the UE has none
// that this network could know.
std::optional<FiveGSTmsi> s_tmsi_of(const SetupRequest& request, const SetupComplete& complete);

}  // namespace gstack::ran::rrc
