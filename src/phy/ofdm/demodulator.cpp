#include "phy/ofdm/demodulator.h"

#include "phy/ofdm/kernels.h"

namespace gstack::phy {

void OfdmDemodulator::demodulate_symbol(const OfdmRxTables& tables, size_t slot, size_t l,
                                        std::span<const cs16> samples,
                                        std::span<cf32> subcarriers) noexcept {
  const size_t size = tables.fft_size;
  GSTACK_ASSERT(l < kSymbolsPerSlot && subcarriers.size() == tables.n_subcarriers &&
                samples.size() == slot_samples(size));
  const detail::OfdmKernels& kernels = detail::ofdm_kernels();

  // The window opens inside the CP. Its samples from there are those of the end of the symbol, so
  // they go there: the rotation takes the place of a linear phase over the subcarriers.
  const size_t advance = l == 0 ? tables.first_advance : tables.advance;
  const cs16* const useful = samples.data() + symbol_start(size, l) + cp_samples(size, l);
  cf32* const window = fft_.in(size);
  kernels.to_float(useful, window, size - advance);
  kernels.to_float(useful - advance, window + size - advance, advance);
  fft_.run(size);

  const cf32 factor = tables.factor[slot % kSlotsPerSubframe * kSymbolsPerSlot + l];
  const size_t half = subcarriers.size() / 2;
  const cf32* const bins = fft_.out();
  kernels.scale(bins + size - half, factor, subcarriers.data(), half);
  kernels.scale(bins, factor, subcarriers.data() + half, half);
}

}  // namespace gstack::phy
