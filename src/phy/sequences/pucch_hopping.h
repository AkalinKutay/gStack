#pragma once

#include <array>
#include <cstdint>

#include "common/rt/rt_path.h"

// Hopping of PUCCH formats 0 and 1, TS 38.211 V17.11.0 6.3.2.2. hopping_id is n_ID, slot counts
// within the frame.
namespace gstack::phy {

// Sequence group u, 6.3.2.2.1; group_hopping: pucch-GroupHopping is 'enable'. 'disable' only makes
// the sequence number v hop, and there is just v = 0 for one resource block (5.2.2). hop: 1 in the
// second hop of a transmission with frequency hopping within the slot, else 0.
[[nodiscard]] GSTACK_RT uint32_t pucch_group(bool group_hopping, uint32_t hopping_id, uint32_t slot,
                                             uint32_t hop) noexcept;

// n_cs mod 12 for every symbol of the slot, 6.3.2.2.2. The cyclic shift in symbol l is
// (m_0 + m_cs + result[l]) mod 12, in units of 2 pi / 12.
[[nodiscard]] GSTACK_RT std::array<uint8_t, 14> pucch_shift_hopping(uint32_t hopping_id,
                                                                    uint32_t slot) noexcept;

}  // namespace gstack::phy
