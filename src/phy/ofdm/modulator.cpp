#include "phy/ofdm/modulator.h"

#include <algorithm>

#include "phy/ofdm/kernels.h"

namespace gstack::phy {

uint32_t OfdmModulator::modulate_symbol(const OfdmTxTables& tables, size_t slot, size_t l,
                                        std::span<const cf32> subcarriers,
                                        std::span<cs16> samples) noexcept {
  const size_t size = tables.fft_size;
  GSTACK_ASSERT(l < kSymbolsPerSlot && subcarriers.size() == tables.n_subcarriers &&
                samples.size() == slot_samples(size));
  const detail::OfdmKernels& kernels = detail::ofdm_kernels();
  const cf32 factor = tables.factor[slot % kSlotsPerSubframe * kSymbolsPerSlot + l];

  // Frequency 0 is subcarrier 6 * n_rb; the negative ones are the upper end of the DFT input.
  const size_t half = subcarriers.size() / 2;
  cf32* const bins = fft_.in(size);
  kernels.scale(subcarriers.data() + half, factor, bins, half);
  std::fill(bins + half, bins + size - half, cf32{});
  kernels.scale(subcarriers.data(), factor, bins + size - half, half);
  fft_.run(size);

  const cf32* const useful = fft_.out();
  const size_t cp = cp_samples(size, l);
  cs16* const out = samples.data() + symbol_start(size, l);
  return kernels.to_int16(useful + size - cp, out, cp) + kernels.to_int16(useful, out + cp, size);
}

uint32_t OfdmModulator::modulate_slot(const OfdmTxTables& tables, size_t slot,
                                      const ResourceGrid& grid, size_t antenna,
                                      uint16_t tx_active_mask, std::span<cs16> samples) noexcept {
  const size_t size = tables.fft_size;
  GSTACK_ASSERT(tx_active_mask >> kSymbolsPerSlot == 0 && samples.size() == slot_samples(size));
  uint32_t clipped = 0;
  for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
    if ((tx_active_mask >> l & 1) != 0) {
      clipped += modulate_symbol(tables, slot, l, grid.symbol(antenna, l), samples);
    } else {
      std::ranges::fill(samples.subspan(symbol_start(size, l), cp_samples(size, l) + size), cs16{});
    }
  }
  return clipped;
}

}  // namespace gstack::phy
