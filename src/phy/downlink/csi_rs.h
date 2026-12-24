#pragma once

#include <cstdint>
#include <optional>

#include "common/rt/rt_path.h"
#include "common/time/slot_point.h"
#include "common/types.h"
#include "phy/api/messages.h"
#include "phy/common/resource_grid.h"

namespace gstack::phy {

// CSI-RS with one port, TS 38.211 V17.11.0 7.4.1.5: rows 1 (tracking) and 2 (CQI) of Table
// 7.4.1.5.3-1 (phy.md 2.4). A zero-power resource is only a gap in the PDSCH, which has it in
// PdschPdu.reserved: nothing is sent for it.
class CsiRsGenerator {
 public:
  // For the set-up. Empty if the carrier has more RBs than 40 MHz or a resource of periodic_csi_rs
  // is not accepted by is_valid() or has a period that RRC cannot express.
  [[nodiscard]] static std::optional<CsiRsGenerator> create(const ConfigRequest& cell) noexcept;

  // Writes the periodic resources of this slot to antenna 0.
  GSTACK_RT void write_periodic(SlotPoint slot, ResourceGrid& grid) const noexcept;

  // Writes an aperiodic resource to antenna 0. False, and nothing is written, if the PDU is
  // invalid.
  [[nodiscard]] GSTACK_RT bool write(SlotPoint slot, const CsiRsPdu& pdu,
                                     ResourceGrid& grid) const noexcept;

  // Whether the resource is a zero-power one or has one port, the density of its row, one bit in
  // freq_bitmap, a finite power offset, and RBs that are all in the carrier.
  [[nodiscard]] GSTACK_RT bool is_valid(const CsiRsPdu& pdu) const noexcept;

 private:
  CsiRsGenerator(uint16_t offset_to_carrier, uint16_t n_rb) noexcept
      : offset_to_carrier_(offset_to_carrier), n_rb_(n_rb) {}

  void write_res(uint32_t slot, const CsiRsPdu& pdu, ResourceGrid& grid) const noexcept;

  uint16_t offset_to_carrier_, n_rb_;
  StaticVector<PeriodicCsiRs, kMaxPeriodicCsiRs> periodic_;
};

}  // namespace gstack::phy
