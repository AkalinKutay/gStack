#pragma once

#include <cstdint>

#include "common/buffer/spsc_ring.h"
#include "common/time/slot_point.h"
#include "phy/api/messages.h"

// Rings across the border of L1 (phy.md 6.1). Each has one producer and one consumer thread; what a
// full ring means, and who then keeps the buffer rights, is in the table of phy.md 6.1.
namespace gstack::phy {

using PhyCtlRing = SpscRing<PhyControlRequest, 4>;  // phy_ctl: ran-slot -> L1
using PhyDlRing = SpscRing<DlSlotRequest, 8>;       // phy_dl: ran-slot -> L1
using PhyUlRing = SpscRing<UlTtiRequest, 8>;        // phy_ul: ran-slot -> L1
using IndSlotRing = SpscRing<PhyIndication, 8>;     // ind_slot: radio-rx -> ran-slot; Slot
using IndRxRing = SpscRing<PhyIndication, 64>;      // ind_rx: L1 -> ran-slot; Rach, Error
using IndUlRing = SpscRing<PhyIndication, 512>;  // ind_ul: L1 -> ran-slot; Crc, RxData, Uci, Error
using IndDlRing = SpscRing<PhyIndication, 64>;   // ind_dl: L1 -> ran-slot; Control, Error
using IndTxRing = SpscRing<PhyIndication, 16>;   // ind_tx: radio-tx -> ran-slot; SlotMissed only

// Samples in L1Ports.rx_samples and tx_samples; the place of a slot is its number modulo the
// length of the sample ring (phy.md 6.5).
struct RxChunk {
  SlotPoint slot;
  SampleTime time;               // of the first of the samples
  uint32_t first_sample, count;  // position within the slot; a chunk never crosses the slot end
  uint32_t lost;                 // how many of the count samples are missing; not written then
};
struct TxSlot {
  SlotPoint slot;
  SampleTime time;          // of the first sample of the slot
  uint16_t tx_active_mask;  // OFDM symbols 0-13 of the slot
};
using RxChunkRing = SpscRing<RxChunk, 128>;  // rx_chunk: radio-rx -> L1
using TxSlotRing = SpscRing<TxSlot, 8>;      // tx_slot: L1 -> radio-tx

}  // namespace gstack::phy
