#pragma once

#include <cstdint>

#include "common/rt/rt_path.h"
#include "ran/api/interfaces.h"

// What a UE has to send, by the classes of ran-protocols.md 2.4.1.
namespace gstack::ran {

// Averaging window of the AMBR (2.4.1) and of a flow that has none (TS 23.501 V17.15.0
// Table 5.7.4-1)
inline constexpr uint32_t kRateWindowMs = 2000;

enum class TrafficClass : uint8_t {
  Signalling,  // A: SRBs; in the UL also a scheduling request, whatever is known of the data
  Late,        // B: GBR or 5QI 5 that has waited more than half of its delay budget
  Guaranteed,  // C: GBR below its GFBR, 5QI 5
  Shared,      // D: GBR between GFBR and MFBR, other non-GBR
  None
};

// The smallest grant after a scheduling request: a long BSR and an RRC message (2.4).
inline constexpr uint32_t kFirstGrantBytes = 128;

struct Demand {
  TrafficClass first = TrafficClass::None;  // the best class with data
  // Order within that class, the lower the sooner: SRB, time that is left in us, priority level
  int64_t order = 0;
  uint8_t shared_priority = 0xFF;  // the best priority level of what is in class D
  // Bytes with headers. Classes A to C, and all classes; not more than MFBR, AMBR and the limit of
  // the integrity protection allow
  uint32_t urgent_bytes = 0, bytes = 0;
};

GSTACK_RT Demand dl_demand(const UeSchedState& ue) noexcept;
// Less what the grants on the air will carry
GSTACK_RT Demand ul_demand(const UeSchedState& ue) noexcept;

}  // namespace gstack::ran
