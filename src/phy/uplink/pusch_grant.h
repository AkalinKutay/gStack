#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "common/rt/rt_path.h"
#include "phy/api/messages.h"
#include "phy/common/resource_grid.h"
#include "phy/ldpc/rate_match.h"
#include "phy/ldpc/segmentation.h"
#include "phy/uplink/channel_estimator.h"
#include "phy/uplink/pusch_uci_layout.h"

namespace gstack::phy {

// What a PUSCH needs to know of the cell; the values of ConfigRequest.
struct PuschCell {
  uint16_t offset_to_carrier;
  uint16_t carrier_n_rb;
  uint8_t dmrs_type_a_position;
  uint8_t ul_harq_processes;
};

// All that follows from a PuschPdu alone: place, code and UCI. The samples are not needed, so the
// joint iteration plan (phy.md 5.4) can look at the PUSCHs of a slot that is still to come.
struct PuschGrant {
  UplinkSignal signal;
  uint8_t first_symbol = 0, n_symbols = 0;  // OFDM symbols of the slot
  uint8_t qam_order = 0;
  // Resource elements with data or UCI of every OFDM symbol, from first_symbol on.
  std::array<uint16_t, kSymbolsPerSlot> n_re{};
  uint32_t n_re_total = 0;
  detail::PuschUciLayout uci;

  LdpcSegmentation segmentation{};
  LdpcRateMatching rate_matching{};
  uint32_t g_bits = 0;  // G^UL-SCH: LLRs that rate dematching gets
  uint64_t rows = 0;    // rows of the base graph that this transmission makes active

  // E_r of code block r.
  uint32_t coded_bits(uint32_t r) const noexcept {
    return rate_matched_bits(g_bits, qam_order, segmentation.n_blocks, r);
  }
};

// False: InvalidPdu (phy.md 2.3, 6.4). The PDU has a value that the standard or this receiver does
// not know, lies outside its BWP or the carrier, has DM-RS in other symbols than TS 38.211
// V17.11.0 6.4.1.1.3, UCI that does not fit, or a transport block without a code. For a new TB also
// if its size or base graph is not the calculated one: L1 does not know the MCS of a
// retransmission. mcs_index and mcs_table are not used; qam_order and code_rate_x10240 count.
//
// Overlaps with other PDUs are not found here: the scheduler keeps them apart.
[[nodiscard]] GSTACK_RT bool make_pusch_grant(const PuschCell& cell, uint8_t slot,
                                              const PuschPdu& pdu, PuschGrant& out) noexcept;

}  // namespace gstack::phy
