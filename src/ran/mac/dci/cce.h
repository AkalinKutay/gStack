#pragma once

#include <cstddef>
#include <cstdint>

#include "common/rt/rt_path.h"
#include "common/types.h"
#include "ran/api/types.h"

// CCEs of the PDCCH candidates, TS 38.213 V17.14.0 10.1. The MAC places a DCI on one of them.
namespace gstack::ran {

inline constexpr size_t kMaxCandidates = 8;  // of one level, nrofCandidates in TS 38.331 V17.18.0

// Y of a common search space; for every RNTI, also for a C-RNTI in it
inline constexpr uint32_t kCssHash = 0;
// Y of a UE-specific search space. slot: of the frame, SlotPoint::slot
[[nodiscard]] GSTACK_RT uint32_t uss_hash(Rnti c_rnti, uint8_t coreset_id, uint8_t slot) noexcept;

// First CCE of each candidate, as in phy::DciPdu.cce_index, candidate 0 first. n_cce: size of the
// CORESET. Empty if it has no room for the level. Two candidates can fall on the same CCEs.
using CceList = StaticVector<uint8_t, kMaxCandidates>;
[[nodiscard]] GSTACK_RT CceList cce_candidates(uint32_t hash, uint8_t n_cce,
                                               uint8_t aggregation_level,
                                               uint8_t n_candidates) noexcept;

}  // namespace gstack::ran
