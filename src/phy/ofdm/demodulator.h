#pragma once

#include <cstddef>
#include <span>

#include "common/rt/rt_path.h"
#include "common/types.h"
#include "phy/ofdm/ofdm_fft.h"
#include "phy/ofdm/ofdm_tables.h"

namespace gstack::phy {

// Radio samples to resource grid (phy.md 3.1), symbol by symbol. The object holds the plans of all
// cell configurations up to max_fft_size and working memory: one per thread, made at start-up.
class OfdmDemodulator {
 public:
  OfdmDemodulator(size_t max_fft_size, FftPlanning planning)
      : fft_(FftDirection::Forward, max_fft_size, planning) {}

  // slot: SlotPoint::slot. samples: the whole slot, slot_samples(tables.fft_size) long, of which
  // only symbol l must have arrived. subcarriers: from the lowest one of the carrier on,
  // tables.n_subcarriers of them, in the units that make_rx_tables() defines.
  GSTACK_RT void demodulate_symbol(const OfdmRxTables& tables, size_t slot, size_t l,
                                   std::span<const cs16> samples,
                                   std::span<cf32> subcarriers) noexcept;

 private:
  detail::OfdmFft fft_;
};

}  // namespace gstack::phy
