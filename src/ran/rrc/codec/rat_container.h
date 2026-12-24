#pragma once

#include <rrc_RAT-Type.h>
#include <rrc_UE-CapabilityRAT-Container.h>
#include <rrc_UE-CapabilityRAT-ContainerList.h>

#include <vector>

#include "ran/rrc/codec/fields.h"
#include "ran/rrc/codec/messages.h"

namespace gstack::ran::rrc {

// Without the RATs of a later release, which the gNB cannot have asked for.
inline std::vector<RatCapability> rat_capabilities(
    const rrc_UE_CapabilityRAT_ContainerList_t& list) {
  std::vector<RatCapability> rats;
  for (const rrc_UE_CapabilityRAT_Container_t* const item : items(list)) {
    if (item->rat_Type < rrc_RAT_Type_nr || item->rat_Type > rrc_RAT_Type_utra_fdd_v1610) continue;
    rats.push_back({.rat = static_cast<RatCapability::Rat>(item->rat_Type),
                    .container = to_bytes(item->ue_CapabilityRAT_Container)});
  }
  return rats;
}

}  // namespace gstack::ran::rrc
