#pragma once

#include <cstdint>
#include <span>

#include "common/result.h"
#include "ran/api/config.h"
#include "ran/rrc/codec/messages.h"

// DL-CCCH and DL-DCCH messages (ran-protocols.md 6.3, 6.4). Errc::invalid_argument: a value that
// RRC cannot express, or a change that TS 38.331 V17.18.0 forbids; the text names the field.
namespace gstack::ran::rrc {

// DL-CCCH. `config`: SRB1 and the dedicated configuration of the cell.
Result<Bytes> encode_setup(uint8_t transaction, const CellConfig& cell, const UeL2Config& config);
Result<Bytes> encode_reject(uint8_t wait_s);  // 1-16

// DL-DCCH
Result<Bytes> encode_reestablishment(uint8_t transaction, uint8_t next_hop_chaining_count);
Result<Bytes> encode_security_mode_command(uint8_t transaction, SecurityAlgorithms security);
// Asks for the UE-NR-Capability of one band. The UE may answer in UlMessageSegments.
Result<Bytes> encode_capability_enquiry(uint8_t transaction, uint16_t band);
Result<Bytes> encode_reconfiguration(const CellConfig& cell, const Reconfiguration& message);
Result<Bytes> encode_information_transfer(uint8_t transaction, std::span<const uint8_t> nas);
Result<Bytes> encode_release(uint8_t transaction);  // to RRC_IDLE

}  // namespace gstack::ran::rrc
