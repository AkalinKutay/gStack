#pragma once

#include <cstdint>
#include <span>

#include "common/metrics/metrics.h"
#include "common/rt/rt_path.h"
#include "common/time/slot_point.h"
#include "common/types.h"
#include "phy/api/l1.h"
#include "phy/api/messages.h"
#include "phy/common/resource_grid.h"
#include "phy/ofdm/modulator.h"
#include "phy/processor/control_cell.h"
#include "phy/processor/dl_indications.h"
#include "phy/processor/dl_message.h"

namespace gstack::phy {

// Makes the samples of one DL slot: from its message, or without one from what L1 knows by itself,
// the SSB and the periodic CSI-RS (phy.md 6.4). Checks the message and reports what is wrong with
// it. Belongs to l1-dl.
class DlSlotEncoder {
 public:
  // At start-up: allocates, and with realtime FFTW takes seconds to find its plans.
  DlSlotEncoder(const L1Options& limits, DlIndications& indications);

  // Before the first encode(). cell stays in place until the next call.
  GSTACK_RT void configure(const CellContext& cell) noexcept;

  // Writes all samples of the slot and returns its symbols with a signal, TxSlot::tx_active_mask;
  // the others are silent. message: the one for this slot, or nullptr. Its TBs are released.
  GSTACK_RT uint16_t encode(SlotPoint slot, DlMessage* message, std::span<cs16> samples) noexcept;

 private:
  // Whether the parts of the message can be used at all; reports it if not.
  GSTACK_RT bool accepts(SlotPoint slot, const DlTtiRequest& request) noexcept;
  GSTACK_RT bool accepts(SlotPoint slot, const UlDciRequest& request) noexcept;

  GSTACK_RT void write_ssb(SlotPoint slot, uint8_t blocks, const DlTtiRequest* request) noexcept;
  GSTACK_RT void write_pdsch(SlotPoint slot, uint8_t ssb_blocks, const DlMessage& message) noexcept;
  GSTACK_RT void write_pdcch(SlotPoint slot, MessageId message,
                             std::span<const PdcchPdu> pdus) noexcept;
  GSTACK_RT void write_csi_rs(SlotPoint slot, std::span<const CsiRsPdu> pdus) noexcept;
  GSTACK_RT void report_invalid(SlotPoint slot, MessageId message, PduType type, uint16_t rnti,
                                size_t pdu) noexcept;

  DlIndications& indications_;
  metrics::Counter& clipped_;
  OfdmModulator modulator_;
  ResourceGrid grid_;
  const CellContext* cell_ = nullptr;
  uint32_t mib_ = 0;  // the last valid one
};

}  // namespace gstack::phy
