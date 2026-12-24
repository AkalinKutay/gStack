#include "phy/downlink/pdcch.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <span>

#include "common/types.h"
#include "phy/crc/crc.h"
#include "phy/modulation/mapper.h"
#include "phy/polar/encoder.h"
#include "phy/polar/encoder_uci.h"
#include "phy/polar/rate_match.h"
#include "phy/sequences/gold.h"
#include "phy/sequences/reference_signals.h"

namespace gstack::phy {
namespace {

constexpr uint32_t kRegsPerCce = 6;
constexpr uint32_t kRbsPerGroup = 6;  // of frequencyDomainResources
constexpr uint32_t kGroups = 45;      // its bits
constexpr uint32_t kMaxRbs = kGroups * kRbsPerGroup;
constexpr uint32_t kMaxCcePerDci = 16;
constexpr uint32_t kDataPerRb = 9;  // of the 12 REs of a REG
constexpr uint32_t kDmrsPerRb = 3;
constexpr uint32_t kBitsPerCce = kRegsPerCce * kDataPerRb * 2;
constexpr uint32_t kMinPayloadBits = 12;  // TS 38.212 V17.13.0 7.3.1: smaller ones are padded
constexpr uint32_t kMaxPayloadBits = 140;
constexpr uint32_t kCrcBits = 24;

// RBs of a CORESET, counted from its lowest one. Ten groups share a word, so that neither a group
// nor a REG bundle, which never leaves its group, crosses into the next word.
class RbSet {
 public:
  void add(uint32_t first, uint32_t count) noexcept {
    words_[first / kPerWord] |= ((uint64_t{1} << count) - 1) << (first % kPerWord);
  }
  void add(const RbSet& other) noexcept {
    for (size_t i = 0; i < words_.size(); ++i) {
      words_[i] |= other.words_[i];
    }
  }
  void remove(const RbSet& other) noexcept {
    for (size_t i = 0; i < words_.size(); ++i) {
      words_[i] &= ~other.words_[i];
    }
  }
  // Bit i: RB i of the group.
  uint32_t group(uint32_t index) const noexcept {
    const uint32_t first = index * kRbsPerGroup;
    return static_cast<uint32_t>(words_[first / kPerWord] >> (first % kPerWord)) & 0x3F;
  }

 private:
  static constexpr uint32_t kPerWord = 60;
  std::array<uint64_t, (kMaxRbs + kPerWord - 1) / kPerWord> words_{};
};

struct Coreset {
  std::array<uint16_t, kGroups> group_crb{};  // first CRB of every group of six, ascending
  uint32_t n_groups = 0;
  uint32_t reference_crb = 0;  // of the DM-RS, TS 38.211 V17.11.0 7.4.1.3.2
  uint32_t first_symbol = 0;
  uint32_t n_symbols = 0;
  uint32_t n_cce = 0;
  // REG bundles, TS 38.211 V17.11.0 7.3.2.2. REGs count in time first and a bundle has L of them, a
  // multiple of n_symbols: it always is a set of whole RBs.
  uint32_t bundles_per_cce = 0;  // 6 / L
  uint32_t bundle_rbs = 0;       // L / n_symbols
  uint32_t n_bundles = 0;        // N_REG / L
  uint32_t rows = 1;             // R; without interleaving f(j) = j, which is R = 1, n_shift = 0
  uint32_t shift = 0;            // n_shift
};

bool is_bundle_size(uint32_t bundle, uint32_t n_symbols) noexcept {
  return bundle == 6 || bundle == (n_symbols == 1 ? 2 : n_symbols);
}

// Nothing tells a UE another mapping for CORESET 0 than TS 38.211 V17.11.0 7.3.2.2, or another size
// than TS 38.213 V17.14.0 Table 13-4.
bool is_coreset0(const PdcchPdu& pdu) noexcept {
  const bool has_size = (pdu.bwp_size == 24 && (pdu.n_symbols == 2 || pdu.n_symbols == 3)) ||
                        (pdu.bwp_size == 48 && (pdu.n_symbols == 1 || pdu.n_symbols == 2));
  return has_size && pdu.cce_reg_mapping == kCceRegInterleaved && pdu.reg_bundle_size == 6 &&
         pdu.interleaver_size == 2 && pdu.precoder_granularity == kPrecoderRegBundle;
}

// False if the standard does not define such a CORESET or if it leaves the BWP or the grid, whose
// RBs are the CRBs [grid_begin, grid_end).
[[nodiscard]] bool make_coreset(const PdcchPdu& pdu, uint32_t grid_begin, uint32_t grid_end,
                                Coreset& coreset) noexcept {
  const uint32_t bwp_begin = pdu.bwp_start_crb;
  const uint32_t bwp_end = bwp_begin + pdu.bwp_size;
  if (bwp_begin < grid_begin || bwp_end > grid_end || pdu.n_symbols < 1 || pdu.n_symbols > 3 ||
      uint32_t{pdu.start_symbol} + pdu.n_symbols > kSymbolsPerSlot ||
      pdu.precoder_granularity > kPrecoderAllContiguousRbs) {
    return false;
  }

  if (pdu.coreset_type == kCoreset0) {
    if (!is_coreset0(pdu)) {
      return false;
    }
    for (uint32_t first = bwp_begin; first < bwp_end; first += kRbsPerGroup) {
      coreset.group_crb[coreset.n_groups++] = static_cast<uint16_t>(first);
    }
    coreset.reference_crb = bwp_begin;
  } else if (pdu.coreset_type == kCoresetOther) {
    if (pdu.freq_domain_bitmap == 0 || pdu.freq_domain_bitmap >> kGroups != 0) {
      return false;
    }
    // TS 38.213 V17.14.0 10.1.
    const uint32_t first_group = (bwp_begin + kRbsPerGroup - 1) / kRbsPerGroup * kRbsPerGroup;
    for (uint64_t rest = pdu.freq_domain_bitmap; rest != 0;) {
      const auto bit = static_cast<uint32_t>(63 - std::countl_zero(rest));
      rest ^= uint64_t{1} << bit;
      const uint32_t first = first_group + (kGroups - 1 - bit) * kRbsPerGroup;
      if (first + kRbsPerGroup > bwp_end) {
        return false;
      }
      coreset.group_crb[coreset.n_groups++] = static_cast<uint16_t>(first);
    }
  } else {
    return false;
  }

  const uint32_t bundle = pdu.reg_bundle_size;
  const uint32_t n_reg = coreset.n_groups * kRbsPerGroup * pdu.n_symbols;
  if (pdu.cce_reg_mapping == kCceRegInterleaved) {
    const uint32_t rows = pdu.interleaver_size;
    if (!is_bundle_size(bundle, pdu.n_symbols) || (rows != 2 && rows != 3 && rows != 6) ||
        n_reg % (bundle * rows) != 0) {
      return false;
    }
    coreset.rows = rows;
    coreset.shift = pdu.shift_index;
  } else if (pdu.cce_reg_mapping != kCceRegNonInterleaved || bundle != 6) {
    return false;
  }
  coreset.first_symbol = pdu.start_symbol;
  coreset.n_symbols = pdu.n_symbols;
  coreset.n_cce = n_reg / kRegsPerCce;
  coreset.bundles_per_cce = kRegsPerCce / bundle;
  coreset.bundle_rbs = bundle / pdu.n_symbols;
  coreset.n_bundles = n_reg / bundle;
  return true;
}

bool is_place(const Coreset& coreset, const DciPdu& dci) noexcept {
  const uint32_t level = dci.aggregation_level;
  // Candidates start at multiples of their level, TS 38.213 V17.14.0 10.1.
  return std::has_single_bit(level) && level <= kMaxCcePerDci && dci.cce_index % level == 0 &&
         dci.cce_index + level <= coreset.n_cce;
}

RbSet rbs_of(const Coreset& coreset, const DciPdu& dci) noexcept {
  RbSet set;
  const uint32_t columns = coreset.n_bundles / coreset.rows;  // C
  const uint32_t begin = dci.cce_index * coreset.bundles_per_cce;
  const uint32_t end = begin + dci.aggregation_level * coreset.bundles_per_cce;
  for (uint32_t x = begin; x < end; ++x) {
    const uint32_t bundle =
        (x % coreset.rows * columns + x / coreset.rows + coreset.shift) % coreset.n_bundles;
    set.add(bundle * coreset.bundle_rbs, coreset.bundle_rbs);
  }
  return set;
}

// Every set of contiguous RBs of the CORESET with an RB of the given ones.
RbSet contiguous_sets(const Coreset& coreset, const RbSet& rbs) noexcept {
  RbSet result;
  for (uint32_t begin = 0; begin < coreset.n_groups;) {
    uint32_t end = begin;
    uint32_t used = 0;
    do {
      used |= rbs.group(end);
      ++end;
    } while (end < coreset.n_groups &&
             coreset.group_crb[end] == coreset.group_crb[end - 1] + kRbsPerGroup);
    for (; begin < end; ++begin) {
      result.add(begin * kRbsPerGroup, used != 0 ? kRbsPerGroup : 0);
    }
  }
  return result;
}

struct RbList {
  std::array<uint16_t, kMaxRbs> crb{};  // the first size ones, ascending
  uint32_t size = 0;
};

RbList list_of(const Coreset& coreset, const RbSet& rbs) noexcept {
  RbList list;
  for (uint32_t group = 0; group < coreset.n_groups; ++group) {
    const uint32_t members = rbs.group(group);
    for (uint32_t i = 0; i < kRbsPerGroup; ++i) {
      list.crb[list.size] = static_cast<uint16_t>(coreset.group_crb[group] + i);
      list.size += members >> i & 1;
    }
  }
  return list;
}

// CRC attachment to scrambling; e = 108 bits per CCE. False if there is no code for the sizes.
bool encode_bits(const DciPdu& dci, uint8_t* e) noexcept {
  const uint32_t a_bits = dci.payload_bits;
  const uint32_t e_bits = dci.aggregation_level * kBitsPerCce;
  PolarCode code;
  if (a_bits < kMinPayloadBits || a_bits > kMaxPayloadBits ||
      !make_polar_code(polar_dl_params(a_bits + kCrcBits, e_bits), code)) {
    return false;
  }

  // The CRC is the one of 24 ones and the payload, TS 38.212 V17.13.0 7.3.2.
  constexpr size_t kOnes = kCrcBits / 8;
  std::array<uint8_t, kOnes + (kMaxPayloadBits + kCrcBits + 7) / 8> bits{};
  std::fill_n(bits.begin(), kOnes, uint8_t{0xFF});
  std::copy(dci.payload.begin(), dci.payload.end(), bits.begin() + kOnes);
  const uint32_t parity = crc(CrcType::Crc24C, bits.data(), kCrcBits + a_bits) ^ dci.rnti;
  const std::array<uint8_t, kCrcBits / 8> parity_bits = {static_cast<uint8_t>(parity >> 16),
                                                         static_cast<uint8_t>(parity >> 8),
                                                         static_cast<uint8_t>(parity)};
  uint8_t* const c = bits.data() + kOnes;
  copy_bits(parity_bits.data(), 0, c, a_bits, kCrcBits);

  PolarBits d;
  polar_encode(code, c, d);
  polar_rate_match(code, d, e);
  // TS 38.211 V15.8.0 7.3.2.3; the formula is not legible in V17.11.0.
  const uint32_t c_init =
      (uint32_t{dci.scrambling_rnti} << 16 | dci.scrambling_id) & ((uint32_t{1} << 31) - 1);
  gold_scramble(c_init, 0, e_bits, e);
  return true;
}

// Addresses the RBs of the grid by CRB.
class GridWriter {
 public:
  GridWriter(ResourceGrid& grid, uint32_t offset_to_carrier, uint32_t slot,
             const Coreset& coreset) noexcept
      : grid_(grid), offset_to_carrier_(offset_to_carrier), slot_(slot), coreset_(coreset) {}

  // TS 38.211 V17.11.0 7.3.2.5: k first, then l, around the DM-RS.
  void write_data(const RbList& rbs, const uint8_t* bits, float amplitude) noexcept {
    std::array<cf32, size_t{kMaxCcePerDci} * kRegsPerCce * kDataPerRb> symbols;
    map(2, bits, 0, amplitude,
        std::span(symbols).first(size_t{rbs.size} * coreset_.n_symbols * kDataPerRb));
    const cf32* from = symbols.data();
    for (uint32_t l = 0; l < coreset_.n_symbols; ++l) {
      cf32* const symbol = grid_.symbol(0, coreset_.first_symbol + l).data();
      for (uint32_t i = 0; i < rbs.size; ++i) {
        cf32* const re = symbol + first_subcarrier(rbs.crb[i]);
        re[0] = from[0];
        std::copy_n(from + 1, 3, re + 2);
        std::copy_n(from + 4, 3, re + 6);
        std::copy_n(from + 7, 2, re + 10);
        from += kDataPerRb;
      }
    }
  }

  // TS 38.211 V17.11.0 7.4.1.3.
  void write_dmrs(const RbList& rbs, uint32_t n_id, float amplitude) noexcept {
    if (rbs.size == 0) {
      return;
    }
    const uint32_t first = rbs.crb[0];
    const uint32_t n_rb = rbs.crb[rbs.size - 1] + 1U - first;
    // A CORESET with gaps can span more RBs than it has, but not more than the bitmap covers.
    std::array<cf32, size_t{kMaxRbs} * kDmrsPerRb> sequence;
    for (uint32_t l = coreset_.first_symbol; l < coreset_.first_symbol + coreset_.n_symbols; ++l) {
      gold_qpsk(dmrs_c_init(slot_, l, n_id), kDmrsPerRb * (first - coreset_.reference_crb),
                amplitude, std::span(sequence).first(size_t{n_rb} * kDmrsPerRb));
      cf32* const symbol = grid_.symbol(0, l).data();
      for (uint32_t i = 0; i < rbs.size; ++i) {
        const cf32* const r = &sequence[size_t{rbs.crb[i] - first} * kDmrsPerRb];
        cf32* const re = symbol + first_subcarrier(rbs.crb[i]);
        re[1] = r[0];
        re[5] = r[1];
        re[9] = r[2];
      }
    }
  }

 private:
  size_t first_subcarrier(uint32_t crb) const noexcept {
    return size_t{crb - offset_to_carrier_} * kSubcarriersPerRb;
  }

  ResourceGrid& grid_;
  uint32_t offset_to_carrier_;
  uint32_t slot_;
  const Coreset& coreset_;
};

float amplitude_of(const DciPdu& dci) noexcept { return std::pow(10.0F, dci.power_offset_db / 20); }

}  // namespace

uint16_t PdcchEncoder::encode(SlotPoint slot, const PdcchPdu& pdu,
                              ResourceGrid& grid) const noexcept {
  Coreset coreset;
  if (!make_coreset(pdu, offset_to_carrier_,
                    offset_to_carrier_ + static_cast<uint32_t>(grid.n_rb()), coreset)) {
    return static_cast<uint16_t>((uint32_t{1} << pdu.dci.size()) - 1);
  }
  GridWriter writer(grid, offset_to_carrier_, slot.slot, coreset);
  uint32_t invalid = 0;
  RbSet written;
  for (uint32_t i = 0; i < pdu.dci.size(); ++i) {
    const DciPdu& dci = pdu.dci[i];
    std::array<uint8_t, kMaxCcePerDci * kBitsPerCce / 8> bits{};
    if (!is_place(coreset, dci) || !encode_bits(dci, bits.data())) {
      invalid |= uint32_t{1} << i;
      continue;
    }
    const RbSet rbs = rbs_of(coreset, dci);
    const RbList list = list_of(coreset, rbs);
    const float amplitude = amplitude_of(dci);
    writer.write_data(list, bits.data(), amplitude);
    writer.write_dmrs(list, dci.scrambling_id, amplitude);
    written.add(rbs);
  }
  if (pdu.precoder_granularity == kPrecoderAllContiguousRbs) {
    // The UE also expects the DM-RS around its PDCCH, but no DCI may lose its own to another one.
    for (uint32_t i = 0; i < pdu.dci.size(); ++i) {
      const DciPdu& dci = pdu.dci[i];
      if ((invalid >> i & 1) == 0) {
        RbSet around = contiguous_sets(coreset, rbs_of(coreset, dci));
        around.remove(written);
        writer.write_dmrs(list_of(coreset, around), dci.scrambling_id, amplitude_of(dci));
      }
    }
  }
  return static_cast<uint16_t>(invalid);
}

}  // namespace gstack::phy
