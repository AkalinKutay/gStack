#pragma once

#include <cstdint>
#include <optional>

#include "ran/api/config.h"
#include "ran/api/ngap.h"
#include "ran/api/ue_config.h"
#include "ran/rrc/ue/bearers.h"

namespace gstack::ran::rrc {

// More UEs would share PUCCH resources (ran-protocols.md 2.13).
inline constexpr uint8_t kMaxPucchIndex = 35;

// What the UE gets in the RRCSetup: SRB1 and its own resources on the PDCCH and in UL, without
// anything that depends on its capabilities. pucch_index: u of 2.13.
UeL2Config make_setup_config(const CellConfig& cell, uint8_t pucch_index, uint16_t srb1_epoch);

// The present configuration for other bearers. capabilities: nullopt leaves the MCS tables as they
// are; srb2_epoch: nullopt if there is no SRB2.
UeL2Config make_config(const UeL2Config& present, const std::optional<UeCapabilities>& capabilities,
                       const Bearers& bearers, std::optional<uint16_t> srb2_epoch,
                       const std::optional<Ambr>& ue_ambr);

}  // namespace gstack::ran::rrc
