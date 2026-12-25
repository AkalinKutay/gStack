#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "common/rt/rt_path.h"
#include "common/time/slot_point.h"
#include "phy/api/messages.h"
#include "phy/common/resource_grid.h"
#include "phy/uplink/pucch_format2.h"
#include "phy/uplink/pucch_layout.h"
#include "phy/uplink/pucch_sequences.h"

namespace gstack::phy {

// Whether the standard defines the PUCCH, L1 supports it and it lies within its BWP and the
// carrier; if not, InvalidPdu. offset_to_carrier, carrier_n_rb: of ConfigRequest.
[[nodiscard]] GSTACK_RT bool is_valid(const PucchPdu& pdu, uint16_t offset_to_carrier,
                                      size_t carrier_n_rb) noexcept;

// The answer to a PUCCH that L1 did not look at: all its parts are NotProcessed (phy.md 6.4).
[[nodiscard]] GSTACK_RT UciEntry not_processed(const PucchPdu& pdu) noexcept;

// PUCCH formats 0, 1 and 2 (phy.md 3.4), for 1 or 2 receive antennas. The object holds tables and
// working memory: one per thread, made at start-up.
//
//   receiver.start(grid, offset_to_carrier, slot, request.pucch);
//   for (size_t i = 0; i < request.pucch.size(); ++i) { ... receiver.receive(i) ... }
//
// The list has to be complete: in format 0 a UE can share its resource blocks with others, and the
// receiver tells their signals apart only if it knows of them. In format 1 it does not: there the
// resource blocks and symbols belong to one UE.
class PucchReceiver {
 public:
  PucchReceiver() = default;

  // grid: all OFDM symbols of the PUCCHs have arrived. grid and pdus stay in place and unchanged
  // until the last receive().
  GSTACK_RT void start(const ResourceGrid& grid, uint16_t offset_to_carrier, SlotPoint slot,
                       std::span<const PucchPdu> pdus) noexcept;

  // is_valid() of pdus[i], and no valid PUCCH of format 1 before it in the list has the same
  // resource blocks and symbols, if this one is of format 1, too.
  GSTACK_RT bool is_valid(size_t i) const noexcept { return (valid_ >> i & 1U) != 0; }

  // Result for pdus[i], not_processed() for an invalid one. The order of the calls does not matter.
  //
  // All parts of a PUCCH have the same detection. Dtx: the UE sent nothing, or, if it was asked for
  // an SR alone, a negative one. margin_db: how far the energy in the best hypothesis lies above
  // the level that noise exceeds in 1 % of all cases (formats 0 and 1); the same for the DM-RS and
  // 5 %, or for the correlation with the codeword, whichever is less (format 2).
  // sinr_db: per resource element and antenna. rssi_dbfs: sum over the resource blocks of a symbol,
  // mean over symbols and antennas. timing_offset_ns: positive if late, unambiguous within
  // +-2780 ns, for format 2 within +-5560 ns; without meaning for Dtx.
  [[nodiscard]] GSTACK_RT UciEntry receive(size_t i) noexcept;

 private:
  detail::PucchSequences sequences_;
  detail::PucchFormat2 format2_;
  const ResourceGrid* grid_ = nullptr;
  std::span<const PucchPdu> pdus_;
  std::array<detail::PucchLayout, kMaxPucch> layouts_{};
  uint32_t valid_ = 0;  // set mask
};

}  // namespace gstack::phy
