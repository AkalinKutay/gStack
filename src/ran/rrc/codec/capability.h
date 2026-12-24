#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "common/result.h"
#include "ran/api/ue_config.h"
#include "ran/rrc/codec/messages.h"

// UE radio capabilities (ran-protocols.md 6.4, 6.8.4). They stay octets; only what the gNB uses is
// read. A later release may extend them anywhere: what this one does not define is skipped.
namespace gstack::ran::rrc {

// Reads a UE-NR-Capability (RatCapability::Rat::Nr). band: the one of the cell; its pusch-256QAM
// and its MIMO layers count.
Result<UeCapabilities> read_capabilities(std::span<const uint8_t> container, uint16_t band);

// The UERadioCapability of NGAP is an RRC message of its own, UERadioAccessCapabilityInformation
// (TS 38.413 V17.15.0 9.3.1.74, TS 38.331 V17.18.0 11.2.2).
Result<Bytes> encode_radio_capability(std::span<const RatCapability> rats);
Result<std::vector<RatCapability>> decode_radio_capability(std::span<const uint8_t> octets);

}  // namespace gstack::ran::rrc
