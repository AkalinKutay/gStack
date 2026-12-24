#include "phy/downlink/pdsch_mapping.h"

#include <algorithm>
#include <bit>

#include "common/types.h"
#include "phy/common/limits.h"
#include "phy/common/tb_size.h"
#include "phy/modulation/mapper.h"
#include "phy/sequences/gold.h"
#include "phy/sequences/reference_signals.h"

namespace gstack::phy::detail {
namespace {

constexpr uint32_t kAllRes = 0xFFF;
constexpr uint32_t kCdmGroup0 = 0x555;  // DM-RS type 1, TS 38.211 V17.11.0 Table 7.4.1.1.2-1
constexpr uint32_t kDmrsPerRb = 6;
// 10^(3 / 20), TS 38.214 V17.16.0 Table 4.1-1: the DM-RS over the data if no CDM group of their
// symbols carries data.
constexpr float kDmrsBoost = 1.41253754F;
constexpr uint32_t kAllSymbols = (uint32_t{1} << kSymbolsPerSlot) - 1;

constexpr uint32_t bits_below(uint32_t n) noexcept { return (uint32_t{1} << n) - 1; }

}  // namespace

uint16_t dmrs_symbols(uint32_t first, uint32_t additional, uint32_t end) noexcept {
  if (first < 2 || first > 3 || end <= first || end > kSymbolsPerSlot || additional > 3 ||
      (first == 3 && additional == 3)) {
    return 0;
  }
  constexpr auto symbols = [](auto... l) { return ((uint32_t{1} << l) | ... | 0U); };
  // By dmrs-AdditionalPosition, for l_d up to 7, 9, 11, 12 and 14.
  constexpr std::array<std::array<uint32_t, 5>, 4> kAdditional = {{
      {0, 0, 0, 0, 0},
      {0, symbols(7), symbols(9), symbols(9), symbols(11)},
      {0, symbols(7), symbols(6, 9), symbols(6, 9), symbols(7, 11)},
      {0, symbols(7), symbols(6, 9), symbols(5, 8, 11), symbols(5, 8, 11)},
  }};
  const size_t column = end <= 7 ? 0 : end <= 9 ? 1 : end <= 11 ? 2 : end == 12 ? 3 : 4;
  return static_cast<uint16_t>(symbols(first) | kAdditional[additional][column]);
}

VrbToPrb::VrbToPrb(const PdschPdu& pdu) noexcept {
  const bool dedicated = pdu.vrb_context == kVrbDedicated;
  n_vrb_ = dedicated ? pdu.bwp_size : pdu.n_bwp_init_rb;
  first_prb_ = dedicated ? 0 : pdu.coreset_start_prb;
  if (!pdu.vrb_interleaved) {
    bundle_size_ = std::max(n_vrb_, 1U);
    return;
  }
  bundle_size_ = pdu.vrb_bundle_size;
  // Bundles start at multiples of their size, counted from CRB 0; in the type 0 search space from
  // the first RB of CORESET 0.
  if (pdu.vrb_context != kVrbType0Css) {
    cut_ = (uint32_t{pdu.bwp_start_crb} + first_prb_) % bundle_size_;
  }
  const uint32_t n_bundles = (n_vrb_ + cut_ + bundle_size_ - 1) / bundle_size_;
  last_bundle_ = n_bundles - 1;
  columns_ = n_bundles / 2;
}

bool PdschResources::init(const PdschPdu& pdu, const PdschCell& cell, uint8_t ssb_blocks,
                          uint32_t n_rb) noexcept {
  GSTACK_ASSERT(n_rb <= kMaxCarrierRb);
  n_rb_ = n_rb;
  n_runs_ = 0;
  n_prb_ = 0;
  closed_symbols_ = 0;

  const bool common = pdu.vrb_context != kVrbDedicated;
  if (pdu.vrb_context > kVrbType0Css || pdu.ref_point > kRefPointCoreset0 ||
      (pdu.ref_point == kRefPointCoreset0) != (pdu.vrb_context == kVrbType0Css) ||
      pdu.bwp_start_crb < cell.offset_to_carrier ||
      uint32_t{pdu.bwp_start_crb} + pdu.bwp_size > cell.offset_to_carrier + n_rb) {
    return false;
  }
  offset_to_crb_ = cell.offset_to_carrier;
  reference_rb_ =
      pdu.ref_point == kRefPointCoreset0 ? uint32_t{pdu.bwp_start_crb} + pdu.coreset_start_prb : 0;

  // TS 38.214 V17.16.0 Table 5.1.2.1-1, mapping type A, the only one that the cell uses.
  const uint32_t end_symbol = uint32_t{pdu.start_symbol} + pdu.n_symbols;
  if (pdu.start_symbol > cell.dmrs_type_a_position || pdu.n_symbols < 3 ||
      end_symbol > kSymbolsPerSlot) {
    return false;
  }
  symbols_ = bits_below(end_symbol) & ~bits_below(pdu.start_symbol);

  // DCI 1_0, which all common search spaces have, implies pos2 and no data next to the DM-RS,
  // TS 38.214 V17.16.0 5.1.6.2.
  bool known = false;
  for (uint32_t additional = common ? 2U : 0U; additional < (common ? 3U : 4U); ++additional) {
    known = known ||
            pdu.dmrs_symbol_mask == dmrs_symbols(cell.dmrs_type_a_position, additional, end_symbol);
  }
  if (!known || pdu.dmrs_symbol_mask == 0 || pdu.n_cdm_groups_no_data < (common ? 2 : 1) ||
      pdu.n_cdm_groups_no_data > 2) {
    return false;
  }
  dmrs_symbols_ = pdu.dmrs_symbol_mask;
  dmrs_res_ = pdu.n_cdm_groups_no_data == 1 ? kCdmGroup0 : kAllRes;

  if (!add_vrbs(pdu, pdu.bwp_start_crb - offset_to_crb_, pdu.bwp_size) ||
      !add_ssb(pdu, cell, ssb_blocks)) {
    return false;
  }
  for (const ReservedRe& reserved : pdu.reserved) {
    const uint32_t begin = reserved.start_crb;
    const uint32_t end = begin + reserved.n_rb;
    if (end > offset_to_crb_) {
      close(std::max(begin, offset_to_crb_) - offset_to_crb_, end - offset_to_crb_,
            reserved.symbol_mask, reserved.re_mask);
    }
  }
  if (!is_dmrs_free()) {
    return false;
  }

  n_re_ = 0;
  for_each_stretch([this](size_t, uint32_t begin, uint32_t end, uint32_t res) noexcept {
    n_re_ += (end - begin) * static_cast<uint32_t>(std::popcount(res));
  });
  const auto n_dmrs = static_cast<uint32_t>(std::popcount(dmrs_symbols_)) *
                      static_cast<uint32_t>(std::popcount(dmrs_res_));
  const auto re_per_prb = static_cast<uint32_t>(kSubcarriersPerRb) * pdu.n_symbols - n_dmrs;
  tbs_n_re_ = std::min(kMaxTbsRePerPrb, re_per_prb) * n_prb_;
  return true;
}

// first_rb, n_rb: RBs of the BWP in the grid.
bool PdschResources::add_vrbs(const PdschPdu& pdu, uint32_t first_rb, uint32_t n_rb) noexcept {
  const bool dedicated = pdu.vrb_context == kVrbDedicated;
  if (pdu.vrb_interleaved &&
      !(pdu.vrb_bundle_size == 2 || (dedicated && pdu.vrb_bundle_size == 4))) {
    return false;
  }
  const VrbToPrb to_prb(pdu);
  const auto add = [&](uint32_t vrb) noexcept {
    // The CORESET of a common search space may begin so high that not all of its VRBs are usable.
    const uint32_t prb = vrb < to_prb.n_vrb() ? to_prb(vrb) : n_rb;
    if (prb >= n_rb) {
      return false;
    }
    const auto rb = static_cast<uint16_t>(first_rb + prb);
    if (n_runs_ != 0 && runs_[n_runs_ - 1].end == rb) {
      ++runs_[n_runs_ - 1].end;
    } else {
      runs_[n_runs_++] = {.begin = rb, .end = static_cast<uint16_t>(rb + 1)};
    }
    ++n_prb_;
    return true;
  };

  if (pdu.freq.type == kFreqAllocRange) {
    const uint32_t begin = pdu.freq.start_vrb;
    const uint32_t end = begin + pdu.freq.n_vrb;
    for (uint32_t vrb = begin; vrb < end; ++vrb) {
      if (!add(vrb)) {
        return false;
      }
    }
    return n_prb_ != 0;
  }
  if (pdu.freq.type != kFreqAllocBitmap || !dedicated || pdu.vrb_interleaved) {
    return false;
  }
  const std::array<uint8_t, 14>& bitmap = pdu.freq.vrb_bitmap;
  for (uint32_t vrb = 0; vrb < 8 * bitmap.size(); ++vrb) {
    if ((bitmap[vrb / 8] >> (7 - vrb % 8) & 1) != 0 && !add(vrb)) {
      return false;
    }
  }
  return n_prb_ != 0;
}

// TS 38.214 V17.16.0 5.1.4: all of an RB that an SS/PBCH block touches is lost in its symbols.
bool PdschResources::add_ssb(const PdschPdu& pdu, const PdschCell& cell,
                             uint8_t ssb_blocks) noexcept {
  // TS 38.213 V17.14.0 4.1, case C: symbols {2, 8} + 14 n for blocks 2n and 2n + 1.
  const uint32_t ssb_symbols =
      ((ssb_blocks & 0x55) != 0 ? 0b1111U << 2 : 0) | ((ssb_blocks & 0xAA) != 0 ? 0b1111U << 8 : 0);
  const bool overlap =
      (ssb_symbols & symbols_) != 0 && std::ranges::any_of(runs(), [&](const Run& run) noexcept {
        return run.begin < cell.ssb_end && run.end > cell.ssb_begin;
      });
  if (!overlap) {
    return true;
  }
  if (!pdu.rate_match_ssb) {
    return false;
  }
  close(cell.ssb_begin, cell.ssb_end, ssb_symbols, kAllRes);
  return true;
}

void PdschResources::close(uint32_t begin, uint32_t end, uint32_t symbols, uint32_t res) noexcept {
  end = std::min(end, n_rb_);
  res &= kAllRes;
  if (begin >= end || res == 0) {
    return;
  }
  for (uint32_t rest = symbols & symbols_ & kAllSymbols; rest != 0; rest &= rest - 1) {
    const auto l = static_cast<size_t>(std::countr_zero(rest));
    std::array<uint16_t, kMaxCarrierRb>& row = closed_[l];
    if (!has_closed(l)) {
      std::fill_n(row.begin(), n_rb_, uint16_t{0});
      closed_symbols_ |= uint32_t{1} << l;
    }
    for (uint32_t rb = begin; rb < end; ++rb) {
      row[rb] = static_cast<uint16_t>(row[rb] | res);
    }
  }
}

// TS 38.214 V17.16.0 5.1.4: no RE of the DM-RS may be lost; 5.1.6.2: nor may a CSI-RS lie in a CDM
// group that the DCI keeps free of data.
bool PdschResources::is_dmrs_free() const noexcept {
  for (uint32_t rest = dmrs_symbols_ & closed_symbols_; rest != 0; rest &= rest - 1) {
    const auto& row = closed_[static_cast<size_t>(std::countr_zero(rest))];
    for (const Run& run : runs()) {
      for (size_t rb = run.begin; rb < run.end; ++rb) {
        if ((row[rb] & dmrs_res_) != 0) {
          return false;
        }
      }
    }
  }
  return true;
}

template <class Write>
void PdschResources::for_each_stretch(const Write& write) const noexcept {
  for (uint32_t rest = symbols_; rest != 0; rest &= rest - 1) {
    const auto l = static_cast<size_t>(std::countr_zero(rest));
    const uint32_t res = is_dmrs_symbol(l) ? kAllRes & ~dmrs_res_ : kAllRes;
    if (res == 0) {
      continue;
    }
    for (const Run& run : runs()) {
      if (!has_closed(l)) {
        write(l, uint32_t{run.begin}, uint32_t{run.end}, res);
        continue;
      }
      const std::array<uint16_t, kMaxCarrierRb>& row = closed_[l];
      for (uint32_t begin = run.begin; begin < run.end;) {
        uint32_t end = begin + 1;
        while (end < run.end && row[end] == row[begin]) {
          ++end;
        }
        if (const uint32_t open = res & ~uint32_t{row[begin]}; open != 0) {
          write(l, begin, end, open);
        }
        begin = end;
      }
    }
  }
}

void PdschResources::write_data(uint8_t qam_order, const uint8_t* bits, float amplitude,
                                ResourceGrid& grid) const noexcept {
  size_t next = 0;  // i of d(i)
  for_each_stretch([&](size_t l, uint32_t begin, uint32_t end, uint32_t res) noexcept {
    const std::span<cf32> rbs =
        grid.symbol(0, l).subspan(begin * kSubcarriersPerRb, (end - begin) * kSubcarriersPerRb);
    if (res == kAllRes) {
      map(qam_order, bits, next, amplitude, rbs);
      next += rbs.size();
      return;
    }
    std::array<uint8_t, kSubcarriersPerRb> subcarriers{};
    size_t per_rb = 0;
    for (uint32_t rest = res; rest != 0; rest &= rest - 1) {
      subcarriers[per_rb++] = static_cast<uint8_t>(std::countr_zero(rest));
    }
    // Only the part that is written is read. NOLINTNEXTLINE(cppcoreguidelines-pro-type-member-init)
    std::array<cf32, kMaxCarrierRb * kSubcarriersPerRb> symbols;
    const size_t count = per_rb * (end - begin);
    map(qam_order, bits, next, amplitude, std::span(symbols).first(count));
    next += count;
    const cf32* from = symbols.data();
    for (cf32* rb = rbs.data(); rb != rbs.data() + rbs.size(); rb += kSubcarriersPerRb) {
      for (size_t i = 0; i < per_rb; ++i) {
        rb[subcarriers[i]] = *from++;
      }
    }
  });
}

void PdschResources::write_dmrs(uint32_t slot, uint32_t n_id, uint32_t n_scid, float amplitude,
                                ResourceGrid& grid) const noexcept {
  uint32_t first = n_rb_;
  uint32_t end = 0;
  for (const Run& run : runs()) {
    first = std::min<uint32_t>(first, run.begin);
    end = std::max<uint32_t>(end, run.end);
  }
  amplitude *= dmrs_res_ == kAllRes ? kDmrsBoost : 1;

  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-member-init): only the part that is written is read
  std::array<cf32, kMaxCarrierRb * kDmrsPerRb> sequence;
  for (uint32_t rest = dmrs_symbols_; rest != 0; rest &= rest - 1) {
    const auto l = static_cast<uint32_t>(std::countr_zero(rest));
    // TS 38.211 V17.11.0 7.4.1.1.2, port 1000: r(m) on subcarrier 2m from the reference point on.
    gold_qpsk(dmrs_c_init(slot, l, n_id, n_scid),
              (offset_to_crb_ + first - reference_rb_) * kDmrsPerRb, amplitude,
              std::span(sequence).first(size_t{end - first} * kDmrsPerRb));
    cf32* const symbol = grid.symbol(0, l).data();
    for (const Run& run : runs()) {
      const cf32* from = &sequence[size_t{run.begin - first} * kDmrsPerRb];
      cf32* const to = symbol + run.begin * kSubcarriersPerRb;
      const size_t count = size_t{uint32_t{run.end} - run.begin} * kDmrsPerRb;
      for (size_t i = 0; i < count; ++i) {
        to[2 * i] = from[i];
      }
    }
  }
}

}  // namespace gstack::phy::detail
