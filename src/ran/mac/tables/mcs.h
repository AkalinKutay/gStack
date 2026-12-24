#pragma once

#include <cstdint>

#include "common/rt/rt_path.h"
#include "common/types.h"
#include "ran/api/ue_config.h"
#include "ran/mac/tables/ts38214.h"

// Modulation and code rate by MCS and CQI, TS 38.214 V17.16.0 5.1.3.1, 6.1.4.1 (without transform
// precoding) and 5.2.2.1.
namespace gstack::ran {

struct ModCod {
  uint8_t qam_order;          // Q_m
  uint16_t code_rate_x10240;  // R; as in phy::PdschPdu
  friend constexpr bool operator==(const ModCod&, const ModCod&) = default;
};

// The last MCS with a code rate. The ones above, up to 31, are for retransmissions only: the
// receiver takes the TB size from the last DCI that gave one (5.1.3.2).
constexpr uint8_t max_mcs(McsTable table) noexcept { return table == McsTable::Qam64 ? 28 : 27; }

// I_MCS 0-31. The code rate of an MCS above max_mcs() is 0.
GSTACK_RT constexpr ModCod mcs_modcod(McsTable table, uint8_t mcs) noexcept {
  GSTACK_ASSERT(mcs < 32);
  const ts38214::Entry entry =
      table == McsTable::Qam64 ? ts38214::kMcsTable1[mcs] : ts38214::kMcsTable2[mcs];
  return {entry.qam_order, entry.code_rate_x10240};
}

// CQI 0-15 of the table that goes with the MCS table (2.9). CQI 0, out of range, gives {0, 0}.
GSTACK_RT constexpr ModCod cqi_modcod(McsTable table, uint8_t cqi) noexcept {
  GSTACK_ASSERT(cqi < 16);
  const ts38214::Entry entry =
      table == McsTable::Qam64 ? ts38214::kCqiTable1[cqi] : ts38214::kCqiTable2[cqi];
  return {entry.qam_order, entry.code_rate_x10240};
}

}  // namespace gstack::ran
