#pragma once

// The UE side of PUSCH for the tests, one resource element at a time and straight from the text of
// TS 38.212 V17.13.0 6.2, 6.3.2 and TS 38.211 V17.11.0 6.3.1, 6.4.1.1. It shares the channel codes,
// the Gold sequence and the constellations with the receiver, which are tested against vectors of
// their own, but nothing of src/phy/uplink. pusch_vectors_test.cpp compares it with the independent
// model of tests/vectors/uplink.

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <random>
#include <set>
#include <span>
#include <stdexcept>
#include <vector>

#include "common/types.h"
#include "phy/api/messages.h"
#include "phy/common/resource_grid.h"
#include "phy/crc/crc.h"
#include "phy/ldpc/encoder.h"
#include "phy/ldpc/rate_match.h"
#include "phy/ldpc/segmentation.h"
#include "phy/modulation/mapper.h"
#include "phy/polar/encoder_uci.h"
#include "phy/polar/short_block.h"
#include "phy/sequences/gold.h"
#include "phy/sequences/reference_signals.h"
#include "phy/uplink/pusch_grant.h"
#include "tests/phy/ldpc_encoder/ldpc_test_util.h"

namespace gstack::phy::test {

struct UciBits {
  Bits harq, csi1, csi2;
};

inline UciBits random_uci(std::mt19937_64& random, const PuschUci& uci) {
  return {.harq = random_bits(random, uci.harq_bits),
          .csi1 = random_bits(random, uci.csi1_bits),
          .csi2 = random_bits(random, uci.csi2_bits)};
}
inline std::vector<uint8_t> random_tb(std::mt19937_64& random, const PuschPdu& pdu) {
  std::vector<uint8_t> tb(pdu.tb_size_bytes);
  std::generate(tb.begin(), tb.end(), [&] { return static_cast<uint8_t>(random()); });
  return tb;
}
inline uint8_t bit_at(std::span<const uint8_t> packed, size_t i) {
  return static_cast<uint8_t>(packed[i / 8] >> (7 - i % 8) & 1);
}

enum class Owner : uint8_t { none, dmrs, ul_sch, harq, csi1, csi2 };  // as in the vectors

struct SentElement {
  uint8_t l;    // OFDM symbol of the slot
  uint16_t k;   // subcarrier of the grid
  Owner owner;  // of the bits that are sent
};

struct SentPusch {
  ResourceGrid grid;
  std::vector<SentElement> elements;  // all but the DM-RS, in the order of the mapping
  // Of every element, Q_m each: 0, 1, kPlaceholderX or kPlaceholderY.
  std::vector<uint8_t> coded;
  // Of the UL-SCH, with the bits that HARQ-ACK overwrites.
  std::vector<uint8_t> ul_sch;
};

namespace detail {

inline double beta_harq(uint8_t index) {  // TS 38.213 V17.14.0 Table 9.3-1
  constexpr std::array<double, 21> kBeta = {1,  2,   2.5,    3.125,  4,   5,   6.25,
                                            8,  10,  12.625, 15.875, 20,  31,  50,
                                            80, 126, 0.6,    0.4,    0.2, 0.1, 0.05};
  return kBeta.at(index);
}
inline double beta_csi(uint8_t index) {  // Table 9.3-2
  constexpr std::array<double, 19> kBeta = {1.125, 1.25,  1.375,  1.625,  1.75, 2, 2.25,
                                            2.5,   2.875, 3.125,  3.5,    4,    5, 6.25,
                                            8,     10,    12.625, 15.875, 20};
  return kBeta.at(index);
}
// The products are far from whole numbers unless they are one.
inline size_t ceil_of(double x) { return static_cast<size_t>(std::ceil(x - 1e-9)); }

inline Bits encode_uci(const Bits& bits, size_t e, size_t qm) {
  Bits coded(e);
  if (bits.size() <= 2) {
    std::array<uint8_t, 24> d{};
    uint32_t c = 0;
    for (const uint8_t bit : bits) {
      c = c << 1 | bit;
    }
    const size_t n = encode_one_or_two_bits(c, bits.size(), qm, d.data());
    for (size_t i = 0; i < e; ++i) {
      coded[i] = d.at(i % n);
    }
    return coded;
  }
  std::vector<uint8_t> packed(e / 8 + 1);
  if (bits.size() <= kMaxShortBlockBits) {
    uint32_t c = 0;
    for (const uint8_t bit : bits) {
      c = c << 1 | bit;
    }
    short_block_encode(c, bits.size(), e, packed.data());
  } else {
    std::vector<uint8_t> a(bits.size() / 8 + 1);
    for (size_t i = 0; i < bits.size(); ++i) {
      a[i / 8] = static_cast<uint8_t>(a[i / 8] | bits[i] << (7 - i % 8));
    }
    if (!uci_polar_encode(a.data(), bits.size(), e, packed.data())) {
      throw std::invalid_argument("no polar code for this UCI");
    }
  }
  for (size_t i = 0; i < e; ++i) {
    coded[i] = bit_at(packed, i);
  }
  return coded;
}

inline Bits encode_tb(const PuschPdu& pdu, std::span<const uint8_t> tb, uint32_t g_bits) {
  const std::optional<LdpcSegmentation> s =
      segment(pdu.ldpc_base_graph, pdu.tb_size_bytes, pdu.tbs_lbrm_bytes);
  if (!s) {
    throw std::invalid_argument("no code for this TB");
  }
  const LdpcRateMatching rm = rate_matching(*s, pdu.rv, pdu.qam_order);
  const uint32_t tb_crc = crc(tb_crc_type(s->tb_bits), tb.data(), s->tb_bits);
  std::vector<uint8_t> g(g_bits / 8 + 1);
  size_t at = 0;
  for (uint32_t r = 0; r < s->n_blocks; ++r) {
    LdpcInfoBits c{};
    LdpcCodedBits d{};
    const uint32_t e = rate_matched_bits(g_bits, pdu.qam_order, s->n_blocks, r);
    code_block(*s, tb.data(), tb_crc, r, c);
    encode(s->base_graph, s->lifting_size, transmitted_rows(rm, e), c, d);
    rate_match(rm, d, e, g.data(), at);
    at += e;
  }
  Bits bits(g_bits);
  for (size_t i = 0; i < g_bits; ++i) {
    bits[i] = bit_at(g, i);
  }
  return bits;
}

// Steps 1 to 5 of TS 38.212 V17.13.0 6.2.7 with the sets of the text, for elements instead of bits.
// Subcarriers count within the PUSCH.
struct Multiplexer {
  using Sets = std::vector<std::vector<size_t>>;  // by OFDM symbol, ascending
  struct Element {
    size_t l, k;
  };

  Sets ul_sch, uci, reserved;             // Phi-bar
  std::vector<size_t> hop_begin;          // first symbol of every hop
  std::vector<Element> harq, csi1, csi2;  // in the order of the coded bits
  std::vector<bool> has_dmrs;

  size_t after_dmrs(size_t hop) const {
    size_t l = hop_begin.at(hop);
    while (!has_dmrs.at(l)) {
      ++l;
    }
    while (l < has_dmrs.size() && has_dmrs.at(l)) {
      ++l;
    }
    return l;
  }
  size_t without_dmrs(size_t hop) const {
    size_t l = hop_begin.at(hop);
    while (l < has_dmrs.size() && has_dmrs.at(l)) {
      ++l;
    }
    return l;
  }
  static std::vector<size_t> minus(const std::vector<size_t>& a, const std::vector<size_t>& b) {
    std::vector<size_t> rest;
    const std::set<size_t> gone(b.begin(), b.end());
    std::copy_if(a.begin(), a.end(), std::back_inserter(rest),
                 [&](size_t k) { return !gone.contains(k); });
    return rest;
  }

  // candidates(l): the set that step chooses from; take(l, chosen): what it does with them.
  template <class Start, class Candidates, class Take>
  void step(size_t count, const Start& start, const Candidates& candidates, const Take& take) {
    for (size_t hop = 0; hop < hop_begin.size(); ++hop) {
      size_t left = hop_begin.size() == 1 ? count : hop == 0 ? count / 2 : count - count / 2;
      for (size_t l = start(hop); left > 0; ++l) {
        const std::vector<size_t> open = candidates(l);  // at() throws behind the last symbol
        if (open.empty()) {
          continue;
        }
        const size_t d = left >= open.size() ? 1 : open.size() / left;
        const size_t n = std::min(left, open.size());
        std::vector<size_t> chosen;
        for (size_t j = 0; j < n; ++j) {
          chosen.push_back(open.at(j * d));
        }
        take(l, chosen);
        left -= n;
      }
    }
  }
  auto assign(std::vector<Element>& to) {
    return [this, &to](size_t l, const std::vector<size_t>& chosen) {
      for (const size_t k : chosen) {
        to.push_back({l, k});
      }
      uci.at(l) = minus(uci.at(l), chosen);
      ul_sch.at(l) = minus(ul_sch.at(l), chosen);
    };
  }

  void run(size_t harq_bits, size_t n_reserved, size_t n_harq, size_t n_csi1, size_t n_csi2) {
    const auto by_dmrs = [this](size_t hop) { return after_dmrs(hop); };
    const auto by_csi = [this](size_t hop) { return without_dmrs(hop); };
    const auto open = [this](size_t l) { return uci.at(l); };
    reserved.assign(uci.size(), {});
    if (harq_bits <= 2) {
      step(n_reserved, by_dmrs, open, [this](size_t l, const std::vector<size_t>& chosen) {
        reserved.at(l).insert(reserved.at(l).end(), chosen.begin(), chosen.end());
      });
    } else {
      step(n_harq, by_dmrs, open, assign(harq));
    }
    step(
        n_csi1, by_csi, [this](size_t l) { return minus(uci.at(l), reserved.at(l)); },
        assign(csi1));
    step(n_csi2, by_csi, open, assign(csi2));
    if (harq_bits == 1 || harq_bits == 2) {
      step(
          n_harq, by_dmrs, [this](size_t l) { return reserved.at(l); },
          [this](size_t l, const std::vector<size_t>& chosen) {
            for (const size_t k : chosen) {
              harq.push_back({l, k});
            }
          });
    }
  }
};

inline std::vector<size_t> resource_blocks(const PuschPdu& pdu) {  // of the BWP
  std::vector<size_t> rbs;
  if (pdu.freq.type == kFreqAllocRange) {
    for (size_t i = 0; i < pdu.freq.n_vrb; ++i) {
      rbs.push_back(size_t{pdu.freq.start_vrb} + i);
    }
  } else {
    for (size_t i = 0; i < 8 * pdu.freq.vrb_bitmap.size(); ++i) {
      if (bit_at(pdu.freq.vrb_bitmap, i) != 0) {
        rbs.push_back(i);
      }
    }
  }
  return rbs;
}

}  // namespace detail

// Unit mean power of a data element.
inline SentPusch transmit(const PuschCell& cell, uint8_t slot, const PuschPdu& pdu,
                          std::span<const uint8_t> tb, const UciBits& uci) {
  const std::vector<size_t> rbs = detail::resource_blocks(pdu);
  const size_t qm = pdu.qam_order;
  const size_t n_symbols = pdu.n_symbols;
  const size_t first_hop = pdu.freq_hopping ? n_symbols / 2 : n_symbols;
  const auto port = static_cast<uint32_t>(std::countr_zero(pdu.dmrs_ports));
  const auto has_dmrs = [&](size_t l) {
    return (pdu.dmrs_symbol_mask >> (pdu.start_symbol + l) & 1) != 0;
  };

  detail::Multiplexer m;
  m.hop_begin = pdu.freq_hopping ? std::vector<size_t>{0, first_hop} : std::vector<size_t>{0};
  double open_to_uci = 0;
  double open_after_dmrs = 0;
  for (size_t l = 0; l < n_symbols; ++l) {
    std::vector<size_t> data;
    for (size_t k = 0; k < 12 * rbs.size(); ++k) {
      // TS 38.214 V17.16.0 6.2.2: one CDM group without data leaves the odd subcarriers.
      if (!has_dmrs(l) || (pdu.n_cdm_groups_no_data == 1 && k % 2 == 1)) {
        data.push_back(k);
      }
    }
    m.has_dmrs.push_back(has_dmrs(l));
    m.uci.push_back(has_dmrs(l) ? std::vector<size_t>{} : data);
    m.ul_sch.push_back(std::move(data));
  }
  for (size_t l = 0; l < n_symbols; ++l) {
    open_to_uci += static_cast<double>(m.uci[l].size());
    open_after_dmrs += l >= m.after_dmrs(0) ? static_cast<double>(m.uci[l].size()) : 0;
  }

  // TS 38.212 V17.13.0 6.3.2.4.1.1 to 6.3.2.4.1.3.
  const std::optional<LdpcSegmentation> s =
      segment(pdu.ldpc_base_graph, pdu.tb_size_bytes, pdu.tbs_lbrm_bytes);
  if (!s) {
    throw std::invalid_argument("no code for this TB");
  }
  const double code_blocks =
      s->n_blocks * double{(s->base_graph == 1 ? 22.0 : 10.0) * s->lifting_size};
  const auto wanted = [&](size_t bits, double beta) {
    const size_t crc_length = bits <= 11 ? 0 : bits <= 19 ? 6 : 11;
    return detail::ceil_of(static_cast<double>(bits + crc_length) * beta * open_to_uci /
                           code_blocks);
  };
  constexpr std::array<double, 4> kAlpha = {0.5, 0.65, 0.8, 1};
  const double alpha = kAlpha.at(pdu.uci.alpha_scaling);
  const auto for_harq = [&](size_t bits) {
    return std::min(wanted(bits, detail::beta_harq(pdu.uci.beta_offset_harq)),
                    detail::ceil_of(alpha * open_after_dmrs));
  };
  const size_t n_harq = uci.harq.empty() ? 0 : for_harq(uci.harq.size());
  const size_t n_reserved =
      uci.harq.size() <= 2 && !(uci.harq.empty() && uci.csi1.empty()) ? for_harq(2) : 0;
  const size_t limit = detail::ceil_of(alpha * open_to_uci);
  const size_t n_csi1 =
      uci.csi1.empty()
          ? 0
          : std::min(wanted(uci.csi1.size(), detail::beta_csi(pdu.uci.beta_offset_csi1)),
                     limit - (uci.harq.size() <= 2 ? n_reserved : n_harq));
  const size_t n_csi2 =
      uci.csi2.empty()
          ? 0
          : std::min(wanted(uci.csi2.size(), detail::beta_csi(pdu.uci.beta_offset_csi2)),
                     limit - (uci.harq.size() <= 2 ? 0 : n_harq) - n_csi1);
  const detail::Multiplexer::Sets all = m.ul_sch;
  m.run(uci.harq.size(), n_reserved, n_harq, n_csi1, n_csi2);

  SentPusch sent{
      .grid = ResourceGrid(1, cell.carrier_n_rb), .elements = {}, .coded = {}, .ul_sch = {}};
  size_t n_ul_sch = 0;
  for (const std::vector<size_t>& symbol : m.ul_sch) {
    n_ul_sch += symbol.size();
  }
  sent.ul_sch = detail::encode_tb(pdu, tb, static_cast<uint32_t>(n_ul_sch * qm));

  // Step 6: g-bar, then all of it in the order of the elements.
  struct Value {
    Owner owner = Owner::none;
    const uint8_t* bits = nullptr;
  };
  std::vector<std::vector<Value>> g(n_symbols, std::vector<Value>(12 * rbs.size()));
  size_t next = 0;
  for (size_t l = 0; l < n_symbols; ++l) {
    for (const size_t k : m.ul_sch[l]) {
      g[l][k] = {Owner::ul_sch, &sent.ul_sch[next]};
      next += qm;
    }
  }
  const Bits coded_harq = uci.harq.empty() ? Bits{} : detail::encode_uci(uci.harq, n_harq * qm, qm);
  const Bits coded_csi1 = uci.csi1.empty() ? Bits{} : detail::encode_uci(uci.csi1, n_csi1 * qm, qm);
  const Bits coded_csi2 = uci.csi2.empty() ? Bits{} : detail::encode_uci(uci.csi2, n_csi2 * qm, qm);
  const auto put = [&](Owner owner, const std::vector<detail::Multiplexer::Element>& elements,
                       const Bits& coded) {
    for (size_t i = 0; i < elements.size(); ++i) {
      g.at(elements[i].l).at(elements[i].k) = {owner, &coded.at(i * qm)};
    }
  };
  put(Owner::csi1, m.csi1, coded_csi1);
  put(Owner::csi2, m.csi2, coded_csi2);
  put(Owner::harq, m.harq, coded_harq);
  for (size_t l = 0; l < n_symbols; ++l) {
    const size_t shift = l < first_hop ? 0 : pdu.second_hop_prb - rbs.front();
    for (const size_t k : all[l]) {
      const size_t rb = rbs[k / 12] + shift + pdu.bwp_start_crb - cell.offset_to_carrier;
      sent.elements.push_back({static_cast<uint8_t>(pdu.start_symbol + l),
                               static_cast<uint16_t>(12 * rb + k % 12), g[l][k].owner});
      sent.coded.insert(sent.coded.end(), g[l][k].bits, g[l][k].bits + qm);
    }
  }

  // Scrambling with the placeholders, TS 38.211 V17.11.0 6.3.1.1, and modulation.
  std::vector<uint8_t> sequence(sent.coded.size() / 8 + 1);
  gold_bits((uint32_t{pdu.rnti} << 15) + pdu.data_scrambling_id, 0, sent.coded.size(),
            sequence.data());
  std::vector<uint8_t> scrambled(sent.coded.size() / 8 + 1);
  uint8_t before = 0;
  for (size_t i = 0; i < sent.coded.size(); ++i) {
    const uint8_t b = sent.coded[i];
    if (b == kPlaceholderX) {
      before = 1;
    } else if (b != kPlaceholderY) {
      before = static_cast<uint8_t>(b ^ bit_at(sequence, i));
    }
    scrambled[i / 8] = static_cast<uint8_t>(scrambled[i / 8] | before << (7 - i % 8));
  }
  std::vector<cf32> symbols(sent.elements.size());
  map(pdu.qam_order, scrambled.data(), 0, 1, symbols);

  sent.grid.clear();
  for (size_t i = 0; i < symbols.size(); ++i) {
    sent.grid.symbol(0, sent.elements[i].l)[sent.elements[i].k] = symbols[i];
  }
  const auto amplitude =
      static_cast<float>(pdu.n_cdm_groups_no_data == 2 ? std::pow(10.0, 3 / 20.0) : 1.0);
  for (size_t l = 0; l < n_symbols; ++l) {
    if (!has_dmrs(l)) {
      continue;
    }
    const size_t symbol = pdu.start_symbol + l;
    const size_t shift = l < first_hop ? 0 : pdu.second_hop_prb - rbs.front();
    for (const size_t rb : rbs) {
      const size_t crb = rb + shift + pdu.bwp_start_crb;
      std::array<cf32, 6> r{};
      gold_qpsk(
          dmrs_c_init(slot, static_cast<uint32_t>(symbol), pdu.dmrs_scrambling_id, pdu.n_scid),
          static_cast<uint32_t>(6 * crb), amplitude, r);
      for (size_t i = 0; i < 6; ++i) {
        // Table 6.4.1.1.3-1: k = 4n + 2k' + Delta, w_f(k') = -1 for k' = 1 and an odd port.
        const size_t k = 12 * (crb - cell.offset_to_carrier) + 2 * i + port / 2;
        sent.grid.symbol(0, symbol)[k] = port % 2 == 1 && i % 2 == 1 ? -r[i] : r[i];
      }
    }
  }
  return sent;
}

}  // namespace gstack::phy::test
