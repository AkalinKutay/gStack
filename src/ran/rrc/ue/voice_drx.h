#pragma once

#include <cstdint>

#include "ran/api/ue_config.h"
#include "ran/rrc/ue/bearers.h"

// DRX for a UE that has a call and nothing else to do (ran-protocols.md 2.11).
namespace gstack::ran::rrc {

// There is a flow of 5QI 1 and no other one with a guaranteed rate.
bool is_voice_call(const Bearers& bearers);

// The DRBs whose data wants a UE that always listens: all but those of 5QI 1 and 5. bit = DrbId
uint32_t data_drbs(const Bearers& bearers);

// For a UE with this configuration. A UE sends its periodic CSI and SRS in the Active Time only
// (TS 38.321 V17.15.0 5.7), so on-duration starts where both fall into it in every cycle.
DrxConfig voice_drx(const UeL2Config& config);

}  // namespace gstack::ran::rrc
