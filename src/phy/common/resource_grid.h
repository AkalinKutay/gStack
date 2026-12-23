#pragma once

#include <algorithm>
#include <cstddef>
#include <span>

#include "common/rt/rt_path.h"
#include "common/types.h"

namespace gstack::phy {

inline constexpr size_t kSymbolsPerSlot = 14;    // normal CP, TS 38.211 V17.11.0 Table 4.3.2-1
inline constexpr size_t kSubcarriersPerRb = 12;  // TS 38.211 V17.11.0 4.4.4.1

// Frequency-domain samples of one slot, [antenna][OFDM symbol][subcarrier], without gaps
// (phy.md 2, 6.1). Subcarrier 0 is the lowest one of the carrier.
class ResourceGrid {
 public:
  // Allocates for the largest cell; the width in use starts at that limit.
  ResourceGrid(size_t max_antennas, size_t max_n_rb)
      : samples_(max_antennas * kSymbolsPerSlot * kSubcarriersPerRb * max_n_rb),
        n_antennas_(max_antennas),
        n_rb_(max_n_rb) {}

  // For a new cell configuration; the samples lose their meaning.
  void resize(size_t n_antennas, size_t n_rb) noexcept {
    GSTACK_ASSERT(n_antennas * kSymbolsPerSlot * kSubcarriersPerRb * n_rb <= samples_.size());
    n_antennas_ = n_antennas;
    n_rb_ = n_rb;
  }

  size_t n_antennas() const noexcept { return n_antennas_; }
  size_t n_rb() const noexcept { return n_rb_; }
  size_t n_subcarriers() const noexcept { return kSubcarriersPerRb * n_rb_; }

  GSTACK_RT std::span<cf32> symbol(size_t antenna, size_t l) noexcept {
    return {samples_.data() + position(antenna, l), n_subcarriers()};
  }
  GSTACK_RT std::span<const cf32> symbol(size_t antenna, size_t l) const noexcept {
    return {samples_.data() + position(antenna, l), n_subcarriers()};
  }

  GSTACK_RT void clear() noexcept {
    std::fill_n(samples_.data(), n_antennas_ * kSymbolsPerSlot * n_subcarriers(), cf32{});
  }

 private:
  size_t position(size_t antenna, size_t l) const noexcept {
    GSTACK_ASSERT(antenna < n_antennas_ && l < kSymbolsPerSlot);
    return (antenna * kSymbolsPerSlot + l) * n_subcarriers();
  }

  AlignedVector<cf32> samples_;
  size_t n_antennas_, n_rb_;
};

}  // namespace gstack::phy
