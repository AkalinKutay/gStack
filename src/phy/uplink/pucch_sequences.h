#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "common/rt/rt_path.h"
#include "common/types.h"
#include "phy/api/messages.h"
#include "phy/common/resource_grid.h"
#include "phy/sequences/low_papr.h"
#include "phy/uplink/pucch_layout.h"
#include "phy/uplink/pucch_tables.h"

namespace gstack::phy::detail {

// PUCCH formats 0 and 1 (phy.md 3.4). In format 0, UEs share their resource blocks with others:
// each has cyclic shifts of its own. In format 1 there is one UE in a resource. Internal to
// uplink/: PucchReceiver is the interface.
class PucchSequences {
 public:
  PucchSequences();

  // The PUCCHs of a slot; valid: set mask of those that count. All arguments stay in place until
  // the last receive().
  GSTACK_RT void start(const ResourceGrid& grid, std::span<const PucchPdu> pdus,
                       std::span<const PucchLayout> layouts, uint32_t valid) noexcept;
  // Writes HARQ-ACK and SR to payload if the state is Present.
  GSTACK_RT PucchResult receive(size_t i, uint8_t* payload) noexcept;

 private:
  // One value for each cyclic shift against the common hopping of a symbol: shift s belongs to
  // m_0 + m_cs = s (mod 12), TS 38.211 V17.11.0 6.3.2.2.2. It is the part of a sequence of
  // energy 1.
  using Plane = std::array<cf32, 12>;
  template <class T>
  using PerAntenna = std::array<T, kMaxPucchRx>;
  using Planes = std::array<PerAntenna<Plane>, kMaxPucch1Symbols>;

  // Format 1. Conjugate of the orthogonal sequence, by symbol of the PUCCH.
  using Weights = std::array<cf32, kMaxPucch1Symbols>;
  // Of the DM-RS and of the data of a hop, added up over time.
  using Sums = std::array<PerAntenna<std::array<cf32, 2>>, 2>;

  struct Decision {
    bool present;
    uint8_t bits;                    // HARQ-ACK and SR, last one least significant
    uint8_t shift;                   // m_0 + m_cs
    float margin_db, signal, noise;  // the powers per resource element
    float timing_offset_ns;
  };
  // Energies of n values each.
  struct Evidence {
    float signal, noise;
    size_t n_signal, n_noise;
  };

  // What another UE leaves in a plane: the shift of its signal and the mean energy.
  struct Neighbour {
    uint8_t shift;
    float energy;
  };
  using NeighbourList = StaticVector<Neighbour, 12>;
  // Direction in a plane, for the values times ShiftGeometry::turn.
  using Vector = std::array<float, 12>;
  // Modes that are given up for each neighbour, and an orthonormal basis of all of them.
  static constexpr size_t kRemovedModes = 4;
  struct Subspace {
    std::array<size_t, 12> n_modes;
    std::array<Vector, 12> vectors;
    size_t size;
    std::span<const Vector> span() const noexcept { return {vectors.data(), size}; }
  };

  GSTACK_RT void load(size_t i) noexcept;
  GSTACK_RT void decide_group(size_t i) noexcept;
  GSTACK_RT void judge(const Evidence& evidence, float leak, size_t n_hypotheses, size_t n_res,
                       Decision& decision) const noexcept;

  GSTACK_RT NeighbourList neighbours_of(size_t i,
                                        std::span<const Decision> decisions) const noexcept;
  GSTACK_RT Subspace subspace_of(std::span<const Neighbour> neighbours, float noise,
                                 size_t largest) const noexcept;
  GSTACK_RT Vector mode_of(size_t e, size_t shift) const noexcept;
  GSTACK_RT float leak_into(const Vector& direction, std::span<const Neighbour> neighbours,
                            const Subspace& subspace) const noexcept;

  GSTACK_RT Decision decide_format0(size_t i) const noexcept;
  GSTACK_RT Decision decide_format0(size_t i, std::span<const Neighbour> neighbours) const noexcept;

  GSTACK_RT Decision decide_format1(size_t i) const noexcept;
  GSTACK_RT float demodulate(size_t i, const Sums& sums, Decision& decision) const noexcept;
  GSTACK_RT Weights weights_of(size_t i) const noexcept;
  GSTACK_RT Plane despread(size_t i, const Weights& weights, size_t hop, size_t antenna,
                           size_t kind) const noexcept;
  GSTACK_RT cf32 symbol_of(size_t i, uint32_t bits) const noexcept;
  GSTACK_RT float delay_of_format1(size_t i, uint32_t bits) const noexcept;

  std::array<std::array<cf32, 12>, kLowPaprGroups> base_{};
  ShiftGeometry geometry_;
  SpreadingTable spreading_;
  // By number of hypotheses, 1, 2, 4 or 8, of values with signal, 1, 2 or 4, and of values with
  // noise alone, see energy_ratio_threshold().
  static constexpr size_t kMaxNoiseDims = 12 * kMaxPucch1Symbols * kMaxPucchRx;
  std::array<std::array<std::array<float, kMaxNoiseDims + 1>, 3>, 4> thresholds_{};

  const ResourceGrid* grid_ = nullptr;
  std::span<const PucchPdu> pdus_;
  std::span<const PucchLayout> layouts_;
  // Format 0: set masks of the others with the same resource.
  std::array<uint32_t, kMaxPucch> neighbours_{};
  uint32_t decided_ = 0;  // set mask of decisions_
  std::array<Decision, kMaxPucch> decisions_{};

  // What load() makes, for all PUCCHs of one resource.
  size_t loaded_ = kMaxPucch;  // one of them
  alignas(kCacheLine) Planes planes_{};
  alignas(kCacheLine) Planes turned_{};  // times ShiftGeometry::turn
  float energy_ = 0;                     // of planes_
};

}  // namespace gstack::phy::detail
