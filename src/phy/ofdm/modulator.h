#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

#include "common/rt/rt_path.h"
#include "common/types.h"
#include "phy/common/resource_grid.h"
#include "phy/ofdm/ofdm_fft.h"
#include "phy/ofdm/ofdm_tables.h"

namespace gstack::phy {

// Resource grid to radio samples (phy.md 2.5), one antenna at a time. The object holds the plans of
// all cell configurations up to max_fft_size and working memory: one per thread, made at start-up.
//
// slot: SlotPoint::slot. samples: the whole slot, slot_samples(tables.fft_size) long. The results
// are the numbers of samples that did not fit into cs16 and were limited, cyclic prefixes included.
class OfdmModulator {
 public:
  OfdmModulator(size_t max_fft_size, FftPlanning planning)
      : fft_(FftDirection::Inverse, max_fft_size, planning) {}

  // Writes symbol l with its CP; the rest of samples stays as it is. subcarriers: from the lowest
  // one of the carrier on, tables.n_subcarriers of them.
  GSTACK_RT uint32_t modulate_symbol(const OfdmTxTables& tables, size_t slot, size_t l,
                                     std::span<const cf32> subcarriers,
                                     std::span<cs16> samples) noexcept;

  // The symbols of tx_active_mask, bit l for symbol l (TxSlot, phy.md 6.3); zeros in the others.
  GSTACK_RT uint32_t modulate_slot(const OfdmTxTables& tables, size_t slot,
                                   const ResourceGrid& grid, size_t antenna,
                                   uint16_t tx_active_mask, std::span<cs16> samples) noexcept;

 private:
  detail::OfdmFft fft_;
};

}  // namespace gstack::phy
