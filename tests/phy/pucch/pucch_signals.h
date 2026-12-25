#pragma once

// The UE side of PUCCH formats 0, 1 and 2 for the tests, written from TS 38.211 V17.11.0 6.3.2 and
// 6.4.1.3 and TS 38.213 V17.14.0 9.2. pucch_vectors_test.cpp compares it with the independent model
// of tests/vectors/uplink/pucch.vec.

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <span>
#include <stdexcept>
#include <vector>

#include "common/types.h"
#include "phy/api/messages.h"
#include "phy/common/resource_grid.h"
#include "phy/polar/encoder_uci.h"
#include "phy/polar/short_block.h"
#include "phy/sequences/gold.h"
#include "phy/sequences/low_papr.h"
#include "phy/sequences/pucch_hopping.h"
#include "phy/sequences/reference_signals.h"

namespace gstack::phy::test {

// Bits of a PUCCH, one per element.
struct Uci {
  std::vector<uint8_t> harq;
  bool positive_sr = false;       // formats 0 and 1
  std::vector<uint8_t> sr, csi1;  // format 2

  size_t size() const { return harq.size() + sr.size() + csi1.size(); }
  std::vector<uint8_t> joined() const {
    std::vector<uint8_t> bits = harq;
    bits.insert(bits.end(), sr.begin(), sr.end());
    bits.insert(bits.end(), csi1.begin(), csi1.end());
    return bits;
  }
};

// Resource elements of one OFDM symbol, of unit amplitude.
struct SymbolElements {
  size_t symbol, first_crb;
  std::vector<cf32> values;
};

inline cf32 qpsk(uint8_t first, uint8_t second) {
  constexpr float kAxis = std::numbers::sqrt2_v<float> / 2;
  return {first != 0 ? -kAxis : kAxis, second != 0 ? -kAxis : kAxis};
}

// m_CS, TS 38.213 V17.14.0 9.2.4 and Tables 9.2.3-3, 9.2.3-4, 9.2.5-1, 9.2.5-2.
inline uint32_t format0_shift(const Uci& uci) {
  if (uci.harq.empty()) {
    if (!uci.positive_sr) {
      throw std::invalid_argument("a negative SR alone is not sent");
    }
    return 0;
  }
  if (uci.harq.size() == 1) {
    return (uci.harq[0] != 0 ? 6U : 0U) + (uci.positive_sr ? 3U : 0U);
  }
  const uint32_t shift =
      uci.harq[0] == 0 ? (uci.harq[1] == 0 ? 0U : 3U) : (uci.harq[1] == 0 ? 9U : 6U);
  return shift + (uci.positive_sr ? 1U : 0U);
}

inline size_t first_crb_of(const PucchPdu& pdu, size_t l) {
  // TS 38.211 V17.11.0 6.3.2.1: the first hop has floor(n / 2) symbols.
  const bool second = pdu.freq_hopping && pdu.n_symbols > 1 && l >= pdu.n_symbols / 2U;
  return size_t{pdu.bwp_start_crb} + (second ? pdu.second_hop_prb : pdu.start_prb);
}

// w_i(m), TS 38.211 V17.11.0 Table 6.3.2.4.1-2: the phases in units of 2 pi / length.
inline cf32 spreading(size_t length, size_t i, size_t m) {
  constexpr std::array<std::array<size_t, 4>, 4> kFour = {
      {{0, 0, 0, 0}, {0, 2, 0, 2}, {0, 0, 2, 2}, {0, 2, 2, 0}}};
  const size_t phi = length == 4 ? kFour.at(i).at(m) : i * m % length;
  return std::polar(1.0F, static_cast<float>(2 * std::numbers::pi * static_cast<double>(phi) /
                                             static_cast<double>(length)));
}

inline std::vector<SymbolElements> transmit(const PucchPdu& pdu, uint32_t slot, const Uci& uci) {
  std::vector<SymbolElements> symbols;
  const bool hopping = pdu.freq_hopping && pdu.n_symbols > 1;
  const auto sequence = [&](size_t l, uint32_t m_cs) {
    const uint32_t hop = hopping && l >= pdu.n_symbols / 2U ? 1 : 0;
    const uint32_t group =
        pucch_group(pdu.group_hopping == kGroupHoppingEnable, pdu.hopping_id, slot, hop);
    const uint32_t shift = (pdu.initial_cyclic_shift + m_cs +
                            pucch_shift_hopping(pdu.hopping_id, slot).at(pdu.start_symbol + l)) %
                           12;
    std::array<cf32, 12> values{};
    low_papr_rb(group, shift, values);
    return std::vector<cf32>(values.begin(), values.end());
  };

  if (pdu.format == 0) {
    for (size_t l = 0; l < pdu.n_symbols; ++l) {
      symbols.push_back(
          {pdu.start_symbol + l, first_crb_of(pdu, l), sequence(l, format0_shift(uci))});
    }
    return symbols;
  }

  if (pdu.format == 1) {
    // BPSK, TS 38.211 V17.11.0 5.1.2, or QPSK; an SR alone is b(0) = 0.
    const uint8_t first = uci.harq.empty() ? uint8_t{0} : uci.harq[0];
    const cf32 d = qpsk(first, uci.harq.size() == 2 ? uci.harq[1] : first);
    std::array<std::vector<size_t>, 4> sets;  // symbols of the DM-RS and of the data by hop
    const auto set_of = [&](size_t l) {
      return (hopping && l >= pdu.n_symbols / 2U ? 2U : 0U) + l % 2;
    };
    for (size_t l = 0; l < pdu.n_symbols; ++l) {
      sets.at(set_of(l)).push_back(l);
    }
    std::array<size_t, 4> used{};
    for (size_t l = 0; l < pdu.n_symbols; ++l) {
      const size_t set = set_of(l);
      const cf32 w = spreading(sets.at(set).size(), pdu.occ_index, used.at(set)++);
      std::vector<cf32> values = sequence(l, 0);
      for (cf32& value : values) {
        value = cmul(value, l % 2 == 1 ? cmul(w, d) : w);
      }
      symbols.push_back({pdu.start_symbol + l, first_crb_of(pdu, l), std::move(values)});
    }
    return symbols;
  }

  const std::vector<uint8_t> bits = uci.joined();
  const size_t n_coded = size_t{16} * pdu.n_symbols * pdu.n_rb;
  std::vector<uint8_t> coded(n_coded / 8);
  if (bits.size() <= kMaxShortBlockBits) {
    uint32_t c = 0;
    for (const uint8_t bit : bits) {
      c = c << 1 | bit;
    }
    short_block_encode(c, bits.size(), n_coded, coded.data());
  } else {
    std::vector<uint8_t> packed((bits.size() + 7) / 8);
    for (size_t i = 0; i < bits.size(); ++i) {
      packed[i / 8] = static_cast<uint8_t>(packed[i / 8] | bits[i] << (7 - i % 8));
    }
    if (!uci_polar_encode(packed.data(), bits.size(), n_coded, coded.data())) {
      throw std::invalid_argument("no code for this size");
    }
  }
  gold_scramble((uint32_t{pdu.rnti} << 15) + pdu.data_scrambling_id, 0, n_coded, coded.data());
  const auto coded_bit = [&](size_t i) {
    return static_cast<uint8_t>(coded[i / 8] >> (7 - i % 8) & 1);
  };
  size_t next = 0;
  std::vector<cf32> dmrs(4 * size_t{pdu.n_rb});
  for (size_t l = 0; l < pdu.n_symbols; ++l) {
    const size_t first_crb = first_crb_of(pdu, l);
    gold_qpsk(
        dmrs_c_init(slot, static_cast<uint32_t>(pdu.start_symbol + l), pdu.dmrs_scrambling_id),
        static_cast<uint32_t>(4 * first_crb), 1, dmrs);
    std::vector<cf32> values(12 * size_t{pdu.n_rb});
    for (size_t k = 0; k < values.size(); ++k) {
      if (k % 3 == 1) {
        values[k] = dmrs[k / 3];
      } else {
        values[k] = qpsk(coded_bit(next), coded_bit(next + 1));
        next += 2;
      }
    }
    symbols.push_back({pdu.start_symbol + l, first_crb, std::move(values)});
  }
  return symbols;
}

// The bits of a UciEntry as they were sent: HARQ-ACK, SR, CSI.
inline std::vector<uint8_t> payload_bits(const UciEntry& entry, const UciPart& part) {
  std::vector<uint8_t> bits;
  for (size_t i = part.bit_offset; i < size_t{part.bit_offset} + part.n_bits; ++i) {
    bits.push_back(static_cast<uint8_t>(entry.payload.at(i / 8) >> (7 - i % 8) & 1));
  }
  return bits;
}

}  // namespace gstack::phy::test
