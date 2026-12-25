#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "common/rt/rt_path.h"
#include "common/types.h"
#include "phy/common/resource_grid.h"
#include "phy/uplink/channel_est_filters.h"

// Channel estimation of PUSCH from its DM-RS, type 1 (phy.md 3.3, 3.6).
namespace gstack::phy {

// Single-symbol DM-RS in one slot, TS 38.211 V17.11.0 Tables 6.4.1.1.3-3 and 6.4.1.1.3-6.
inline constexpr size_t kMaxDmrsSymbols = 4;
inline constexpr size_t kMaxHops = 2;
// Every second resource block of FreqAlloc.vrb_bitmap.
inline constexpr size_t kMaxRbBlocks = 56;

// Contiguous resource blocks, counted from the first one of the grid.
struct RbBlock {
  uint16_t first_rb, n_rb;
};
// Without frequency hopping the only hop is the whole transmission.
struct UplinkHop {
  uint8_t first_symbol, n_symbols;
  uint16_t dmrs_symbol_mask;  // bit l: OFDM symbol l of the slot; at least one within the hop
  int16_t rb_shift;           // of this hop against UplinkSignal::blocks
};

// Where one PUSCH lies in the grid.
struct UplinkSignal {
  uint8_t dmrs_port = 0;             // 0-3
  uint8_t n_cdm_groups_no_data = 2;  // 1 | 2; fixes beta_DMRS, TS 38.214 V17.16.0 6.2.2
  uint8_t slot = 0;                  // within the frame
  uint8_t n_scid = 0;
  uint16_t dmrs_scrambling_id = 0;
  uint16_t grid_start_crb = 0;                 // common resource block of the first one of the grid
  StaticVector<RbBlock, kMaxRbBlocks> blocks;  // ascending, with a gap between two of them
  StaticVector<UplinkHop, kMaxHops> hops;      // ascending in time
};

// Everything the equalizer needs, and the measurements for the reports to L2. The scale is that of
// the grid; h is the channel of a data resource element of unit mean power.
class ChannelEstimate {
 public:
  // Allocates for the largest cell. One object serves many transmissions, one after the other.
  ChannelEstimate(size_t max_antennas, size_t max_n_rb);

  // Noise and interference per resource element and antenna, real and imaginary part together.
  float noise_var() const noexcept { return noise_var_; }
  // Mean of |h|^2 per antenna, without the noise in the estimate; not negative.
  float channel_power() const noexcept { return channel_power_; }
  // Noise in the estimates of one DM-RS symbol. (channel_power + error_var) / error_var is about 1
  // where nothing was sent: the measure of the DTX decision (phy.md 3.3). Both are 0, and noise_var
  // too, if everything received in the pilots was 0: the caller has to treat 0 / 0 as nothing sent.
  float error_var() const noexcept { return error_var_; }
  // Delay against the FFT window, positive: late. Unambiguous within half the inverse of the pilot
  // spacing, 8.33 us (phy.md 3.6).
  float timing_offset_ns() const noexcept { return timing_offset_ns_; }
  // 0 if no hop has two DM-RS symbols. Unambiguous within half the inverse of their smallest
  // distance in time (phy.md 3.6).
  float cfo_hz() const noexcept { return cfo_hz_; }

  size_t n_antennas() const noexcept { return n_antennas_; }
  size_t n_dmrs_symbols() const noexcept { return n_dmrs_symbols_; }
  // Least squares estimates of h from the i-th DM-RS symbol, in the order of the pilots.
  std::span<const cf32> pilots(size_t antenna, size_t i) const noexcept {
    return {pilots_.data() + position(antenna, i) * pilot_stride_, n_pilots_};
  }
  // Smoothed estimates for all subcarriers of the allocation, block after block. From OFDM symbol l
  // they have the phase weights(l).rotation on top: that of cfo_hz() until the symbol, as far as
  // the measurement can be believed.
  std::span<const cf32> channel(size_t antenna, size_t i) const noexcept {
    return {channel_.data() + position(antenna, i) * channel_stride_, n_subcarriers_};
  }

  // The channel in OFDM symbol l is conj(rotation) times the sum of weight[i] channel(a, first +
  // i).
  struct SymbolWeights {
    std::array<float, kMaxDmrsSymbols> weight;
    cf32 rotation;
    float error_var;  // of that sum
  };
  const SymbolWeights& weights(size_t l) const noexcept { return weights_[l]; }
  struct Hop {
    UplinkHop layout;
    uint8_t first_dmrs, n_dmrs;  // position and number of its DM-RS symbols
  };
  // The hop with symbol l; nullptr if the transmission does not cover it.
  GSTACK_RT const Hop* hop_of(size_t l) const noexcept;

  // Data of the DM-RS symbols on the other half of the subcarriers (one CDM group without data).
  bool data_beside_dmrs() const noexcept { return data_beside_dmrs_; }
  uint8_t dmrs_offset() const noexcept { return dmrs_offset_; }  // first pilot of a resource block
  std::span<const RbBlock> blocks() const noexcept { return {blocks_.data(), blocks_.size()}; }

 private:
  friend class ChannelEstimator;

  size_t position(size_t antenna, size_t i) const noexcept {
    GSTACK_ASSERT(antenna < n_antennas_ && i < n_dmrs_symbols_);
    return antenna * kMaxDmrsSymbols + i;
  }

  size_t max_antennas_, max_n_rb_, pilot_stride_, channel_stride_;
  AlignedVector<cf32> pilots_, channel_;  // [antenna][DM-RS symbol][...]
  size_t n_antennas_ = 0, n_dmrs_symbols_ = 0, n_pilots_ = 0, n_subcarriers_ = 0;
  float noise_var_ = 0, channel_power_ = 0, error_var_ = 0, timing_offset_ns_ = 0, cfo_hz_ = 0;
  bool data_beside_dmrs_ = false;
  uint8_t dmrs_offset_ = 0;
  StaticVector<RbBlock, kMaxRbBlocks> blocks_;
  StaticVector<Hop, kMaxHops> hops_;
  std::array<uint8_t, kMaxDmrsSymbols> dmrs_symbols_{};  // OFDM symbol of each DM-RS symbol
  std::array<SymbolWeights, kSymbolsPerSlot> weights_{};
};

// Keeps the filter tables and scratch memory. One object per thread.
class ChannelEstimator {
 public:
  explicit ChannelEstimator(size_t max_n_rb);

  // signal must lie within the grid; the caller has checked the request.
  GSTACK_RT void estimate(const ResourceGrid& grid, const UplinkSignal& signal,
                          ChannelEstimate& out) noexcept;

 private:
  // Which filter, and the phase per pilot in the middle of its delay model. Blocks that are too
  // short for the model use kRobustModel around center.
  struct Smoothing {
    size_t model, snr;
    double slope, center;
  };
  struct SmoothingNoise {
    double pilot_noise;  // power of the noise in a pilot
    double gain;         // part of it that is left in the output
    double components;   // number of independent noise values in the output of one DM-RS symbol
  };
  // Mean product of a pilot and the conjugate of the one d pilots before, by d.
  using Lags = std::array<cf32, detail::ChannelEstFilters::kMaxWindow>;

  GSTACK_RT void match_pilots(const ResourceGrid& grid, const UplinkSignal& signal,
                              ChannelEstimate& out) noexcept;
  GSTACK_RT Lags correlate(const ChannelEstimate& estimate, size_t min_rbs, size_t n_lags,
                           bool tapered) noexcept;
  GSTACK_RT Smoothing choose_filter(ChannelEstimate& out) noexcept;
  GSTACK_RT SmoothingNoise smooth(const Smoothing& smoothing, ChannelEstimate& out) noexcept;
  GSTACK_RT static void combine_symbols(const Smoothing& smoothing, const SmoothingNoise& noise,
                                        ChannelEstimate& out) noexcept;
  GSTACK_RT static void set_weights(const ChannelEstimate::Hop& hop, double doppler_square,
                                    double error_ratio, double power, double turn,
                                    ChannelEstimate& out) noexcept;

  detail::ChannelEstFilters filters_;
  AlignedVector<cf32> reference_, centered_;  // the pilots of one OFDM symbol
};

}  // namespace gstack::phy
