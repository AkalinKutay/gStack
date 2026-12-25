#include "phy/uplink/pucch_sequences.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <numbers>

#include "phy/sequences/pucch_hopping.h"
#include "phy/uplink/pucch_kernels.h"

namespace gstack::phy::detail {
namespace {

static_assert(kMaxPucch <= 32, "the set masks have 32 bits");

// Of one PUCCH in noise. TS 38.104 V17.23.0 8.3.1.2 allows 1 % of the HARQ-ACK bits to become ACKs.
// Half of the bits of all hypotheses are ACKs: this makes 0.5 %, and 1 % of positive SRs where
// there is no HARQ-ACK.
constexpr double kFalseAlarm = 0.01;

constexpr float kSubcarrierSpacingHz = 30e3F;
constexpr uint32_t kAllShifts = 0xFFF;

struct Hypothesis {
  uint8_t shift, bits;  // m_cs; HARQ-ACK and SR, last one least significant
};
struct Hypotheses {
  uint8_t size;
  std::array<Hypothesis, 8> list;
};
// Format 0: TS 38.213 V17.14.0 9.2.4 and Tables 9.2.3-3, 9.2.3-4, 9.2.5-1, 9.2.5-2.
constexpr Hypotheses kSrAlone{1, {{{0, 0b1}}}};  // no transmission for a negative SR
constexpr Hypotheses kOneBit{2, {{{0, 0b0}, {6, 0b1}}}};
constexpr Hypotheses kOneBitAndSr{4, {{{0, 0b00}, {6, 0b10}, {3, 0b01}, {9, 0b11}}}};
constexpr Hypotheses kTwoBits{4, {{{0, 0b00}, {3, 0b01}, {6, 0b11}, {9, 0b10}}}};
constexpr Hypotheses kTwoBitsAndSr{8,
                                   {{{0, 0b000},
                                     {3, 0b010},
                                     {6, 0b110},
                                     {9, 0b100},
                                     {1, 0b001},
                                     {4, 0b011},
                                     {7, 0b111},
                                     {10, 0b101}}}};
const Hypotheses& hypotheses_of(const PucchPdu& pdu) noexcept {
  const bool sr = pdu.sr_bits != 0;
  return pdu.harq_bits == 0   ? kSrAlone
         : pdu.harq_bits == 1 ? (sr ? kOneBitAndSr : kOneBit)
                              : (sr ? kTwoBitsAndSr : kTwoBits);
}

// Set mask of the shifts m_0 + m_cs that the UE may use in format 0.
uint32_t possible_shifts(const PucchPdu& pdu) noexcept {
  const Hypotheses& hypotheses = hypotheses_of(pdu);
  uint32_t shifts = 0;
  for (size_t h = 0; h < hypotheses.size; ++h) {
    shifts |= 1U << (pdu.initial_cyclic_shift + hypotheses.list[h].shift) % 12;
  }
  return shifts;
}

// Calls function(i) for every bit i of the set mask.
template <class Function>
void for_each_in(uint32_t set, const Function& function) noexcept {
  for (; set != 0; set &= set - 1) {
    function(static_cast<size_t>(std::countr_zero(set)));
  }
}

// The same resource blocks, symbols and sequences: such PUCCHs of format 0 are orthogonal to each
// other. Others that overlap are interference; the scheduler does not allow them.
bool share_resource(const PucchPdu& a, const PucchLayout& x, const PucchPdu& b,
                    const PucchLayout& y) noexcept {
  return a.format == 0 && b.format == 0 && a.start_symbol == b.start_symbol &&
         a.n_symbols == b.n_symbols && x.n_hops == y.n_hops && x.first_rb == y.first_rb &&
         a.hopping_id == b.hopping_id &&
         (a.group_hopping == kGroupHoppingEnable) == (b.group_hopping == kGroupHoppingEnable);
}

// Of format 1: the DM-RS (kind 0) are in symbols 0, 2, ... of the PUCCH, the data (kind 1) between
// them. The numbers are those of TS 38.211 V17.11.0 Tables 6.4.1.3.1.1-1 and 6.3.2.4.1-1.
size_t count_symbols(const PucchLayout& layout, size_t hop, size_t kind) noexcept {
  const size_t begin = layout.begin(hop);
  return (layout.begin(hop + 1) - begin + (begin % 2 == kind ? 1 : 0)) / 2;
}

size_t distance(size_t shift, size_t from) noexcept { return (shift + 12 - from) % 12; }

// The sum of a signal over the upper half of the subcarriers times the conjugate of that over the
// lower half: its phase is the delay over six subcarriers.
cf32 correlate_halves(const std::array<cf32, 12>& plane, size_t shift,
                      const ShiftGeometry& geometry) noexcept {
  cf32 odd{};
  for (size_t d = 1; d < 12; d += 2) {
    odd += cmul(geometry.half[d], plane[(shift + d) % 12]);
  }
  const cf32 even = plane[shift] * 0.5F;
  return cmul_conj(even - odd, even + odd);
}

float delay_ns(cf32 halves) noexcept {
  constexpr float kRadiansPerNs = 2 * std::numbers::pi_v<float> * 6 * kSubcarrierSpacingHz * 1e-9F;
  return -std::atan2(halves.imag(), halves.real()) / kRadiansPerNs;
}

// The sum over k < 12 of term(k) as four sums side by side: one alone would wait for every
// addition.
template <class T, class Term>
T sum_of_12(const Term& term) noexcept {
  std::array<T, 4> sums{};
  for (size_t k = 0; k < 12; k += 4) {
    for (size_t i = 0; i < 4; ++i) {
      sums[i] += term(k + i);
    }
  }
  return (sums[0] + sums[2]) + (sums[1] + sums[3]);
}

float energy_of(const std::array<cf32, 12>& values) noexcept {
  return sum_of_12<float>([&](size_t m) noexcept { return std::norm(values[m]); });
}

cf32 project(const std::array<cf32, 12>& plane, const std::array<float, 12>& direction) noexcept {
  return sum_of_12<cf32>([&](size_t m) noexcept { return plane[m] * direction[m]; });
}

std::array<cf32, 12> turned(std::array<cf32, 12> plane, const std::array<cf32, 12>& turn) noexcept {
  for (size_t m = 0; m < 12; ++m) {
    plane[m] = cmul(plane[m], turn[m]);
  }
  return plane;
}

float dot(const std::array<float, 12>& a, const std::array<float, 12>& b) noexcept {
  return sum_of_12<float>([&](size_t m) noexcept { return a[m] * b[m]; });
}

// Takes the parts of x in the directions of an orthonormal set out and gives it the length 1.
// Returns the square of the length that was left, relative to the old one.
float orthonormalize(std::span<const std::array<float, 12>> set,
                     std::array<float, 12>& x) noexcept {
  const float before = dot(x, x);
  for (const std::array<float, 12>& direction : set) {
    const float part = dot(direction, x);
    for (size_t m = 0; m < 12; ++m) {
      x[m] -= part * direction[m];
    }
  }
  const float after = std::max(dot(x, x), 1e-30F);
  const float factor = 1 / std::sqrt(after);
  for (float& value : x) {
    value *= factor;
  }
  return after / before;
}

}  // namespace

PucchSequences::PucchSequences()
    : geometry_(make_shift_geometry()), spreading_(make_spreading_table()) {
  for (uint32_t u = 0; u < kLowPaprGroups; ++u) {
    low_papr_rb(u, 0, base_[u]);
  }
  for (size_t h = 0; h < thresholds_.size(); ++h) {
    // The union bound: exact but for the rare case that two hypotheses pass at once.
    const double per_hypothesis = kFalseAlarm / static_cast<double>(1U << h);
    for (size_t s = 0; s < thresholds_[h].size(); ++s) {
      for (size_t n = 1; n <= kMaxNoiseDims; ++n) {
        thresholds_[h][s][n] =
            static_cast<float>(energy_ratio_threshold(size_t{1} << s, n, per_hypothesis));
      }
    }
  }
}

void PucchSequences::start(const ResourceGrid& grid, std::span<const PucchPdu> pdus,
                           std::span<const PucchLayout> layouts, uint32_t valid) noexcept {
  grid_ = &grid;
  pdus_ = pdus;
  layouts_ = layouts;
  decided_ = 0;
  loaded_ = kMaxPucch;
  for (size_t i = 0; i < pdus.size(); ++i) {
    neighbours_[i] = 0;
    if ((valid >> i & 1U) == 0) {
      continue;
    }
    for (size_t j = 0; j < i; ++j) {
      if ((valid >> j & 1U) != 0 && share_resource(pdus[i], layouts[i], pdus[j], layouts[j])) {
        neighbours_[i] |= 1U << j;
        neighbours_[j] |= 1U << i;
      }
    }
  }
}

PucchResult PucchSequences::receive(size_t i, uint8_t* payload) noexcept {
  const PucchPdu& pdu = pdus_[i];
  load(i);
  if ((decided_ >> i & 1U) == 0) {
    if (pdu.format == 0) {
      decide_group(i);
    } else {
      decisions_[i] = decide_format1(i);
      decided_ |= 1U << i;
    }
  }
  const Decision& decision = decisions_[i];
  PucchResult result;
  result.state = decision.present ? DetState::Present : DetState::Dtx;
  result.margin_db = decision.margin_db;
  result.sinr_db = to_sinr_db(decision.signal, decision.noise);
  result.timing_offset_ns = decision.timing_offset_ns;
  result.rssi_dbfs =
      to_finite_db(energy_ / static_cast<float>(pdu.n_symbols * grid_->n_antennas()));
  if (decision.present) {
    if (pdu.format == 1) {
      result.timing_offset_ns = delay_of_format1(i, decision.bits);
    }
    payload[0] = static_cast<uint8_t>(decision.bits << (8 - pdu.harq_bits - pdu.sr_bits));
  }
  return result;
}

void PucchSequences::load(size_t i) noexcept {
  if (loaded_ == i || (loaded_ < kMaxPucch && (neighbours_[i] >> loaded_ & 1U) != 0)) {
    return;
  }
  loaded_ = i;
  const PucchPdu& pdu = pdus_[i];
  const PucchLayout& layout = layouts_[i];
  const std::array<uint8_t, 14> hopping = pucch_shift_hopping(pdu.hopping_id, layout.slot);
  std::array<uint32_t, 2> group{};
  for (uint32_t hop = 0; hop < layout.n_hops; ++hop) {
    group[hop] =
        pucch_group(pdu.group_hopping == kGroupHoppingEnable, pdu.hopping_id, layout.slot, hop);
  }
  const PucchKernels& kernels = pucch_kernels();
  energy_ = 0;
  for (size_t l = 0; l < pdu.n_symbols; ++l) {
    const size_t hop = layout.hop_of(l);
    const size_t symbol = pdu.start_symbol + l;
    for (size_t a = 0; a < grid_->n_antennas(); ++a) {
      alignas(32) Plane raw;  // NOLINT(cppcoreguidelines-pro-type-member-init)
      kernels.correlate(grid_->symbol(a, symbol).data() + layout.first_rb[hop] * kSubcarriersPerRb,
                        base_[group[hop]].data(), raw.data());
      constexpr float kScale = std::numbers::inv_sqrt3_v<float> / 2;  // 1 / sqrt(12)
      size_t from = hopping[symbol];
      for (cf32& value : planes_[l][a]) {
        value = raw[from] * kScale;
        energy_ += std::norm(value);
        from = from == 11 ? 0 : from + 1;
      }
      turned_[l][a] = turned(planes_[l][a], geometry_.turn);
    }
  }
}

// leak: mean energy that other UEs add to each value with signal. n_res: resource elements in one
// of them.
void PucchSequences::judge(const Evidence& evidence, float leak, size_t n_hypotheses, size_t n_res,
                           Decision& decision) const noexcept {
  GSTACK_ASSERT(evidence.n_noise >= 1 && evidence.n_noise <= kMaxNoiseDims);
  // Rounding errors must not make the noise vanish or negative.
  const float noise = std::max({evidence.noise, 1e-6F * evidence.signal, 1e-30F}) /
                          static_cast<float>(evidence.n_noise) +
                      leak;
  const float signal = evidence.signal / static_cast<float>(evidence.n_signal);
  const float threshold =
      thresholds_[static_cast<size_t>(std::countr_zero(n_hypotheses))]
                 [static_cast<size_t>(std::countr_zero(evidence.n_signal))][evidence.n_noise];
  const float ratio = signal / (noise * threshold);
  decision.present = ratio >= 1;
  decision.margin_db = to_finite_db(ratio);
  decision.signal = std::max(signal - noise, 0.0F) / static_cast<float>(n_res);
  decision.noise = noise;
}

PucchSequences::Decision PucchSequences::decide_format0(size_t i) const noexcept {
  const PucchPdu& pdu = pdus_[i];
  const size_t n_antennas = grid_->n_antennas();
  std::array<float, 12> energies{};
  for (size_t l = 0; l < pdu.n_symbols; ++l) {
    for (size_t a = 0; a < n_antennas; ++a) {
      for (size_t s = 0; s < 12; ++s) {
        energies[s] += std::norm(planes_[l][a][s]);
      }
    }
  }
  const Hypotheses& hypotheses = hypotheses_of(pdu);
  Decision decision{};
  float signal = -1;
  for (size_t h = 0; h < hypotheses.size; ++h) {
    const size_t s = (pdu.initial_cyclic_shift + size_t{hypotheses.list[h].shift}) % 12;
    if (energies[s] > signal) {
      signal = energies[s];
      decision.shift = static_cast<uint8_t>(s);
      decision.bits = hypotheses.list[h].bits;
    }
  }

  // The noise is what the other shifts hold, without those where another UE may send and without
  // the slope of the signal itself. Otherwise a late signal would be its own noise.
  uint32_t others = 0;
  for_each_in(neighbours_[i], [&](size_t j) noexcept { others |= possible_shifts(pdus_[j]); });
  uint32_t pool = kAllShifts & ~others & ~(1U << decision.shift);
  if (static_cast<size_t>(std::popcount(pool)) < 2) {
    // More UEs than the resource block has room for: what they send counts as noise.
    pool = kAllShifts & ~(1U << decision.shift);
  }
  float noise = 0;
  float weight = 0;
  for_each_in(pool, [&](size_t s) noexcept {
    noise += energies[s];
    weight += std::norm(geometry_.slope[distance(s, decision.shift)]);
  });
  cf32 halves{};
  for (size_t l = 0; l < pdu.n_symbols; ++l) {
    for (size_t a = 0; a < n_antennas; ++a) {
      const Plane& plane = planes_[l][a];
      cf32 slope{};
      for_each_in(pool, [&](size_t s) noexcept {
        slope += cmul(geometry_.slope[distance(s, decision.shift)], plane[s]);
      });
      noise -= std::norm(slope) / weight;
      halves += correlate_halves(plane, decision.shift, geometry_);
    }
  }
  const size_t n_looks = pdu.n_symbols * n_antennas;
  const size_t n_noise = n_looks * (static_cast<size_t>(std::popcount(pool)) - 1);
  judge({.signal = signal, .noise = noise, .n_signal = n_looks, .n_noise = n_noise}, 0,
        hypotheses.size, kSubcarriersPerRb, decision);
  decision.timing_offset_ns = delay_ns(halves);
  return decision;
}

PucchSequences::Weights PucchSequences::weights_of(size_t i) const noexcept {
  const PucchLayout& layout = layouts_[i];
  Weights weights{};
  for (size_t l = 0; l < layout.n_symbols; ++l) {
    const size_t hop = layout.hop_of(l);
    weights[l] = spreading_[count_symbols(layout, hop, l % 2) - 1][pdus_[i].occ_index]
                           [(l - layout.begin(hop)) / 2];
  }
  return weights;
}

// Adds up the DM-RS (kind 0) or the data (kind 1) of a hop in all shifts.
PucchSequences::Plane PucchSequences::despread(size_t i, const Weights& weights, size_t hop,
                                               size_t antenna, size_t kind) const noexcept {
  const size_t begin = layouts_[i].begin(hop);
  Plane sum{};
  for (size_t l = begin + (begin + kind) % 2; l < layouts_[i].begin(hop + 1); l += 2) {
    for (size_t s = 0; s < 12; ++s) {
      sum[s] += cmul(weights[l], planes_[l][antenna][s]);
    }
  }
  return sum;
}

// The noise is everything else in the resource blocks but for the slope of the signal itself, see
// decide_format0(). No other UE has them, see PucchReceiver::is_valid().
PucchSequences::Decision PucchSequences::decide_format1(size_t i) const noexcept {
  const PucchPdu& pdu = pdus_[i];
  const PucchLayout& layout = layouts_[i];
  const size_t n_antennas = grid_->n_antennas();
  const Weights weights = weights_of(i);
  Sums sums{};
  float slopes = 0;  // energy
  for (size_t hop = 0; hop < layout.n_hops; ++hop) {
    for (size_t kind = 0; kind < 2; ++kind) {
      const auto length = static_cast<float>(count_symbols(layout, hop, kind));
      for (size_t a = 0; a < n_antennas; ++a) {
        const Plane plane = despread(i, weights, hop, a, kind);
        sums[hop][a][kind] = plane[pdu.initial_cyclic_shift];
        cf32 slope{};
        for (size_t s = 0; s < 12; ++s) {
          slope += cmul(geometry_.slope[distance(s, pdu.initial_cyclic_shift)], plane[s]);
        }
        slopes += std::norm(slope) / length;
      }
    }
  }
  Decision decision{};
  const float signal = demodulate(i, sums, decision);
  // In every hop one value holds the signal, and one of the DM-RS and one of the data the slope.
  const size_t n_signal = layout.n_hops * n_antennas;
  const size_t n_noise = size_t{12} * layout.n_symbols * n_antennas - 3 * n_signal;
  judge({.signal = signal,
         .noise = energy_ - signal - slopes,
         .n_signal = n_signal,
         .n_noise = n_noise},
        0, size_t{1} << pdu.harq_bits, kSubcarriersPerRb * pdu.n_symbols / layout.n_hops, decision);
  return decision;
}

// Finds the bits and returns the energy of the signal. The DM-RS and the data times conj(d) add up
// in phase. With the best d their energy is the largest one, whatever the channel is: the decision
// and the measure of its reliability.
float PucchSequences::demodulate(size_t i, const Sums& sums, Decision& decision) const noexcept {
  const PucchPdu& pdu = pdus_[i];
  const PucchLayout& layout = layouts_[i];
  float energy = 0;
  cf32 product{};
  for (size_t hop = 0; hop < layout.n_hops; ++hop) {
    const float scale = 1 / static_cast<float>(layout.begin(hop + 1) - layout.begin(hop));
    for (size_t a = 0; a < grid_->n_antennas(); ++a) {
      const auto& [dmrs, data] = sums[hop][a];
      energy += (std::norm(dmrs) + std::norm(data)) * scale;
      product += cmul_conj(data, dmrs) * scale;
    }
  }
  // TS 38.211 V17.11.0 5.1.2 and 5.1.3: d = (1 - 2 b(0) + j (1 - 2 b(0))) / sqrt(2) for one bit,
  // (1 - 2 b(0) + j (1 - 2 b(1))) / sqrt(2) for two. TS 38.213 V17.14.0 9.2.4: b(0) = 0 for an SR.
  const float re = product.real();
  const float im = product.imag();
  decision.shift = pdu.initial_cyclic_shift;
  float match = 0;
  if (pdu.harq_bits == 0) {
    match = re + im;
    decision.bits = 1;
  } else if (pdu.harq_bits == 1) {
    match = std::abs(re + im);
    decision.bits = re + im < 0 ? 1 : 0;
  } else {
    match = std::abs(re) + std::abs(im);
    decision.bits = static_cast<uint8_t>((re < 0 ? 2 : 0) + (im < 0 ? 1 : 0));
  }
  return energy + std::numbers::sqrt2_v<float> * match;
}

// d(0) of format 1 for the bits of a decision, see demodulate().
cf32 PucchSequences::symbol_of(size_t i, uint32_t bits) const noexcept {
  const size_t harq_bits = pdus_[i].harq_bits;
  const bool first = harq_bits != 0 && (bits >> (harq_bits - 1) & 1U) != 0;
  const bool second = harq_bits != 0 && (bits & 1U) != 0;
  constexpr float kAxis = std::numbers::sqrt2_v<float> / 2;
  return {first ? -kAxis : kAxis, second ? -kAxis : kAxis};
}

float PucchSequences::delay_of_format1(size_t i, uint32_t bits) const noexcept {
  const PucchPdu& pdu = pdus_[i];
  const Weights weights = weights_of(i);
  const cf32 symbol = symbol_of(i, bits);
  cf32 halves{};
  for (size_t hop = 0; hop < layouts_[i].n_hops; ++hop) {
    for (size_t a = 0; a < grid_->n_antennas(); ++a) {
      Plane sum = despread(i, weights, hop, a, 0);
      const Plane data = despread(i, weights, hop, a, 1);
      for (size_t s = 0; s < 12; ++s) {
        sum[s] += cmul_conj(data[s], symbol);
      }
      halves += correlate_halves(sum, pdu.initial_cyclic_shift, geometry_);
    }
  }
  return delay_ns(halves);
}

// The decisions about all PUCCHs of format 0 of a resource. The first look at each of them knows
// nothing about the others. The next one takes into account what was found, and so on until nothing
// changes: a strong signal can hide others, and make others look like more than noise.
void PucchSequences::decide_group(size_t i) noexcept {
  const uint32_t group = neighbours_[i] | 1U << i;
  for_each_in(group, [&](size_t j) noexcept { decisions_[j] = decide_format0(j); });
  // The weakest first: a strong signal can pass for a weak one, not the other way round. So what
  // is not there is gone before the strong ones are judged.
  std::array<uint8_t, kMaxPucch> order{};
  size_t n = 0;
  for_each_in(group, [&](size_t j) noexcept { order[n++] = static_cast<uint8_t>(j); });
  constexpr int kLooks = 3;
  for (int look = 0; look < kLooks && n > 1; ++look) {
    std::sort(order.begin(), order.begin() + static_cast<std::ptrdiff_t>(n),
              [&](uint8_t a, uint8_t b) { return decisions_[a].signal < decisions_[b].signal; });
    bool changed = false;
    for (size_t k = 0; k < n; ++k) {
      const size_t j = order[k];
      const Decision before = decisions_[j];
      const NeighbourList list = neighbours_of(j, decisions_);
      const std::span<const Neighbour> neighbours(list.data(), list.size());
      Decision& decision = decisions_[j];
      decision = neighbours.empty() ? decide_format0(j) : decide_format0(j, neighbours);
      changed =
          changed || decision.present != before.present ||
          (decision.present && (decision.shift != before.shift || decision.bits != before.bits));
    }
    if (!changed) {
      break;
    }
  }
  decided_ |= group;
}

// Which of the other UEs send, in which shift and how strong. One entry for each shift.
PucchSequences::NeighbourList PucchSequences::neighbours_of(
    size_t i, std::span<const Decision> decisions) const noexcept {
  std::array<float, 12> energies{};
  for_each_in(neighbours_[i], [&](size_t j) noexcept {
    if (decisions[j].present) {
      energies[decisions[j].shift] += kSubcarriersPerRb * decisions[j].signal;
    }
  });
  NeighbourList neighbours;
  for (uint8_t s = 0; s < 12; ++s) {
    if (energies[s] > 0) {
      neighbours.push_back({.shift = s, .energy = energies[s]});
    }
  }
  return neighbours;
}

// The delays of a neighbour leave a part of its signal in all other shifts, and most in the near
// ones. Whatever they are, almost all of it lies in a few modes. As many of them are given up as
// rise above the noise, or kUnknown while the noise is not known, but all together no more than
// `largest`. The values in the other directions then hold nothing but the PUCCH itself and noise,
// whose distribution stays known.
PucchSequences::Subspace PucchSequences::subspace_of(std::span<const Neighbour> neighbours,
                                                     float noise, size_t largest) const noexcept {
  constexpr size_t kUnknown = 3;
  Subspace subspace{};
  size_t total = 0;
  for (size_t q = 0; q < neighbours.size(); ++q) {
    size_t n_modes = noise > 0 ? 1 : kUnknown;
    while (noise > 0 && n_modes < kRemovedModes &&
           neighbours[q].energy * geometry_.mode_power[n_modes] > 0.3F * noise) {
      ++n_modes;
    }
    subspace.n_modes[q] = n_modes;
    total += n_modes;
  }
  const auto end = subspace.n_modes.begin() + static_cast<std::ptrdiff_t>(neighbours.size());
  for (; total > largest; --total) {
    --*std::max_element(subspace.n_modes.begin(), end);
  }
  for (size_t e = 0; e < kRemovedModes; ++e) {
    for (size_t q = 0; q < neighbours.size(); ++q) {
      if (e < subspace.n_modes[q]) {
        Vector& vector = subspace.vectors[subspace.size];
        vector = mode_of(e, neighbours[q].shift);
        subspace.size += orthonormalize(subspace.span(), vector) > 1e-3F ? 1U : 0U;
      }
    }
  }
  return subspace;
}

PucchSequences::Vector PucchSequences::mode_of(size_t e, size_t shift) const noexcept {
  Vector mode{};
  std::copy_n(geometry_.modes[e].begin() + static_cast<std::ptrdiff_t>(11 - shift), 12,
              mode.begin());
  return mode;
}

// Mean energy that the neighbours leave in a direction, by the modes that were not given up.
float PucchSequences::leak_into(const Vector& direction, std::span<const Neighbour> neighbours,
                                const Subspace& subspace) const noexcept {
  float leak = 0;
  for (size_t q = 0; q < neighbours.size(); ++q) {
    for (size_t e = subspace.n_modes[q]; e < kDelayModes; ++e) {
      const float part = dot(mode_of(e, neighbours[q].shift), direction);
      leak += neighbours[q].energy * geometry_.mode_power[e] * part * part;
    }
  }
  return leak;
}

// As decide_format0() for a PUCCH alone, but without the directions that the neighbours fill. All
// others can take part in the measurement of the noise.
PucchSequences::Decision PucchSequences::decide_format0(
    size_t i, std::span<const Neighbour> neighbours) const noexcept {
  const PucchPdu& pdu = pdus_[i];
  const size_t n_antennas = grid_->n_antennas();
  const size_t n_looks = pdu.n_symbols * n_antennas;
  float all = 0;
  for (size_t look = 0; look < n_looks; ++look) {
    all += energy_of(turned_[look / n_antennas][look % n_antennas]);
  }
  const auto energy_in = [&](const Vector& direction) noexcept {
    float sum = 0;
    for (size_t look = 0; look < n_looks; ++look) {
      sum += std::norm(project(turned_[look / n_antennas][look % n_antennas], direction));
    }
    return sum;
  };

  const Hypotheses& hypotheses = hypotheses_of(pdu);
  Decision decision{};
  float noise = 0;
  // The first round finds the noise for the second one.
  for (int round = 0; round < 2; ++round) {
    // The PUCCH, its own slope and three values with noise need room.
    Subspace subspace = subspace_of(neighbours, noise, 12 - 2 - 3);
    float rest = all;
    for (const Vector& vector : subspace.span()) {
      rest -= energy_in(vector);
    }
    float signal = 0;
    float kept = 1;
    Vector best{};
    for (size_t h = 0; h < hypotheses.size; ++h) {
      const size_t s = (pdu.initial_cyclic_shift + size_t{hypotheses.list[h].shift}) % 12;
      Vector direction{};
      direction[s] = 1;
      const float left = orthonormalize(subspace.span(), direction);
      const float energy = energy_in(direction);
      if (energy >= signal) {
        signal = energy;
        kept = left;
        best = direction;
        decision.shift = static_cast<uint8_t>(s);
        decision.bits = hypotheses.list[h].bits;
      }
    }
    const float leak = leak_into(best, neighbours, subspace);
    subspace.vectors[subspace.size++] = best;
    Vector slope{};
    std::copy_n(geometry_.turned_slope.begin() + (11 - decision.shift), 12, slope.begin());
    orthonormalize(subspace.span(), slope);
    const size_t n_noise = n_looks * (12 - subspace.size - 1);
    rest -= signal + energy_in(slope);
    noise = std::max({rest, 1e-6F * all, 1e-30F}) / static_cast<float>(n_noise);
    judge({.signal = signal, .noise = rest, .n_signal = n_looks, .n_noise = n_noise}, leak,
          hypotheses.size, kSubcarriersPerRb, decision);
    decision.signal /= kept;
  }
  cf32 halves{};
  for (size_t look = 0; look < n_looks; ++look) {
    halves +=
        correlate_halves(planes_[look / n_antennas][look % n_antennas], decision.shift, geometry_);
  }
  decision.timing_offset_ns = delay_ns(halves);
  return decision;
}

}  // namespace gstack::phy::detail
