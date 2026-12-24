#pragma once

#include <optional>

#include "core/security/api.h"

namespace gstack::core::udm {

// Sequence numbers that are not time-based: SQN = SEQ (43 bits) || IND (5 bits), TS 33.102 V17.0.0
// C.1.1.1 and C.3.2.

// SEQ + 1 and the next IND in turn (C.1.1.2, C.3.4). Empty: SEQ is at its end.
std::optional<Sqn> next_sqn(Sqn sqn) noexcept;

// Whether a USIM with the highest accepted number `sqn_ms` takes `sqn`, whatever its IND: SEQ is
// new for each of the 32 places (C.2.2) and at most 2^28 ahead (C.2.1).
bool usim_accepts(Sqn sqn, Sqn sqn_ms) noexcept;

}  // namespace gstack::core::udm
