#pragma once

#include "core/udm/store/store.h"

namespace gstack::core::udm {

// The SUPI of a SUCI, with the home network keys of the store. A SUCI that cannot be opened is
// logged, since the UE is only told #9. Errors: those of core::deconceal(), and io_error: the
// database failed or holds an unusable key.
Result<Supi> deconceal(SubscriberStore& store, const Suci& suci);

}  // namespace gstack::core::udm
