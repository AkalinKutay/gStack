#include "tests/ran/grid/re_auditor.h"

#include <algorithm>
#include <set>

namespace gstack::ran::test {
namespace {

constexpr uint32_t kBandRbs = 4;  // ran-protocols.md 2.13: PRB 0-3 and the last four

// SI-RNTI, P-RNTI (TS 38.321 V17.15.0 Table 7.1-1) and the RA-RNTIs of 5.1.3, of which the last one
// is 1 + 13 + 14 * 79 + 14 * 80 * 7 + 14 * 80 * 8. A C-RNTI is higher (ran-protocols.md 2.6).
constexpr bool is_common_rnti(uint16_t rnti) {
  return rnti >= 0xFFFE || (rnti >= 1 && rnti <= 17920);
}

}  // namespace

ReAuditor::ReAuditor(const CellConfig& cell)
    : n_rb_(cell.phy.carrier_n_rb),
      offset_to_carrier_(cell.phy.offset_to_carrier),
      phy_(cell.phy),
      res_(size_t{kSymbols} * kSubcarriers * n_rb_),
      shifts_(size_t{kSymbols} * n_rb_) {}

void ReAuditor::report(const std::string& text) {
  ++count_;
  if (findings_.size() < 50) {
    findings_.push_back("slot " + std::to_string(slot_.hsfn) + "." + std::to_string(slot_.sfn) +
                        "." + std::to_string(slot_.slot) + ": " + text);
  }
}

void ReAuditor::start(SlotPoint slot, Direction direction) {
  slot_ = slot;
  direction_ = direction;
  std::fill(res_.begin(), res_.end(), uint16_t{0});
  std::fill(shifts_.begin(), shifts_.end(), uint16_t{0});
}

bool ReAuditor::is_direction(uint32_t symbol, Direction direction) const {
  const phy::TddPattern& tdd = phy_.tdd;
  const uint32_t at = slot_.slot % tdd.period_slots * kSymbols + symbol;
  const uint32_t dl = tdd.dl_slots * kSymbols + tdd.dl_symbols;
  const uint32_t ul = (tdd.period_slots - tdd.ul_slots) * kSymbols - tdd.ul_symbols;
  return direction == Direction::Dl ? at < dl : at >= ul;
}

std::string ReAuditor::name_of(uint32_t use) {
  constexpr std::array<const char*, 9> kNames = {
      "nothing", "SSB",   "CSI-RS",         "PDCCH",         "PDSCH",
      "PRACH",   "PUSCH", "PUCCH format 0", "PUCCH format 2"};
  return std::string(kNames.at(use / 256)) + " " + std::to_string(use % 256);
}

void ReAuditor::put(Signal signal, uint32_t index, uint32_t symbol, uint32_t subcarrier) {
  const uint32_t use = 256 * static_cast<uint32_t>(signal) + index;
  if (symbol >= kSymbols || subcarrier >= n_rb_ * kSubcarriers) {
    report(name_of(use) + " outside of the grid");
    return;
  }
  uint16_t& present = res_[size_t{symbol} * n_rb_ * kSubcarriers + subcarrier];
  if (present != 0) {
    report(name_of(use) + " on " + name_of(present) + ", symbol " + std::to_string(symbol) +
           ", subcarrier " + std::to_string(subcarrier));
  }
  present = static_cast<uint16_t>(use);
}

bool ReAuditor::is_used_by(Signal signal, uint32_t symbol, uint32_t subcarrier) const {
  return symbol < kSymbols && subcarrier < n_rb_ * kSubcarriers &&
         res_[size_t{symbol} * n_rb_ * kSubcarriers + subcarrier] / 256U ==
             static_cast<uint32_t>(signal);
}

void ReAuditor::put_rb(Signal signal, uint32_t index, uint32_t symbol, uint32_t prb) {
  for (uint32_t k = 0; k < kSubcarriers; ++k) {
    put(signal, index, symbol, prb * kSubcarriers + k);
  }
}

// --- DL ----------------------------------------------------------------------------------------

// TS 38.211 V17.11.0 7.4.3.1: 240 subcarriers in 4 symbols; the position comes from the frequency,
// in steps of 15 kHz.
void ReAuditor::put_ssb() {
  const uint32_t first = (phy_.ssb_arfcn - 240 - phy_.dl_point_a_arfcn) / 2;  // 30 kHz, from CRB 0
  constexpr uint32_t kFirstSymbol = 2;                                        // SSB 0 of case C
  for (uint32_t symbol = kFirstSymbol; symbol < kFirstSymbol + 4; ++symbol) {
    for (uint32_t k = 0; k < 240; ++k) {
      put(Signal::Ssb, 0, symbol, first - offset_to_carrier_ * kSubcarriers + k);
    }
  }
}

// TS 38.211 V17.11.0 7.4.1.5.3: the locations (k, l) of the CDM groups as Table 7.4.1.5.3-1 lists
// them, and the REs (k', l') of a group. k: index i of k_i, for rows 1 and 4 also an offset to it.
std::vector<std::pair<uint32_t, uint32_t>> ReAuditor::csi_rs_res(const phy::CsiRsPdu& pdu) {
  struct Group {
    uint32_t i, offset;
    bool l1;
    uint32_t later;
  };
  // k_first ... k_last at l_0 or l_1 plus `later`
  const auto groups = [](uint32_t n_k, const std::vector<std::pair<bool, uint32_t>>& symbols) {
    std::vector<Group> list;
    for (const auto& [l1, later] : symbols) {
      for (uint32_t i = 0; i < n_k; ++i) list.push_back({i, 0, l1, later});
    }
    return list;
  };
  std::vector<Group> list;
  uint32_t n_k = 2;  // k' = 0, 1
  uint32_t n_l = 1;  // l' = 0; 0, 1; 0 ... 3
  switch (pdu.row) {
    case 1:
      list = {{0, 0, false, 0}, {0, 4, false, 0}, {0, 8, false, 0}};
      n_k = 1;
      break;
    case 2:
      list = groups(1, {{false, 0}});
      n_k = 1;
      break;
    case 3:
      list = groups(1, {{false, 0}});
      break;
    case 4:
      list = {{0, 0, false, 0}, {0, 2, false, 0}};
      break;
    case 5:
      list = groups(1, {{false, 0}, {false, 1}});
      break;
    case 6:
      list = groups(4, {{false, 0}});
      break;
    case 7:
      list = groups(2, {{false, 0}, {false, 1}});
      break;
    case 8:
      list = groups(2, {{false, 0}});
      n_l = 2;
      break;
    case 9:
      list = groups(6, {{false, 0}});
      break;
    case 10:
      list = groups(3, {{false, 0}});
      n_l = 2;
      break;
    case 11:
      list = groups(4, {{false, 0}, {false, 1}});
      break;
    case 12:
      list = groups(4, {{false, 0}});
      n_l = 2;
      break;
    case 13:
      list = groups(3, {{false, 0}, {false, 1}, {true, 0}, {true, 1}});
      break;
    case 14:
      list = groups(3, {{false, 0}, {true, 0}});
      n_l = 2;
      break;
    case 15:
      list = groups(3, {{false, 0}});
      n_l = 4;
      break;
    case 16:
      list = groups(4, {{false, 0}, {false, 1}, {true, 0}, {true, 1}});
      break;
    case 17:
      list = groups(4, {{false, 0}, {true, 0}});
      n_l = 2;
      break;
    case 18:
      list = groups(4, {{false, 0}});
      n_l = 4;
      break;
    default:
      break;
  }
  std::vector<uint32_t> f;  // numbers of the bits that are set
  for (uint32_t bit = 0; bit < 12; ++bit) {
    if ((uint32_t{pdu.freq_bitmap} >> bit & 1U) != 0) f.push_back(bit);
  }
  const uint32_t factor = pdu.row <= 2 ? 1 : pdu.row == 4 ? 4 : 2;
  std::vector<std::pair<uint32_t, uint32_t>> res;
  for (const Group& group : list) {
    for (uint32_t k = 0; k < n_k; ++k) {
      for (uint32_t l = 0; l < n_l; ++l) {
        res.emplace_back((group.l1 ? pdu.l1 : pdu.l0) + group.later + l,
                         factor * f.at(group.i) + group.offset + k);
      }
    }
  }
  return res;
}

void ReAuditor::put_csi_rs() {
  uint32_t index = 0;
  for (const phy::PeriodicCsiRs& csi_rs : phy_.periodic_csi_rs) {
    const phy::CsiRsPdu& pdu = csi_rs.pdu;
    const uint32_t n = slot_.sfn * 20U + slot_.slot;
    if (n % csi_rs.period_slots != csi_rs.offset_slots) {
      continue;
    }
    const auto res = csi_rs_res(pdu);
    for (uint32_t crb = pdu.start_crb; crb < uint32_t{pdu.start_crb} + pdu.n_rb; ++crb) {
      for (const auto& [symbol, k] : res) {
        put(Signal::CsiRs, index, symbol, (crb - offset_to_carrier_) * kSubcarriers + k);
      }
    }
    ++index;
  }
  has_csi_rs_ = index != 0;
}

// TS 38.211 V17.11.0 7.3.2.2
std::vector<uint32_t> ReAuditor::pdcch_crbs(const phy::PdcchPdu& pdu, const phy::DciPdu& dci) {
  std::vector<uint32_t> coreset;  // its CRBs, lowest first
  if (pdu.coreset_type == phy::kCoreset0) {
    for (uint32_t i = 0; i < pdu.bwp_size; ++i) {
      coreset.push_back(pdu.bwp_start_crb + i);
    }
  } else {
    const uint32_t group0 = (pdu.bwp_start_crb + 5U) / 6U * 6U;
    for (uint32_t group = 0; group < 45; ++group) {
      if ((pdu.freq_domain_bitmap >> (44 - group) & 1U) != 0) {
        for (uint32_t i = 0; i < 6; ++i) {
          coreset.push_back(group0 + 6 * group + i);
        }
      }
    }
  }
  const auto n_regs = static_cast<uint32_t>(coreset.size() * pdu.n_symbols);
  const uint32_t bundle_size =
      pdu.cce_reg_mapping == phy::kCceRegInterleaved ? uint32_t{pdu.reg_bundle_size} : 6U;
  const uint32_t n_bundles = n_regs / bundle_size;
  std::vector<uint32_t> f(n_bundles);
  for (uint32_t x = 0; x < n_bundles; ++x) {
    f[x] = x;
  }
  if (pdu.cce_reg_mapping == phy::kCceRegInterleaved) {
    const uint32_t big_r = pdu.interleaver_size;
    const uint32_t big_c = n_regs / (bundle_size * big_r);
    for (uint32_t c = 0; c < big_c; ++c) {
      for (uint32_t r = 0; r < big_r; ++r) {
        f[c * big_r + r] = (r * big_c + c + pdu.shift_index) % n_bundles;
      }
    }
  }
  std::vector<uint32_t> crbs;
  for (uint32_t cce = dci.cce_index; cce < uint32_t{dci.cce_index} + dci.aggregation_level; ++cce) {
    for (uint32_t i = 0; i < 6 / bundle_size; ++i) {
      const uint32_t bundle = f.at(6 * cce / bundle_size + i);
      for (uint32_t reg = bundle * bundle_size; reg < (bundle + 1) * bundle_size; ++reg) {
        crbs.push_back(coreset.at(reg / pdu.n_symbols));  // time first
      }
    }
  }
  return crbs;
}

void ReAuditor::put_pdcch(const phy::PdcchPdu& pdu, uint32_t& index) {
  for (const phy::DciPdu& dci : pdu.dci) {
    std::vector<uint32_t> seen;
    for (const uint32_t crb : pdcch_crbs(pdu, dci)) {
      // REGs of one RB follow each other in time.
      const auto before = static_cast<uint32_t>(std::count(seen.begin(), seen.end(), crb));
      seen.push_back(crb);
      put_rb(Signal::Pdcch, index, pdu.start_symbol + before, crb - offset_to_carrier_);
    }
    ++seen_.dci;
    ++index;
  }
}

// TS 38.211 V17.11.0 7.3.1.6: the bundles are written down one after the other as the text does.
std::vector<uint32_t> ReAuditor::pdsch_prbs(const phy::PdschPdu& pdu) const {
  const bool is_common = pdu.vrb_context != phy::kVrbDedicated;
  const uint32_t first_prb = is_common ? pdu.coreset_start_prb : 0;
  const uint32_t size = is_common ? pdu.n_bwp_init_rb : pdu.bwp_size;
  std::vector<uint32_t> prb_of_vrb;
  if (!pdu.vrb_interleaved) {
    for (uint32_t vrb = 0; vrb < pdu.bwp_size; ++vrb) {
      prb_of_vrb.push_back(first_prb + vrb);
    }
  } else {
    const uint32_t bundle_size = is_common ? 2 : pdu.vrb_bundle_size;
    const uint32_t cut =
        pdu.vrb_context == phy::kVrbType0Css ? 0 : (pdu.bwp_start_crb + first_prb) % bundle_size;
    std::vector<std::vector<uint32_t>> bundles;  // of RBs that count from the first one of the set
    for (uint32_t rb = 0; rb < size;) {
      const uint32_t n = std::min(size - rb, rb == 0 ? bundle_size - cut : bundle_size);
      bundles.emplace_back();
      for (uint32_t i = 0; i < n; ++i) {
        bundles.back().push_back(rb + i);
      }
      rb += n;
    }
    const auto n_bundles = static_cast<uint32_t>(bundles.size());
    std::vector<uint32_t> f(n_bundles);
    const uint32_t big_c = n_bundles / 2;
    for (uint32_t c = 0; c < big_c; ++c) {
      for (uint32_t r = 0; r < 2; ++r) {
        f[c * 2 + r] = r * big_c + c;
      }
    }
    f[n_bundles - 1] = n_bundles - 1;
    for (uint32_t j = 0; j < n_bundles; ++j) {
      for (const uint32_t rb : bundles[f[j]]) {
        prb_of_vrb.push_back(first_prb + rb);
      }
    }
  }
  std::vector<uint32_t> prbs;
  for (uint32_t i = 0; i < pdu.freq.n_vrb; ++i) {
    const uint32_t vrb = pdu.freq.start_vrb + i;
    prbs.push_back(vrb < prb_of_vrb.size() ? prb_of_vrb[vrb] : n_rb_);
  }
  return prbs;
}

void ReAuditor::put_pdsch(const phy::PdschPdu& pdu, uint32_t index) {
  std::vector<uint32_t> prbs = pdsch_prbs(pdu);
  const std::string name = "PDSCH " + std::to_string(index);
  ++seen_.pdsch;
  seen_.pdsch_interleaved += pdu.vrb_interleaved ? 1U : 0U;
  seen_.pdsch_with_csi_rs += pdu.reserved.empty() ? 0U : 1U;
  if (prbs.empty()) {
    report(name + " without an RB");
  }
  if (has_ssb_) {
    ++seen_.pdsch_in_ssb_slot;
    // From the first to the last subcarrier of the SSB, whatever it leaves of an RB
    const uint32_t first = (phy_.ssb_arfcn - 240 - phy_.dl_point_a_arfcn) / 2;
    const uint32_t first_crb = first / kSubcarriers;
    const uint32_t last_crb = (first + 239) / kSubcarriers;
    const bool overlaps_in_time = pdu.start_symbol <= 5 && pdu.start_symbol + pdu.n_symbols > 2;
    if (overlaps_in_time && std::any_of(prbs.begin(), prbs.end(), [&](uint32_t prb) {
          return prb + offset_to_carrier_ >= first_crb && prb + offset_to_carrier_ <= last_crb;
        })) {
      report(name + " on an RB that the SSB touches");
    }
  }
  // Only a PDSCH for a C-RNTI leaves out the CSI-RS (TS 38.211 V17.11.0 7.3.1.5). With the others
  // the UE expects data there, so reserving the REs does not help.
  if (has_csi_rs_ && is_common_rnti(pdu.rnti)) {
    report(name + " for SI-, RA- or P-RNTI in a slot with CSI-RS");
  }
  for (uint32_t symbol = pdu.start_symbol; symbol < uint32_t{pdu.start_symbol} + pdu.n_symbols;
       ++symbol) {
    const bool is_dmrs = (uint32_t{pdu.dmrs_symbol_mask} >> symbol & 1U) != 0;
    if (!is_direction(symbol, Direction::Dl)) {
      report(name + " in a symbol that is not DL");
    }
    for (const uint32_t prb : prbs) {
      for (uint32_t k = 0; k < kSubcarriers; ++k) {
        const bool is_reserved = std::any_of(
            pdu.reserved.begin(), pdu.reserved.end(), [&](const phy::ReservedRe& reserved) {
              const uint32_t crb = prb + offset_to_carrier_;
              return crb >= reserved.start_crb &&
                     crb < uint32_t{reserved.start_crb} + reserved.n_rb &&
                     (uint32_t{reserved.symbol_mask} >> symbol & 1U) != 0 &&
                     (uint32_t{reserved.re_mask} >> k & 1U) != 0;
            });
        if (is_reserved && !is_used_by(Signal::CsiRs, symbol, prb * kSubcarriers + k)) {
          report(name + " reserves an RE without CSI-RS, symbol " + std::to_string(symbol) +
                 ", subcarrier " + std::to_string(prb * kSubcarriers + k));
        }
        // Reserved REs take no data, but DMRS cannot move (TS 38.214 V17.16.0 5.1.4).
        if (!is_reserved || is_dmrs) {
          put(Signal::Pdsch, index, symbol, prb * kSubcarriers + k);
        }
      }
    }
  }
}

void ReAuditor::check(const phy::DlSlotRequest& request) {
  start(request.dl_tti.slot, Direction::Dl);
  ++seen_.dl_slots;
  has_ssb_ = slot_.sfn % 2 == 0 && slot_.slot == 0;
  if (has_ssb_ == request.dl_tti.ssb.empty()) {
    report("SsbPdu missing or misplaced");
  }
  if (has_ssb_) {
    put_ssb();
  }
  put_csi_rs();
  uint32_t n_dci = 0;
  for (const auto* list : {&request.dl_tti.pdcch, &request.ul_dci.pdcch}) {
    for (const phy::PdcchPdu& pdu : *list) {
      put_pdcch(pdu, n_dci);
    }
  }
  uint32_t index = 0;
  for (const phy::PdschPdu& pdu : request.dl_tti.pdsch) {
    put_pdsch(pdu, index++);
  }
}

// --- UL ----------------------------------------------------------------------------------------

void ReAuditor::put_prach(const phy::PrachPdu& pdu, uint32_t index) {
  // TS 38.211 V17.11.0 5.3.2, Tables 6.3.3.1-2 and 6.3.3.2-1: 139 subcarriers from the third one of
  // 12 RBs; format A2 lasts 4 symbols, B4 lasts 12.
  const uint32_t first = (phy_.prach.freq_start_crb - offset_to_carrier_) * kSubcarriers + 2;
  const uint32_t n_symbols = pdu.format == phy::kPrachFormatB4 ? 12 : 4;
  ++seen_.prach;
  for (uint32_t symbol = pdu.start_symbol; symbol < pdu.start_symbol + n_symbols; ++symbol) {
    for (uint32_t k = 0; k < 139; ++k) {
      put(Signal::Prach, index, symbol, first + k);
    }
  }
}

void ReAuditor::put_pusch(const phy::PuschPdu& pdu, uint32_t index) {
  ++seen_.pusch;
  seen_.pusch_with_uci += pdu.uci.harq_bits + pdu.uci.csi1_bits > 0 ? 1U : 0U;
  seen_.pusch_whole_carrier += pdu.freq.n_vrb == n_rb_ ? 1U : 0U;
  for (uint32_t symbol = pdu.start_symbol; symbol < uint32_t{pdu.start_symbol} + pdu.n_symbols;
       ++symbol) {
    if (!is_direction(symbol, Direction::Ul)) {
      report("PUSCH in a symbol that is not UL");
    }
    for (uint32_t i = 0; i < pdu.freq.n_vrb; ++i) {
      put_rb(Signal::Pusch, index, symbol, pdu.freq.start_vrb + i);
    }
  }
}

void ReAuditor::put_pucch(const phy::PucchPdu& pdu, uint32_t index) {
  const bool is_format0 = pdu.format == 0;
  ++(is_format0 ? seen_.pucch_f0 : seen_.pucch_f2);
  // Cyclic shifts that the UE may choose, TS 38.213 V17.14.0 9.2.3-3, 9.2.3-4, 9.2.4, 9.2.5-1, -2.
  // The hopping of the shift is the same for all UEs of the cell.
  uint32_t shifts = 0;
  const auto may_use = [&](std::initializer_list<uint32_t> values) {
    for (const uint32_t m_cs : values) {
      shifts |= 1U << (pdu.initial_cyclic_shift + m_cs) % 12;
    }
  };
  if (is_format0) {
    if (pdu.harq_bits == 0) may_use({0});
    if (pdu.harq_bits == 1) may_use({0, 6});
    if (pdu.harq_bits == 2) may_use({0, 3, 6, 9});
    if (pdu.harq_bits == 1 && pdu.sr_bits != 0) may_use({3, 9});
    if (pdu.harq_bits == 2 && pdu.sr_bits != 0) may_use({1, 4, 7, 10});
    if (pdu.harq_bits > 2 || pdu.csi1_bits != 0) report("PUCCH format 0 with more than 2 bits");
  } else if (pdu.harq_bits + pdu.sr_bits + pdu.csi1_bits <= 2) {
    report("PUCCH format 2 with 2 bits or less");
  }
  for (uint32_t i = 0; i < pdu.n_symbols; ++i) {
    const uint32_t symbol = pdu.start_symbol + i;
    const bool second_hop = pdu.freq_hopping && i >= pdu.n_symbols / 2U;
    const uint32_t first = second_hop ? pdu.second_hop_prb : pdu.start_prb;
    if (!is_direction(symbol, Direction::Ul)) {
      report("PUCCH in a symbol that is not UL");
    }
    for (uint32_t prb = first; prb < first + pdu.n_rb; ++prb) {
      if (!is_format0) {
        put_rb(Signal::Pucch2, index, symbol, prb);
        continue;
      }
      uint16_t& used = shifts_.at(size_t{symbol} * n_rb_ + prb);
      if (used == 0) {
        put_rb(Signal::Pucch0, index, symbol, prb);
      } else if ((used & shifts) != 0) {
        report("PUCCH format 0 " + std::to_string(index) + " with a cyclic shift in use, symbol " +
               std::to_string(symbol) + ", PRB " + std::to_string(prb));
      }
      used = static_cast<uint16_t>(used | shifts);
    }
  }
}

void ReAuditor::check(const phy::UlTtiRequest& request) {
  start(request.slot, Direction::Ul);
  ++seen_.ul_slots;
  uint32_t index = 0;
  for (const phy::PrachPdu& pdu : request.prach) {
    put_prach(pdu, index++);
  }
  index = 0;
  for (const phy::PuschPdu& pdu : request.pusch) {
    put_pusch(pdu, index++);
  }
  index = 0;
  for (const phy::PucchPdu& pdu : request.pucch) {
    put_pucch(pdu, index++);
  }
  seen_.max_pucch_in_slot =
      std::max(seen_.max_pucch_in_slot, static_cast<uint32_t>(request.pucch.size()));

  std::multiset<uint16_t> senders;
  for (const phy::PuschPdu& pdu : request.pusch) senders.insert(pdu.rnti);
  for (const phy::PucchPdu& pdu : request.pucch) senders.insert(pdu.rnti);
  for (const uint16_t rnti : senders) {
    if (senders.count(rnti) > 1) {
      report("RNTI " + std::to_string(rnti) + " sends more than once");
    }
  }
  for (const phy::PuschPdu& pdu : request.pusch) {
    const uint32_t end = pdu.freq.start_vrb + pdu.freq.n_vrb;
    const bool in_band = pdu.freq.start_vrb < kBandRbs || end > n_rb_ - kBandRbs;
    if (in_band &&
        std::any_of(request.pucch.begin(), request.pucch.end(),
                    [&](const phy::PucchPdu& other) { return other.rnti != pdu.rnti; })) {
      report("PUSCH in the band while another UE has a PUCCH");
    }
    if (slot_.slot == 19 && pdu.freq.start_vrb < 16) {
      report("PUSCH in slot 19 below PRB 16");
    }
  }
}

}  // namespace gstack::ran::test
