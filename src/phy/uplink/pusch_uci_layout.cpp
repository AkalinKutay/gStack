#include "phy/uplink/pusch_uci_layout.h"

#include <algorithm>

#include "phy/crc/polynomial.h"
#include "phy/polar/encoder_uci.h"

namespace gstack::phy::detail {
namespace {

// Offsets in 1/1000, by index: TS 38.213 V17.14.0 Tables 9.3-1 and 9.3-2.
constexpr std::array<uint32_t, 21> kBetaHarq = {1000,  2000,   2500,  3125,  4000,  5000,  6250,
                                                8000,  10000,  12625, 15875, 20000, 31000, 50000,
                                                80000, 126000, 600,   400,   200,   100,   50};
constexpr std::array<uint32_t, 19> kBetaCsi = {1125, 1250,  1375,  1625,  1750, 2000, 2250,
                                               2500, 2875,  3125,  3500,  4000, 5000, 6250,
                                               8000, 10000, 12625, 15875, 20000};
// alpha in 1/100: scaling of UCI-OnPUSCH, TS 38.331 V17.18.0 6.3.2.
constexpr std::array<uint32_t, 4> kAlpha = {50, 65, 80, 100};

constexpr uint64_t ceil_div(uint64_t a, uint64_t b) noexcept { return (a + b - 1) / b; }

// L of TS 38.212 V17.13.0 6.3.1.2.1 and 6.3.2.4.2. No part has the 360 bits that change it.
constexpr uint32_t crc_bits(uint32_t n_bits) noexcept {
  return n_bits < kMinPolarUciBits ? 0 : crc_length(n_bits <= 19 ? CrcType::Crc6 : CrcType::Crc11);
}

// Whether e bits can carry the part: TS 38.212 V17.13.0 5.3.1, with three parity check bits for up
// to 25 bits, and 5.4.1.3; the short codes of 5.3.3 can be cut to any length.
constexpr bool has_code(uint32_t n_bits, uint32_t e) noexcept {
  if (n_bits < kMinPolarUciBits) {
    return e != 0;
  }
  const uint32_t k = n_bits + crc_bits(n_bits);
  return (k <= 25 ? k + 3 : k) <= e && e <= kMaxPolarE;
}

// The indices that count are those of the parts that are there, and the one of the HARQ-ACK also
// where 6.2.7 reserves elements for it.
bool is_known(const PuschUci& uci) noexcept {
  const bool harq = uci.harq_bits != 0 || uci.csi1_bits != 0;
  return uint32_t{uci.harq_bits} + uci.csi1_bits + uci.csi2_bits <= 8 * kMaxUciBytes &&
         uci.alpha_scaling < kAlpha.size() && (!harq || uci.beta_offset_harq < kBetaHarq.size()) &&
         (uci.csi1_bits == 0 || uci.beta_offset_csi1 < kBetaCsi.size()) &&
         (uci.csi2_bits == 0 || (uci.csi1_bits != 0 && uci.beta_offset_csi2 < kBetaCsi.size()));
}

// First symbol from l on that is open to UCI, or closed: n_open.size() if there is none.
size_t find_symbol(std::span<const uint16_t> n_open, size_t l, bool open) noexcept {
  while (l < n_open.size() && (n_open[l] != 0) != open) {
    ++l;
  }
  return l;
}

// The loops of 6.2.7, which are the same for all parts.
class Placer {
 public:
  using Starts = std::array<size_t, 2>;  // first symbol by hop

  Placer(const PuschUciShape& shape, PuschUciLayout& out) noexcept
      : n_symbols_(shape.n_open.size()), first_hop_(shape.first_hop_symbols), out_(out) {}

  // open(l): elements of symbol l that the part may use. False if there are not enough.
  template <class Open>
  bool place(PuschUciPart part, uint32_t count, const Starts& start, const Open& open) noexcept {
    const uint32_t in_first_hop = first_hop_ < n_symbols_ ? count / 2 : count;
    // What does not fit into the first hop goes on in the second one. Reserved elements must not:
    // step 1 would choose some of them twice there, and step 5 would run out of them.
    const size_t end = part == PuschUciPart::Reserved ? first_hop_ : n_symbols_;
    return place_hop(part, in_first_hop, start[0], end, open) &&
           place_hop(part, count - in_first_hop, start[1], n_symbols_, open);
  }

  uint32_t placed(PuschUciPart part, size_t l) const noexcept {
    return placed_[static_cast<size_t>(part)][l];
  }

 private:
  template <class Open>
  bool place_hop(PuschUciPart part, uint32_t left, size_t l, size_t end,
                 const Open& open) noexcept {
    for (; left != 0; ++l) {
      if (l >= end) {
        return false;
      }
      const uint32_t n = open(l);
      if (n == 0) {
        continue;
      }
      const uint32_t used = std::min(left, n);
      out_.runs.push_back({.part = part,
                           .symbol = static_cast<uint8_t>(l),
                           .step = static_cast<uint16_t>(n / used),
                           .count = static_cast<uint16_t>(used)});
      placed_[static_cast<size_t>(part)][l] += used;
      left -= used;
    }
    return true;
  }

  size_t n_symbols_, first_hop_;
  PuschUciLayout& out_;
  std::array<std::array<uint32_t, kSymbolsPerSlot>, 4> placed_{};
};

}  // namespace

bool make_pusch_uci_layout(const PuschUci& uci, const PuschUciShape& shape,
                           PuschUciLayout& out) noexcept {
  out.n_reserved = out.n_harq = out.n_csi1 = out.n_csi2 = out.n_taken = 0;
  out.punctured = false;
  out.runs.clear();
  if (uci.harq_bits == 0 && uci.csi1_bits == 0 && uci.csi2_bits == 0) {
    return true;
  }
  if (!is_known(uci)) {
    return false;
  }

  const std::span<const uint16_t> n_open = shape.n_open;
  const auto after_dmrs = [&](size_t hop) noexcept {
    return find_symbol(n_open, find_symbol(n_open, hop, false), true);
  };
  const Placer::Starts for_harq = {after_dmrs(0), after_dmrs(shape.first_hop_symbols)};
  const Placer::Starts for_csi = {find_symbol(n_open, 0, true),
                                  find_symbol(n_open, shape.first_hop_symbols, true)};
  uint32_t total = 0;
  uint32_t total_after_dmrs = 0;
  for (size_t l = 0; l < n_open.size(); ++l) {
    total += n_open[l];
    total_after_dmrs += l >= for_harq[0] ? n_open[l] : 0U;
  }

  // Q' of TS 38.212 V17.13.0 6.3.2.4.1.1 to 6.3.2.4.1.3.
  const auto elements = [&](uint32_t n_bits, uint32_t beta, uint64_t limit) noexcept {
    const uint64_t wanted = ceil_div(uint64_t{n_bits + crc_bits(n_bits)} * beta * total,
                                     uint64_t{1000} * shape.code_block_bits);
    return static_cast<uint32_t>(std::min(wanted, limit));
  };
  const auto csi_elements = [&](uint32_t n_bits, uint8_t index, uint64_t limit) noexcept {
    return n_bits == 0 ? 0U : elements(n_bits, kBetaCsi[index], limit);
  };
  const uint64_t alpha = kAlpha[uci.alpha_scaling];
  const uint64_t harq_limit = ceil_div(alpha * total_after_dmrs, 100);
  const uint64_t limit = ceil_div(alpha * total, 100);
  const bool few = uci.harq_bits <= 2;
  const uint32_t beta_harq = kBetaHarq[uci.beta_offset_harq];
  const uint32_t n_harq = uci.harq_bits == 0 ? 0 : elements(uci.harq_bits, beta_harq, harq_limit);
  const uint32_t n_reserved = few ? elements(2, beta_harq, harq_limit) : 0;
  const uint32_t before_csi1 = few ? n_reserved : n_harq;
  const uint32_t n_csi1 = csi_elements(uci.csi1_bits, uci.beta_offset_csi1,
                                       limit - std::min<uint64_t>(limit, before_csi1));
  const uint32_t before_csi2 = (few ? 0 : n_harq) + n_csi1;
  const uint32_t n_csi2 = csi_elements(uci.csi2_bits, uci.beta_offset_csi2,
                                       limit - std::min<uint64_t>(limit, before_csi2));
  const auto fits = [&](uint32_t n_bits, uint32_t n) noexcept {
    return n_bits == 0 || has_code(n_bits, n * shape.qam_order);
  };
  if (!fits(uci.harq_bits, n_harq) || !fits(uci.csi1_bits, n_csi1) ||
      !fits(uci.csi2_bits, n_csi2)) {
    return false;
  }
  out.n_reserved = static_cast<uint16_t>(n_reserved);
  out.n_harq = static_cast<uint16_t>(n_harq);
  out.n_csi1 = static_cast<uint16_t>(n_csi1);
  out.n_csi2 = static_cast<uint16_t>(n_csi2);
  out.n_taken = static_cast<uint16_t>(before_csi2 + n_csi2);
  out.punctured = few && uci.harq_bits != 0;

  // Steps 1, 2, 3 and 5. The reserved elements remain open to CSI part 2 and the UL-SCH.
  using enum PuschUciPart;
  Placer placer(shape, out);
  const auto free = [&](size_t l) noexcept {
    return n_open[l] - (few ? 0 : placer.placed(Harq, l)) - placer.placed(Csi1, l) -
           placer.placed(Csi2, l);
  };
  return placer.place(Reserved, n_reserved, for_harq,
                      [&](size_t l) noexcept { return uint32_t{n_open[l]}; }) &&
         (few || placer.place(Harq, n_harq, for_harq, free)) &&
         placer.place(Csi1, n_csi1, for_csi,
                      [&](size_t l) noexcept { return free(l) - placer.placed(Reserved, l); }) &&
         placer.place(Csi2, n_csi2, for_csi, free) &&
         (!out.punctured || placer.place(Harq, n_harq, for_harq, [&](size_t l) noexcept {
           return placer.placed(Reserved, l);
         }));
}

}  // namespace gstack::phy::detail
