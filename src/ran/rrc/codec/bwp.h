#pragma once

#include <rrc_SearchSpace.h>

#include "ran/rrc/codec/fields.h"
#include "ran/rrc/codec/tables.h"

// What SIB1 and the dedicated configuration of the initial BWP have in common.
namespace gstack::ran::rrc {

// searchSpaceId; unique in the serving cell. 0 is searchSpaceZero, 2 the UE-specific one of
// PdcchConfig.
inline constexpr long kRaSearchSpace = 1;
inline constexpr long kFallbackSearchSpace = 3;

// RIV of TS 38.214 V17.16.0 5.1.2.2.2 with 275 RBs
constexpr long location_and_bandwidth(long start, long n_rb) noexcept {
  return n_rb - 1 <= 275 / 2 ? 275 * (n_rb - 1) + start : 275 * (275 - n_rb + 1) + 274 - start;
}

// The common search space of ran-protocols.md 2.4: CORESET 0, every slot, symbol 0.
inline void set_common_search_space(rrc_SearchSpace_t& space, long id, const CellConfig& cell,
                                    Faults& faults) {
  space.searchSpaceId = id;
  set(space.controlResourceSetId, 0);
  asn1::emplace(space.monitoringSlotPeriodicityAndOffset).present =
      rrc_SearchSpace__monitoringSlotPeriodicityAndOffset_PR_sl1;
  set_bits(asn1::emplace(space.monitoringSymbolsWithinSlot), 1U << 13, 14);
  auto& candidates = asn1::emplace(space.nrofCandidates);
  candidates.aggregationLevel4 =
      enumerated("css_al4_candidates", kCandidates, cell.css_al4_candidates, faults);
  candidates.aggregationLevel8 =
      enumerated("css_al8_candidates", kCandidates, cell.css_al8_candidates, faults);
  auto& type = asn1::emplace(space.searchSpaceType);
  asn1::emplace(asn1::choose(type, rrc_SearchSpace__searchSpaceType_PR_common, type.choice.common)
                    .dci_Format0_0_AndFormat1_0);
}

}  // namespace gstack::ran::rrc
