#pragma once

#include <cstdint>

#include "common/rt/rt_path.h"

// c_init of the reference signals, whose samples gold_qpsk() of gold.h makes. slot counts within
// the frame, symbol within the slot.
namespace gstack::phy {

// DM-RS of PDSCH and PUSCH, TS 38.211 V17.11.0 7.4.1.1.1, 6.4.1.1.1.1, for the case that RRC does
// not provide dmrs-Downlink and dmrs-Uplink. With n_scid = 0 also the DM-RS of PDCCH, 7.4.1.3.1,
// and of PUCCH format 2, 6.4.1.3.2.1.
GSTACK_RT constexpr uint32_t dmrs_c_init(uint32_t slot, uint32_t symbol, uint32_t n_id,
                                         uint32_t n_scid = 0) noexcept {
  // Unsigned overflow keeps the value modulo 2^32, and 2^31 divides that.
  return ((14 * slot + symbol + 1) * (2 * n_id + 1) * (uint32_t{1} << 17) + 2 * n_id + n_scid) %
         (uint32_t{1} << 31);
}

// DM-RS of PBCH for L_max = 8, TS 38.211 V17.11.0 7.4.1.4.1. ssb_index: three least significant
// bits of the index of the SS/PBCH block.
GSTACK_RT constexpr uint32_t pbch_dmrs_c_init(uint32_t ssb_index, uint32_t n_id) noexcept {
  return (ssb_index + 1) * (n_id / 4 + 1) * (1U << 11) + (ssb_index + 1) * (1U << 6) + n_id % 4;
}

// CSI-RS, TS 38.211 V17.11.0 7.4.1.5.2.
GSTACK_RT constexpr uint32_t csi_rs_c_init(uint32_t slot, uint32_t symbol, uint32_t n_id) noexcept {
  return ((14 * slot + symbol + 1) * (2 * n_id + 1) * (uint32_t{1} << 10) + n_id) %
         (uint32_t{1} << 31);
}

}  // namespace gstack::phy
