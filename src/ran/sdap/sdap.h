#pragma once

#include <memory>

#include "ran/api/interfaces.h"

// SDAP of the gNB: TS 37.324 V17.0.0, ran-protocols.md 5. One object serves all PDU sessions and
// belongs to one thread, ran-up.
//
// In DL a flow is on the DRB that set_drb() named last for it; a DRB that loses the flow by its own
// set_drb() or by remove_drb() leaves it to the default DRB. In UL a DRB carries the flows of its
// own mask, so while a flow moves both DRBs take it. The DRBs of a UE are removed before the next
// UE with its index gets one.
namespace gstack::ran {

std::unique_ptr<ISdap> make_sdap();

}  // namespace gstack::ran
