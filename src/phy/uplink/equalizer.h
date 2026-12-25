#pragma once

#include <cstddef>
#include <span>

#include "common/rt/rt_path.h"
#include "common/types.h"
#include "phy/common/resource_grid.h"
#include "phy/uplink/channel_estimator.h"

namespace gstack::phy {

// Resource elements with data in OFDM symbol l: 0 outside the transmission.
GSTACK_RT size_t count_data_res(const ChannelEstimate& estimate, size_t l) noexcept;

// Equalizes the data of OFDM symbol l and returns their number, count_data_res(). The order is that
// of the mapping, by ascending subcarrier. symbols: maximum ratio combining over the antennas,
// divided by the channel power, which is the MMSE solution without its bias (phy.md 3.3, step 7).
// noise_var: E|error|^2 of each symbol for demap(), with the error of the channel estimate.
// grid must be the one of the estimate; symbols and noise_var need room for all data of the symbol.
GSTACK_RT size_t equalize(const ResourceGrid& grid, const ChannelEstimate& estimate, size_t l,
                          std::span<cf32> symbols, std::span<float> noise_var) noexcept;

}  // namespace gstack::phy
