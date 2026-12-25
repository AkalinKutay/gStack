#pragma once

// Channel estimate of PUCCH format 2. Internal to uplink/ and its tests. It knows nothing about
// what is sent or about the decisions: PucchFormat2 makes them from Measured and from the symbols.

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "common/rt/rt_path.h"
#include "common/types.h"
#include "phy/api/messages.h"
#include "phy/common/resource_grid.h"
#include "phy/uplink/pucch_layout.h"
#include "phy/uplink/pucch_tables.h"

namespace gstack::phy::detail {

inline constexpr size_t kMaxFormat2Rbs = 16;  // nrofPRBs, TS 38.331 V17.18.0 6.3.2
inline constexpr size_t kMaxFormat2Symbols = 2;
inline constexpr size_t kMaxFormat2Data = 8 * kMaxFormat2Rbs;  // of one OFDM symbol

// Eigenvectors of the covariance of the pilots, those with the most power first: coordinates, of
// which the first few hold the whole channel and the others only noise. They are real, because the
// delays are symmetric.
struct DelayBasis {
  size_t rank = 0;                // number of columns; multiple of 4
  size_t signal_dims = 0;         // those of them with signal_part of the power
  AlignedVector<float> analysis;  // [pilot][column], orthonormal columns
  std::vector<float> eigenvalue;  // power of a coordinate for a channel of power 1
};
// flat_part: of the power of a channel without any spread, too: what is missing counts as noise and
// limits the SINR that can be measured. extra: columns beyond signal_dims, before the number is
// rounded up.
DelayBasis make_delay_basis(size_t n_rb, DelaySpread spread, double signal_part, double flat_part,
                            size_t extra);

// Linear MMSE estimate of the channel over the resource blocks of one hop, split at the
// eigenvectors (O. Edfors et al., "OFDM Channel Estimation by Singular Value Decomposition", IEEE
// Trans. Commun. 46(7), 1998).
struct Format2Filter {
  DelayBasis basis;
  AlignedVector<float> synthesis;  // [column][data]: covariance of the data and the coordinate
  std::vector<float> data_power;   // mean over the data of the squares in a row of synthesis
};
Format2Filter make_format2_filter(size_t n_rb);

class PucchChannel {
 public:
  PucchChannel();

  // DTX. The signal is expected in one of kWindows spans of delay, and noise is measured by what
  // lies outside. The windows do not depend on what was received, so that the energies of noise in
  // each of them have a known distribution, energy_ratio_threshold(). Together they cover the
  // timing errors that the FFT window allows, +-1.17 us (phy.md 3.1), and the delays of the channel
  // on top of them.
  static constexpr size_t kWindows = 4;
  static constexpr double kFirstWindowNs = -750, kWindowDistanceNs = 750;

  struct Measured {
    // Energy of the values in the best window over that of the others, both per value.
    float ratio;
    float signal, noise;  // power of the channel, not negative, and noise per resource element
    float timing_offset_ns;
    float center;  // of the delays, as phase per pilot: what equalize() believes of the offset
  };
  struct Dimensions {
    size_t signal, noise;
  };
  // Number of complex values behind Measured::ratio.
  Dimensions dimensions(size_t n_rb, size_t n_antennas, size_t n_symbols,
                        size_t n_hops) const noexcept;

  GSTACK_RT Measured measure(const ResourceGrid& grid, const PucchPdu& pdu,
                             const PucchLayout& layout) noexcept;
  // Of the PUCCH that was measured last. symbols: the received data of all symbols in the order of
  // the mapping, times the conjugate of the channel and added up over the antennas. Returns the
  // variance that belongs to them for demap(): noise and error of the estimate before the
  // multiplication. The LLRs of QPSK are linear, so that this gives the same ones as a division of
  // both by the power of the channel. measured gets the more exact powers of the filter.
  GSTACK_RT float equalize(const ResourceGrid& grid, const PucchPdu& pdu, const PucchLayout& layout,
                           Measured& measured, std::span<cf32> symbols) noexcept;

 private:
  static constexpr size_t kMaxPilots = 4 * kMaxFormat2Rbs;
  static constexpr size_t kMaxRank = 16;
  using Coordinates = std::array<cf32, kMaxRank>;
  using Weights = std::array<float, kMaxRank>;
  template <class T>
  using PerAntenna = std::array<T, kMaxPucchRx>;
  struct alignas(kCacheLine) Pilots {
    std::array<cf32, kMaxPilots> value;
  };

  GSTACK_RT Measured powers_of(float signal, Dimensions dims) const noexcept;
  // Sums over all pilots of the products of two of them, by their distance, 1 to kDistances.
  static constexpr size_t kDistances = 3;
  using Products = std::array<cf32, kDistances + 1>;
  // n: pilots of a symbol, n_looks: symbols times antennas.
  GSTACK_RT static float find_center(const Products& products, float energy, size_t n,
                                     size_t n_looks) noexcept;

  // By number of resource blocks - 1.
  std::array<Format2Filter, kMaxFormat2Rbs> filters_;
  std::array<DelayBasis, kMaxFormat2Rbs> windows_;
  std::array<Pilots, kWindows> window_phases_{};  // turn a window to delay 0
  // Of every estimate: one for each symbol, or one for both without hopping.
  std::array<std::array<Pilots, kMaxPucchRx>, kMaxFormat2Symbols> pilots_{};
  float energy_ = 0;  // of all pilots
  Pilots reference_{}, rotated_{}, coordinates_{};
  alignas(kCacheLine) std::array<cf32, kMaxFormat2Data> channel_{};
  alignas(kCacheLine) std::array<cf32, kSubcarriersPerRb * kMaxFormat2Rbs> received_{};
};

}  // namespace gstack::phy::detail
