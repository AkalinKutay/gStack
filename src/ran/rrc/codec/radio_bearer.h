#pragma once

#include <rrc_RadioBearerConfig.h>

#include "ran/rrc/codec/fields.h"
#include "ran/rrc/codec/messages.h"

namespace gstack::ran::rrc {

// The bearers of message.next against those of message.current. false: nothing changes, so the
// message goes without a radioBearerConfig.
bool set_radio_bearers(rrc_RadioBearerConfig_t& bearers, const Reconfiguration& message,
                       Faults& faults);

}  // namespace gstack::ran::rrc
