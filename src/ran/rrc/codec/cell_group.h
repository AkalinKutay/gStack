#pragma once

#include <rrc_CellGroupConfig.h>

#include "ran/api/config.h"
#include "ran/rrc/codec/fields.h"
#include "ran/rrc/codec/messages.h"

namespace gstack::ran::rrc {

// CellGroupConfig of an RRCSetup: `config` has SRB1 as its only channel.
void set_cell_group(rrc_CellGroupConfig_t& group, const CellConfig& cell, const UeL2Config& config,
                    Faults& faults);

// The difference between message.current.l2 and message.next.l2. false: there is none, so the
// message goes without a masterCellGroup.
bool set_cell_group(rrc_CellGroupConfig_t& group, const CellConfig& cell,
                    const Reconfiguration& message, Faults& faults);

}  // namespace gstack::ran::rrc
