#pragma once

#include <cstdint>
#include <optional>
#include <span>

#include "common/rt/rt_path.h"
#include "phy/api/messages.h"
#include "ran/api/config.h"
#include "ran/mac/dci/dci_sizes.h"
#include "ran/mac/harq/harq_entity.h"
#include "ran/mac/sched/grid/rb_mask.h"
#include "ran/mac/tables/tbs.h"

// MCS and RBs of transport blocks, for the scheduler of both directions.
namespace gstack::ran {

// DMRS symbols of a PDSCH or PUSCH of mapping type A with single-symbol DMRS and l_0 = 2, without
// hopping: TS 38.211 V17.11.0 Tables 7.4.1.1.2-3 and 6.4.1.1.3-3 for dmrs-AdditionalPosition pos0,
// pos1 and pos2. All of it lies between symbol 3 and the end of the slot.
GSTACK_RT uint16_t dmrs_symbols(const TimeAlloc& alloc, uint8_t additional_pos) noexcept;
inline constexpr uint8_t kFallbackAdditionalPos = 2;  // DCI 0_0 and 1_0, TS 38.214 5.1.6.2, 6.2.2
// Symbols with data; the DMRS symbols carry none (phy.md 2.3, 3.3).
GSTACK_RT uint8_t data_symbols(const TimeAlloc& alloc, uint8_t additional_pos) noexcept;

// The fewest PRBs for a TB of at least so many bytes; one more than the carrier has: no TB is that
// large.
GSTACK_RT uint16_t prbs_for(const TbsTable& tbs, McsTable table, uint8_t mcs,
                            uint8_t n_data_symbols, uint32_t bytes) noexcept;

// What HARQ keeps of a new TB
GSTACK_RT HarqTb make_tb(const TbsTable& tbs, McsTable table, uint8_t mcs, uint8_t n_data_symbols,
                         uint16_t n_rb) noexcept;

// --- Code rate -----------------------------------------------------------------------------------

// REs of the PDSCH that CSI-RS take; ReservedRe counts from CRB 0.
GSTACK_RT uint32_t reserved_res(std::span<const phy::ReservedRe> reserved, const TimeAlloc& alloc,
                                RbRange prbs, uint16_t offset_to_carrier) noexcept;
// Whether the code rate with CRC is at most 0.95: above it a UE need not decode an initial
// transmission (TS 38.214 V17.16.0 5.1.3).
GSTACK_RT bool is_decodable(uint32_t tb_bytes, uint32_t n_res, uint8_t qam_order) noexcept;

// --- Repetitions ---------------------------------------------------------------------------------

struct RepeatShape {
  uint8_t mcs;
  uint8_t qam_order;
  uint16_t code_rate_x10240;  // of the MCS; that of the TB if the MCS has none
  uint16_t n_rb;
};
// MCS and number of RBs for the same TB size: as it was, or the closest number of RBs, at most
// max_rb, with which another MCS gives the size and the base graph. Nearly every size has one, also
// after a change of the MCS table or the DCI format. nullopt: the TB has to wait for more RBs or
// for a slot like the first one.
GSTACK_RT std::optional<RepeatShape> repeat_shape(const TbsTable& tbs, const HarqTb& tb,
                                                  McsTable table, uint8_t n_data_symbols,
                                                  uint16_t max_rb) noexcept;
// What a repetition without a code rate is good for
enum class RepeatUse : uint8_t {
  Alone,     // it can be decoded without the others
  Combined,  // with an earlier one in the soft buffer: at least half of the RBs of the first one
  Answer,    // a HARQ-ACK is enough: the TB is given up
};
// The same with an MCS that has no code rate. Only for a UE that has received the size, or for a TB
// that is given up.
GSTACK_RT std::optional<RepeatShape> repeat_without_rate(const HarqTb& tb, McsTable table,
                                                         uint8_t n_data_symbols, uint16_t max_rb,
                                                         RepeatUse use) noexcept;

// --- Place in the slot ---------------------------------------------------------------------------

// RBs as the DCI counts them, from the PRB `first` on. The smallest free run that holds n_rb of
// them, if the field can express it.
GSTACK_RT std::optional<RbRange> place_rbs(const RbMask& free, uint16_t n_rb,
                                           const FreqField& field, uint16_t first) noexcept;
// The same with as many RBs as there are in a row, up to n_rb
GSTACK_RT std::optional<RbRange> place_up_to(const RbMask& free, uint16_t n_rb,
                                             const FreqField& field, uint16_t first) noexcept;

}  // namespace gstack::ran
