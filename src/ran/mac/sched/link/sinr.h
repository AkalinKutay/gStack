#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "common/rt/rt_path.h"
#include "common/types.h"
#include "ran/api/ue_config.h"
#include "ran/mac/sched/link/tables/sinr.h"
#include "ran/mac/tables/mcs.h"

// SINR in dB that a modulation and coding scheme needs for a block error rate of about 0.1. The
// outer loops (outer_loop.h) take up what the values are off for a real channel and receiver.
namespace gstack::ran {

GSTACK_RT constexpr float mcs_sinr_db(McsTable table, uint8_t mcs) noexcept {
  GSTACK_ASSERT(mcs <= max_mcs(table));
  return table == McsTable::Qam64 ? sinr_tables::kMcs1[mcs] : sinr_tables::kMcs2[mcs];
}

// CQI 1-15 of the table that goes with the MCS table
GSTACK_RT constexpr float cqi_sinr_db(McsTable table, uint8_t cqi) noexcept {
  GSTACK_ASSERT(cqi - 1U < 15);
  return table == McsTable::Qam64 ? sinr_tables::kCqi1[cqi - 1] : sinr_tables::kCqi2[cqi - 1];
}

// Delta_TF of TS 38.213 V17.14.0 7.1.1: what a UE with deltaMCS adds to its PUSCH power
GSTACK_RT constexpr float delta_tf_db(McsTable table, uint8_t mcs) noexcept {
  GSTACK_ASSERT(mcs <= max_mcs(table));
  return table == McsTable::Qam64 ? sinr_tables::kDeltaTf1[mcs] : sinr_tables::kDeltaTf2[mcs];
}

// The highest MCS that the SINR is enough for, 0 if none is. with_delta_tf: the SINR is that of a
// PUSCH with Delta_TF = 0, and the UE adds the one of the MCS.
GSTACK_RT constexpr uint8_t highest_mcs(McsTable table, float sinr_db,
                                        bool with_delta_tf = false) noexcept {
  uint8_t mcs = max_mcs(table);
  while (mcs != 0 &&
         sinr_db + (with_delta_tf ? delta_tf_db(table, mcs) : 0.0F) < mcs_sinr_db(table, mcs)) {
    --mcs;
  }
  return mcs;
}

// SINR for a DCI: QPSK on the 9 REs per REG and symbol that the DMRS leave (TS 38.211 V17.11.0
// 7.3.2.5), so 108 bits in a CCE, with 24 CRC bits (TS 38.212 V17.13.0 7.3.2).
inline float dci_sinr_db(uint32_t payload_bits, uint32_t aggregation_level) noexcept {
  // To the capacity: short polar codes at an error rate of 0.01, and the channel estimate from one
  // symbol. A choice; every DCI that is missed adds an aggregation level.
  constexpr float kLossDb = 3.5F;
  const float bits_per_re =
      2.0F * static_cast<float>(payload_bits + 24) / static_cast<float>(108 * aggregation_level);
  return 10.0F * std::log10(std::exp2(bits_per_re) - 1.0F) + kLossDb;
}

}  // namespace gstack::ran
