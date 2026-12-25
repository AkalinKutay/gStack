#include "phy/uplink/pusch_grant.h"

#include <algorithm>
#include <bit>
#include <optional>
#include <span>

#include "phy/common/limits.h"
#include "phy/common/tb_size.h"
#include "phy/modulation/constellation.h"

namespace gstack::phy {
namespace {

constexpr uint16_t kMaxDataScramblingId = 1023;  // TS 38.211 V17.11.0 6.3.1.1

constexpr uint16_t symbols(auto... l) noexcept {
  return static_cast<uint16_t>(((uint32_t{1} << l) | ... | 0U));
}

// The DM-RS symbols behind l_0 for dmrs-AdditionalPosition pos0 to pos3.
struct Additional {
  uint8_t longest;  // l_d up to which the row holds
  std::array<uint16_t, 4> position;
};
// TS 38.211 V17.11.0 Table 6.4.1.1.3-3: from symbol 0 of the slot for mapping type A, from the
// first symbol of the PUSCH for type B.
constexpr std::array<Additional, 5> kAdditionalTypeA = {{
    {7, {0, 0, 0, 0}},
    {9, {0, symbols(7), symbols(7), symbols(7)}},
    {11, {0, symbols(9), symbols(6, 9), symbols(6, 9)}},
    {12, {0, symbols(9), symbols(6, 9), symbols(5, 8, 11)}},
    {14, {0, symbols(11), symbols(7, 11), symbols(5, 8, 11)}},
}};
constexpr std::array<Additional, 5> kAdditionalTypeB = {{
    {4, {0, 0, 0, 0}},
    {7, {0, symbols(4), symbols(4), symbols(4)}},
    {9, {0, symbols(6), symbols(3, 6), symbols(3, 6)}},
    {11, {0, symbols(8), symbols(4, 8), symbols(3, 6, 9)}},
    {14, {0, symbols(10), symbols(5, 10), symbols(3, 6, 9)}},
}};

// The mask of a PUSCH in the symbols start, ..., start + length - 1 without frequency hopping.
bool is_dmrs_mask(uint32_t mask, uint32_t start, uint32_t length, uint32_t type_a) noexcept {
  const auto known = [&](const std::array<Additional, 5>& table, uint32_t first, uint32_t from,
                         uint32_t n_positions) noexcept {
    const Additional& row = *std::find_if(table.begin(), table.end(),
                                          [&](const Additional& r) { return length <= r.longest; });
    return std::any_of(row.position.begin(), row.position.begin() + n_positions,
                       [&](uint16_t p) { return mask == (symbols(first) | uint32_t{p} << from); });
  };
  // TS 38.214 V17.16.0 Table 6.1.2.1-1; pos3 needs dmrs-TypeA-Position pos2 (6.4.1.1.3).
  return (start == 0 && length >= 4 && known(kAdditionalTypeA, type_a, 0, type_a == 2 ? 4 : 3)) ||
         known(kAdditionalTypeB, start, start, 4);
}

// The same with frequency hopping, TS 38.211 V17.11.0 Table 6.4.1.1.3-6.
bool is_hopping_dmrs_mask(uint32_t mask, uint32_t start, uint32_t length,
                          uint32_t type_a) noexcept {
  const uint32_t second = start + length / 2;
  const auto hops = [&](uint32_t first, uint32_t more_first, uint32_t more_second) noexcept {
    const uint32_t base = symbols(first, second);
    return mask == base || mask == (base | more_first | more_second);
  };
  // pos1 adds a symbol to every hop that is long enough.
  const uint32_t in_second = length - length / 2 >= 5 ? symbols(second + 4) : 0U;
  const bool as_type_a = start == 0 && length / 2 >= 4 &&
                         hops(type_a, length / 2 == 7 && type_a == 2 ? symbols(6) : 0U, in_second);
  return as_type_a || hops(start, length / 2 >= 5 ? symbols(start + 4) : 0U, in_second);
}

// What does not depend on the place of the PUSCH.
bool is_known(const PuschCell& cell, const PuschPdu& pdu) noexcept {
  return is_qam_order(pdu.qam_order) && pdu.rv < 4 && pdu.harq_id < cell.ul_harq_processes &&
         pdu.data_scrambling_id <= kMaxDataScramblingId && pdu.dmrs_type == kDmrsType1 &&
         pdu.n_scid <= 1 && pdu.n_cdm_groups_no_data >= 1 && pdu.n_cdm_groups_no_data <= 2 &&
         // Single-symbol DM-RS of type 1 has the ports 0 to 3. Those of the second CDM group use
         // the elements that carry data if only one group is without them.
         std::has_single_bit(pdu.dmrs_ports) &&
         pdu.dmrs_ports < 1U << (2 * pdu.n_cdm_groups_no_data);
}

// The resource blocks as stretches of the grid; false if one is not in the BWP.
bool add_blocks(const PuschCell& cell, const PuschPdu& pdu, UplinkSignal& signal) noexcept {
  const uint32_t bwp_begin = uint32_t{pdu.bwp_start_crb} - cell.offset_to_carrier;
  if (pdu.bwp_start_crb < cell.offset_to_carrier || bwp_begin + pdu.bwp_size > cell.carrier_n_rb) {
    return false;
  }
  signal.blocks.clear();
  if (pdu.freq.type == kFreqAllocRange) {
    if (pdu.freq.n_vrb == 0 || uint32_t{pdu.freq.start_vrb} + pdu.freq.n_vrb > pdu.bwp_size) {
      return false;
    }
    signal.blocks.push_back(
        {static_cast<uint16_t>(bwp_begin + pdu.freq.start_vrb), pdu.freq.n_vrb});
    return true;
  }
  if (pdu.freq.type != kFreqAllocBitmap || pdu.freq_hopping) {
    return false;
  }
  const std::array<uint8_t, 14>& bitmap = pdu.freq.vrb_bitmap;
  bool in_block = false;
  for (uint32_t vrb = 0; vrb < 8 * bitmap.size(); ++vrb) {
    const bool used = (bitmap[vrb / 8] >> (7 - vrb % 8) & 1) != 0;
    if (used && vrb >= pdu.bwp_size) {
      return false;
    }
    if (used && !in_block) {
      signal.blocks.push_back({static_cast<uint16_t>(bwp_begin + vrb), 0});
    }
    if (used) {
      ++signal.blocks[signal.blocks.size() - 1].n_rb;
    }
    in_block = used;
  }
  return !signal.blocks.empty();
}

bool add_hops(const PuschCell& cell, const PuschPdu& pdu, UplinkSignal& signal) noexcept {
  const uint32_t start = pdu.start_symbol;
  const uint32_t length = pdu.n_symbols;
  if (length == 0 || start + length > kSymbolsPerSlot) {
    return false;
  }
  signal.hops.clear();
  if (!pdu.freq_hopping) {
    signal.hops.push_back({pdu.start_symbol, pdu.n_symbols, pdu.dmrs_symbol_mask, 0});
    return is_dmrs_mask(pdu.dmrs_symbol_mask, start, length, cell.dmrs_type_a_position);
  }
  if (length < 2 || uint32_t{pdu.second_hop_prb} + pdu.freq.n_vrb > pdu.bwp_size ||
      !is_hopping_dmrs_mask(pdu.dmrs_symbol_mask, start, length, cell.dmrs_type_a_position)) {
    return false;
  }
  // TS 38.214 V17.16.0 6.3.1.
  const auto first = static_cast<uint8_t>(length / 2);
  signal.hops.push_back({pdu.start_symbol, first, pdu.dmrs_symbol_mask, 0});
  signal.hops.push_back({static_cast<uint8_t>(start + first), static_cast<uint8_t>(length - first),
                         pdu.dmrs_symbol_mask,
                         static_cast<int16_t>(int32_t{pdu.second_hop_prb} - pdu.freq.start_vrb)});
  return true;
}

}  // namespace

bool make_pusch_grant(const PuschCell& cell, uint8_t slot, const PuschPdu& pdu,
                      PuschGrant& out) noexcept {
  UplinkSignal& signal = out.signal;
  if (!is_known(cell, pdu) || !add_blocks(cell, pdu, signal) || !add_hops(cell, pdu, signal)) {
    return false;
  }
  signal.dmrs_port = static_cast<uint8_t>(std::countr_zero(pdu.dmrs_ports));
  signal.n_cdm_groups_no_data = pdu.n_cdm_groups_no_data;
  signal.slot = slot;
  signal.n_scid = pdu.n_scid;
  signal.dmrs_scrambling_id = pdu.dmrs_scrambling_id;
  signal.grid_start_crb = cell.offset_to_carrier;
  out.first_symbol = pdu.start_symbol;
  out.n_symbols = pdu.n_symbols;
  out.qam_order = pdu.qam_order;

  uint32_t n_rb = 0;
  for (const RbBlock& block : signal.blocks) {
    n_rb += block.n_rb;
  }
  const uint32_t re_beside_dmrs = pdu.n_cdm_groups_no_data == 1 ? 6 : 0;  // of a resource block
  std::array<uint16_t, kSymbolsPerSlot> n_open{};                         // to UCI
  uint32_t re_per_rb = 0;
  for (uint32_t i = 0; i < pdu.n_symbols; ++i) {
    const bool dmrs = (uint32_t{pdu.dmrs_symbol_mask} >> (pdu.start_symbol + i) & 1U) != 0;
    const uint32_t in_rb = dmrs ? re_beside_dmrs : kSubcarriersPerRb;
    re_per_rb += in_rb;
    out.n_re[i] = static_cast<uint16_t>(in_rb * n_rb);
    n_open[i] = dmrs ? uint16_t{0} : out.n_re[i];
  }
  out.n_re_total = re_per_rb * n_rb;

  if (pdu.new_data) {
    const uint32_t rate = pdu.code_rate_x10240;
    if (rate == 0 || rate > 10240 || out.n_re_total == 0) {
      return false;
    }
    // TS 38.214 V17.16.0 6.1.4.2 without xOverhead.
    const uint32_t bits = expected_tb_bits(std::min<uint32_t>(kMaxTbsRePerPrb, re_per_rb) * n_rb,
                                           rate, pdu.qam_order);
    if (bits != uint64_t{8} * pdu.tb_size_bytes ||
        pdu.ldpc_base_graph != select_base_graph(bits, rate)) {
      return false;
    }
  }
  const std::optional<LdpcSegmentation> segmentation =
      segment(pdu.ldpc_base_graph, pdu.tb_size_bytes, pdu.tbs_lbrm_bytes);
  // The decoders write whole bytes (phy.md 4.1). Every size of TS 38.214 V17.16.0 5.1.3.2 has them.
  if (!segmentation || segmentation->out_bits % 8 != 0) {
    return false;
  }
  out.segmentation = *segmentation;
  out.rate_matching = rate_matching(*segmentation, pdu.rv, pdu.qam_order);

  const uint32_t code_block_bits =
      segmentation->n_blocks * (uint32_t{segmentation->info_bits} + segmentation->filler_bits);
  const uint8_t first_hop = signal.hops[0].n_symbols;
  if (!detail::make_pusch_uci_layout(pdu.uci,
                                     {.n_open = std::span(n_open).first(pdu.n_symbols),
                                      .first_hop_symbols = first_hop,
                                      .code_block_bits = code_block_bits,
                                      .qam_order = pdu.qam_order},
                                     out.uci)) {
    return false;
  }
  // Every code block needs a bit.
  const uint32_t n_ul_sch = out.n_re_total - out.uci.n_taken;
  if (n_ul_sch < segmentation->n_blocks) {
    return false;
  }
  out.g_bits = n_ul_sch * pdu.qam_order;
  out.rows = transmitted_rows(out.rate_matching, out.coded_bits(segmentation->n_blocks - 1U));
  return true;
}

}  // namespace gstack::phy
