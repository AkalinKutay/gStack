#include "tests/ran/grid/ue_model.h"

#include <algorithm>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <utility>

namespace gstack::ran::test {
namespace {

using fakes::FakeL1;
using phy::DetState;

// Times in us, TS 38.211 V17.11.0 5.3.1 at 30 kHz: a slot of 500 us, 14 symbols
constexpr double kSymbolUs = (2048 + 144) * 64.0 / 2 / 1966.08;
constexpr double kTaOffsetUs = 25600 / 1966.08;
double start_us(int symbol) { return symbol == 0 ? 0 : 500 - (14 - symbol) * kSymbolUs; }

uint64_t serial_of(std::span<const uint8_t> tb) {
  uint64_t serial = 0;
  std::memcpy(&serial, tb.data(), std::min<size_t>(7, tb.size()));
  return serial;
}

bool in_slot(int64_t slot, uint16_t period, uint16_t offset) {
  return slot % period == offset % period;
}

// TS 38.213 V17.14.0 Tables 9.2.3-3, 9.2.3-4, 9.2.5-1, 9.2.5-2: m_cs
uint32_t cyclic_shift(const std::vector<bool>& acks, bool positive_sr) {
  if (acks.empty()) return 0;
  if (acks.size() == 1) return (acks[0] ? 6U : 0U) + (positive_sr ? 3U : 0U);
  const uint32_t base = acks[0] ? (acks[1] ? 6 : 9) : (acks[1] ? 3 : 0);
  return base + (positive_sr ? 1U : 0U);
}

}  // namespace

UeModel::UeModel(const CellConfig& cell, const UeL2Config* config, Rnti rnti, const AirChances& air,
                 Random& random, Findings& findings)
    : cell_(cell),
      config_(config),
      rnti_(rnti),
      air_(air),
      random_(random),
      findings_(findings),
      css_(css_fallback_dci(cell).value()) {
  if (config != nullptr) {
    sizes_ = dci_sizes(cell, *config).value();
  }
}

void UeModel::complain(int64_t slot, const std::string& text) {
  findings_.add("RNTI " + std::to_string(rnti_) + ", slot " + std::to_string(slot) + ": " + text);
}

// 5.2 empties the buffers and nothing else. DL: a repetition cannot be combined any more, but the
// NDIs stay, and a TB that was decoded is not delivered again (5.3.2.2). UL: an empty buffer makes
// every grant a new TB (5.4.2.1).
void UeModel::flush(int64_t deaf_until) {
  deaf_until_ = deaf_until;
  for (DlProcess& process : dl_) {
    process.rvs.clear();
    process.busy_until = -1;
  }
  for (UlProcess& process : ul_) {
    process.full = false;
    process.last_slot = -1;  // it does not send what was granted
  }
  assignments_.clear();
  grants_.clear();
  set_periodic(nullptr, deaf_until);
}

void UeModel::apply(const UeL2Config& config) {
  config_ = &config;
  sizes_ = dci_sizes(cell_, config).value();
}

void UeModel::release_soft_buffers(uint16_t mask) {
  for (uint8_t id = 0; id < kMaxHarq; ++id) {
    if ((uint32_t{mask} >> id & 1U) != 0) combined_.erase(id);
  }
}

void UeModel::start_dl_tb(uint8_t harq_id) {
  DlProcess& process = dl_[harq_id];
  process.skipped_tb = !process.seen_tb;
  process.seen_tb = false;
}

// --- DCIs --------------------------------------------------------------------------------------

// TS 38.213 V17.14.0 10.1, written out: Y(-1) = RNTI, Y(n) = A Y(n - 1) mod 65537
bool UeModel::is_candidate(const phy::PdcchPdu& pdcch, const phy::DciPdu& dci, uint8_t slot) const {
  const uint32_t level = dci.aggregation_level;
  uint64_t y = 0;
  uint32_t n_cce = pdcch.bwp_size / 6U;
  uint32_t n_candidates = level == 4   ? cell_.css_al4_candidates
                          : level == 8 ? cell_.css_al8_candidates
                                       : 0;
  if (pdcch.coreset_type != phy::kCoreset0) {
    if (config_ == nullptr) return false;
    const PdcchConfig& config = config_->pdcch;
    constexpr std::array<uint64_t, 3> kA = {39827, 39829, 39839};
    y = rnti_;
    for (uint32_t n = 0; n <= slot; ++n) y = kA[config.coreset_id % 3] * y % 65537;
    n_cce = static_cast<uint32_t>(__builtin_popcountll(config.coreset_rb_bitmap));
    n_candidates = config.candidates[static_cast<size_t>(__builtin_ctz(level))];
  }
  for (uint32_t m = 0; m < n_candidates; ++m) {
    if (level * ((y + m * n_cce / (level * n_candidates)) % (n_cce / level)) == dci.cce_index) {
      return true;
    }
  }
  return false;
}

void UeModel::receive(const phy::DlSlotRequest& request,
                      const std::vector<std::span<const uint8_t>>& tbs, bool on_air,
                      std::optional<int64_t> known_from) {
  const int64_t now = slot_index(request.dl_tti.slot);
  if (now < deaf_until_) return;
  for (const auto* list : {&request.dl_tti.pdcch, &request.ul_dci.pdcch}) {
    for (const phy::PdcchPdu& pdcch : *list) {
      for (const phy::DciPdu& pdu : pdcch.dci) {
        if (pdu.rnti != rnti_) continue;
        if (!is_candidate(pdcch, pdu, request.dl_tti.slot.slot)) {
          complain(now, "DCI outside of the search spaces");
        }
        const bool missed = !on_air || random_.chance(air_.dci_missed);
        const DciPayload payload{pdu.payload_bits, pdu.payload};
        const bool css = pdcch.coreset_type == phy::kCoreset0;
        // A DCI that both sides know not to have been sent is no reason to disagree later on.
        const auto disagree = [&](int64_t ul_slot) {
          return missed && !(known_from && !on_air && ul_slot >= *known_from);
        };
        if (css) {
          if (const auto dl = unpack_1_0(css_, payload)) {
            Dci11 dci{};
            dci.rb = dl->pdsch.rb;
            dci.time_alloc = dl->pdsch.time_alloc;
            dci.ndi = dl->ndi;
            dci.rv = dl->rv;
            dci.harq_id = dl->harq_id;
            dci.dai = dl->dai;
            dci.pucch_resource = dl->pucch_resource;
            dci.harq_timing = dl->harq_timing;
            take_assignment(request, tbs, now, dci, true, pdu.cce_index, missed,
                            disagree(now + dl->harq_timing + 1));
          } else if (const auto ul = unpack_0_0(css_, payload)) {
            Dci01 dci{};
            dci.rb = ul->rb;
            dci.time_alloc = ul->time_alloc;
            dci.ndi = ul->ndi;
            dci.rv = ul->rv;
            dci.harq_id = ul->harq_id;
            take_grant(now, dci, true, missed, missed);
          } else {
            complain(now, "DCI that cannot be read in CORESET 0");
          }
        } else if (const auto dl = unpack_1_1(sizes_->dci_1_1, payload);
                   dl && pdu.payload_bits == sizes_->dci_1_1.payload_bits) {
          take_assignment(request, tbs, now, *dl, false, pdu.cce_index, missed,
                          disagree(now + config_->pucch.dl_data_to_ul_ack[dl->harq_timing]));
        } else if (const auto ul = unpack_0_1(sizes_->dci_0_1, payload)) {
          take_grant(now, *ul, false, missed, missed);
        } else {
          complain(now, "DCI that cannot be read in CORESET 1");
        }
      }
    }
  }
}

void UeModel::take_assignment(const phy::DlSlotRequest& request,
                              const std::vector<std::span<const uint8_t>>& tbs, int64_t now,
                              const Dci11& dci, bool fallback, uint8_t first_cce, bool missed,
                              bool disagree) {
  const int64_t k1 =
      fallback ? dci.harq_timing + 1 : config_->pucch.dl_data_to_ul_ack[dci.harq_timing];
  const int64_t ack_slot = now + k1;
  if (disagree) disagree_.insert(ack_slot);
  if (missed) return;

  // TS 38.214 V17.16.0 Table 5.1.2.1.1-1: which list the field counts in
  const TimeAlloc time =
      fallback ? cell_.pdsch_alloc[dci.time_alloc] : config_->pdsch.alloc[dci.time_alloc];
  size_t place = 0;
  while (place < request.dl_tti.pdsch.size() && request.dl_tti.pdsch[place].rnti != rnti_) ++place;
  if (place == request.dl_tti.pdsch.size()) {
    complain(now, "DCI without a PDSCH");
    return;
  }
  const phy::PdschPdu& pdu = request.dl_tti.pdsch[place];
  if (pdu.start_symbol != time.start_symbol || pdu.n_symbols != time.n_symbols ||
      pdu.freq.start_vrb != dci.rb.start || pdu.freq.n_vrb != dci.rb.n_rb || pdu.rv != dci.rv) {
    complain(now, "the PDSCH is not where the DCI says");
  }

  // TS 38.214 5.3 with the additional symbol of TS 38.213 9.2.5: N1 = 13
  const double gap = static_cast<double>(k1) * 500 - kTaOffsetUs -
                     start_us(time.start_symbol + time.n_symbols - 1) - kSymbolUs;
  if (gap < 14 * kSymbolUs) complain(now, "no time to prepare the HARQ-ACK");
  // TS 38.214 5.1: neither another PDSCH in the process nor HARQ-ACK out of order
  DlProcess& process = dl_[dci.harq_id];
  if (now <= process.busy_until) complain(now, "PDSCH before the HARQ-ACK of its process is sent");
  if (ack_slot < last_ack_slot_) complain(now, "HARQ-ACK out of order");
  // TS 38.213 9
  const auto grant = grants_.find(ack_slot);
  if (grant != grants_.end() && grant->second.slot < now) {
    complain(now, "PDSCH after the grant for the PUSCH that has its HARQ-ACK");
  }
  process.busy_until = ack_slot;
  last_ack_slot_ = ack_slot;

  // TS 38.321 5.3.2.2
  const uint64_t serial = serial_of(tbs[place]);
  const bool is_new = !process.used || process.ndi != dci.ndi;
  if (is_new) {
    ++seen_.new_tbs;
    process.rvs.clear();
    process.decoded = false;
    process.serial = serial;
    process.tb_size = pdu.tb_size_bytes;
  } else {
    ++seen_.repetitions;
    if (process.serial != serial && process.skipped_tb) {
      ++seen_.ndi_mistaken;  // it has missed every DCI of a TB in between: NDI has one bit
      mistaken_.insert(serial);
    } else if (process.serial != serial || process.tb_size != pdu.tb_size_bytes) {
      complain(now, "another TB under the same NDI");
    }
  }
  process.used = true;
  process.ndi = dci.ndi;
  process.seen_tb = true;
  process.rvs.insert(dci.rv);
  const bool decodable = process.rvs.count(0) != 0 || process.rvs.count(3) != 0;
  process.decoded |= decodable && random_.chance(air_.pdsch_decoded);
  if (process.decoded) decoded_.insert(process.serial);
  assignments_[ack_slot].push_back({.slot = now,
                                    .harq_id = dci.harq_id,
                                    .dai = dci.dai,
                                    .pucch_resource = dci.pucch_resource,
                                    .first_cce = first_cce,
                                    .ack = process.decoded});
}

void UeModel::take_grant(int64_t now, const Dci01& dci, bool fallback, bool missed, bool disagree) {
  const TimeAlloc time =
      fallback ? cell_.pusch_alloc[dci.time_alloc] : config_->pusch.alloc[dci.time_alloc];
  const int64_t slot = now + time.k;
  // Without Msg3 in its buffer it is not the UE that the TC-RNTI is for.
  const bool nobody = config_ == nullptr && !ul_[0].full;
  if (disagree || nobody) disagree_.insert(slot);
  if (missed || nobody) return;
  // TS 38.214 6.4 with the additional symbol of TS 38.213 9.2.5: N2 = 12, d_2,1 = 1; PDCCH in
  // symbol 0
  const double gap = time.k * 500.0 - kTaOffsetUs + start_us(time.start_symbol) - start_us(1);
  if (gap < 13 * kSymbolUs) complain(now, "no time to prepare the PUSCH");
  if (slot <= last_ul_slot_) complain(now, "PUSCH before one that was granted earlier");
  if (now == last_grant_slot_) complain(now, "two UL grants in a slot");
  UlProcess& process = ul_[dci.harq_id];
  if (now <= process.last_slot) complain(now, "grant before the last PUSCH of its process");
  last_ul_slot_ = slot;
  last_grant_slot_ = now;
  process.last_slot = slot;
  // TS 38.321 5.4.2.1; NDI is reserved for a TC-RNTI
  if (config_ == nullptr ? !process.full : (!process.full || process.ndi != dci.ndi)) {
    process.serial = offered_.count(slot) != 0 ? offered_.at(slot) : 0;
  }
  process.full = true;
  process.ndi = dci.ndi;
  grants_[slot] = {.slot = now,
                   .harq_id = dci.harq_id,
                   .rb = dci.rb,
                   .ul_dai = fallback ? std::nullopt : std::optional<uint8_t>(dci.dai)};
}

void UeModel::grant_msg3(int64_t dl_slot, int64_t ul_slot, RbRange rb, bool received) {
  if (!received) {
    disagree_.insert(ul_slot);
    return;
  }
  ul_[0] = {.full = true, .ndi = false, .serial = offered_.at(ul_slot), .last_slot = ul_slot};
  last_ul_slot_ = ul_slot;
  last_grant_slot_ = dl_slot;
  grants_[ul_slot] = {.slot = dl_slot, .harq_id = 0, .rb = rb, .ul_dai = std::nullopt};
}

// --- UCI ---------------------------------------------------------------------------------------

const UeL2Config* UeModel::periodic_at(int64_t slot) const {
  const auto next = periodic_.upper_bound(slot);
  return next == periodic_.begin() ? nullptr : std::prev(next)->second;
}

// The DAI counts modulo 4, so a DCI has the next higher number with that remainder. TS 38.213
// V17.14.0 9.1.3.1 and, with ul_dai, 9.1.3.2.
UeModel::Uci UeModel::uci_for(int64_t slot, std::optional<uint8_t> ul_dai, bool on_pusch) const {
  Uci uci;
  const auto found = assignments_.find(slot);
  if (found != assignments_.end()) {
    for (const Assignment& assignment : found->second) {
      while (config_ != nullptr && uci.acks.size() % 4 != assignment.dai) uci.acks.push_back(false);
      uci.ack_places[assignment.harq_id] = static_cast<uint32_t>(uci.acks.size());
      uci.acks.push_back(assignment.ack);
      uci.last = &assignment;
    }
  }
  if (ul_dai && !(uci.acks.empty() && *ul_dai == 3)) {
    while (uci.acks.empty() || (uci.acks.size() - 1) % 4 != *ul_dai) uci.acks.push_back(false);
  }
  if (const UeL2Config* const periodic = periodic_at(slot); periodic != nullptr) {
    const CsiReportConfig& csi = periodic->csi;
    uci.csi = csi.enabled && in_slot(slot, csi.period_slots, csi.offset_slots);
    const SrConfig& sr = periodic->sr;
    if (!on_pusch && sr.enabled && in_slot(slot, sr.period_slots, sr.offset_slots)) {
      uci.sr = false;
    }
  }
  return uci;
}

int32_t UeModel::draw_uci_ticks() {
  return static_cast<int32_t>(random_.chance(air_.uci_late)
                                  ? random_.between(4, 7)
                                  : random_.between(air_.first_uci_tick, 3));
}

std::vector<bool> UeModel::draw_cqi(int64_t slot) {
  const uint32_t cqi = random_.below(16);
  sent_cqi_[slot] = static_cast<uint8_t>(cqi);
  return {(cqi & 8U) != 0, (cqi & 4U) != 0, (cqi & 2U) != 0, (cqi & 1U) != 0};
}

std::optional<uint8_t> UeModel::received_cqi(int64_t slot) const {
  const auto found = sent_cqi_.find(slot);
  return found == sent_cqi_.end() ? std::nullopt : std::optional<uint8_t>(found->second);
}

const std::map<uint8_t, bool>* UeModel::received_acks(int64_t slot) const {
  const auto found = sent_acks_.find(slot);
  return found == sent_acks_.end() ? nullptr : &found->second;
}

// The resource, TS 38.213 V17.14.0 9.2.1 and 9.2.3
std::optional<phy::PucchPdu> UeModel::pucch_for(const Uci& uci) const {
  phy::PucchPdu mine{};
  const uint32_t n_bits =
      static_cast<uint32_t>(uci.acks.size()) + (uci.sr ? 1U : 0U) + (uci.csi ? 4U : 0U);
  const uint16_t last_prb = static_cast<uint16_t>(cell_.phy.carrier_n_rb - 1);
  if (config_ == nullptr) {
    const uint32_t n_cce = cell_.coreset0_n_rb / 6U;
    const uint32_t r = 2U * uci.last->first_cce / n_cce + 2U * uci.last->pucch_resource;
    const bool upper = r >= 8;
    const uint32_t i = upper ? r - 8 : r;
    const auto low = static_cast<uint16_t>(i / 3);
    const auto high = static_cast<uint16_t>(last_prb - i / 3);
    mine.start_prb = upper ? high : low;
    mine.second_hop_prb = upper ? low : high;
    mine.n_rb = 1;
    mine.start_symbol = 12;
    mine.n_symbols = 2;
    mine.initial_cyclic_shift = static_cast<uint8_t>(4 * (i % 3));
  } else {
    uint8_t id = 0;
    if (!uci.acks.empty()) {
      const auto& set =
          uci.acks.size() <= 2 && !uci.csi ? config_->pucch.set0 : config_->pucch.set1;
      if (uci.last == nullptr || uci.last->pucch_resource >= set.size()) return std::nullopt;
      id = set[uci.last->pucch_resource];
    } else {
      id = uci.csi ? config_->csi.pucch_resource : config_->sr.pucch_resource;
    }
    const PucchResource& resource = config_->pucch.resources[id];
    mine.format = resource.format;
    mine.start_prb = resource.start_rb;
    mine.second_hop_prb = resource.second_hop_rb;
    mine.start_symbol = resource.start_symbol;
    mine.n_symbols = resource.n_symbols;
    mine.initial_cyclic_shift = resource.initial_cyclic_shift;
    mine.n_rb = 1;
    if (resource.format == 2) {
      // 2.13: O <= 8 bits on one RB; CSI without HARQ-ACK always on both
      mine.n_rb = uci.acks.empty() || n_bits > 8 ? 2 : 1;
    }
  }
  return mine;
}

std::optional<UeModel::Sent> UeModel::sent(int64_t slot) {
  if (slot < std::max(deaf_until_, acks_from_)) return std::nullopt;
  if (const auto grant = grants_.find(slot); grant != grants_.end()) {
    return Sent{.is_pusch = true, .rb = grant->second.rb, .pucch = {}, .cyclic_shifts = 0};
  }
  const Uci uci = uci_for(slot, std::nullopt, false);
  if (uci.acks.empty() && !uci.csi && !uci.sr) return std::nullopt;
  const std::optional<phy::PucchPdu> pucch = pucch_for(uci);
  if (!pucch) return std::nullopt;
  uint32_t shifts = 0;
  if (pucch->format == 0) {
    for (uint32_t value = 0; value < 1U << uci.acks.size(); ++value) {
      const std::vector<bool> acks = uci.acks.size() == 2
                                         ? std::vector<bool>{(value & 1U) != 0, (value & 2U) != 0}
                                         : std::vector<bool>(uci.acks.size(), value != 0);
      for (const bool sr : {false, true}) {
        if (sr && !uci.sr) continue;
        shifts |= 1U << (pucch->initial_cyclic_shift + cyclic_shift(acks, sr)) % 12;
      }
    }
  } else {
    shifts = 0xFFF;
  }
  return Sent{.is_pusch = false, .rb = {}, .pucch = *pucch, .cyclic_shifts = shifts};
}

FakeL1::UciOutcome UeModel::send_pucch(const phy::PucchPdu& pdu, int64_t slot) {
  answered_.insert(slot);
  FakeL1::UciOutcome outcome;
  outcome.ticks = draw_uci_ticks();
  const auto all = [&](DetState state) {
    outcome.harq.state = outcome.sr.state = outcome.csi1.state = state;
    return outcome;
  };
  if (grants_.count(slot) != 0) {
    // It sends a PUSCH that the gNB does not wait for.
    if (compares_acks(slot)) complain(slot, "PUCCH expected in the slot of a PUSCH");
    return all(DetState::Dtx);
  }
  Uci uci = uci_for(slot, std::nullopt, false);
  if (uci.sr) uci.sr = random_.chance(air_.positive_sr);
  // Before RRCSetup it knows only the common resource, and the gNB serves SR and CSI already.
  const bool all_known = compares_all(slot);
  const bool comparable =
      all_known || (compares_acks(slot) && (pdu.harq_bits != 0 || !uci.acks.empty()));
  if (uci.acks.empty() && !uci.csi && !uci.sr) {
    if (comparable) {
      complain(slot, "PUCCH with " + std::to_string(pdu.harq_bits) + "+" +
                         std::to_string(pdu.sr_bits) + "+" + std::to_string(pdu.csi1_bits) +
                         " bits expected, but the UE has no UCI");
    }
    return all(DetState::Dtx);
  }

  const std::optional<phy::PucchPdu> pucch = pucch_for(uci);
  if (!pucch) {
    complain(slot, "PUCCH resource indicator without a resource");
    return all(DetState::Dtx);
  }
  const phy::PucchPdu& mine = *pucch;
  const bool same_place = pdu.format == mine.format && pdu.start_prb == mine.start_prb &&
                          pdu.second_hop_prb == mine.second_hop_prb && pdu.n_rb == mine.n_rb &&
                          pdu.start_symbol == mine.start_symbol &&
                          pdu.n_symbols == mine.n_symbols && pdu.freq_hopping;
  if (comparable) {
    ++seen_.compared_pucch;
    if (!same_place || pdu.initial_cyclic_shift != mine.initial_cyclic_shift ||
        pdu.harq_bits != uci.acks.size() ||
        (all_known && (pdu.sr_bits != 0) != uci.sr.has_value()) ||
        pdu.csi1_bits != (uci.csi ? 4 : 0)) {
      complain(slot, "the gNB expects " + std::to_string(pdu.harq_bits) + "+" +
                         std::to_string(pdu.sr_bits) + "+" + std::to_string(pdu.csi1_bits) +
                         " bits on PRB " + std::to_string(pdu.start_prb) + " (" +
                         std::to_string(pdu.n_rb) + "), the UE sends " +
                         std::to_string(uci.acks.size()) + "+" + (uci.sr ? "1" : "0") + "+" +
                         (uci.csi ? "4" : "0") + " on PRB " + std::to_string(mine.start_prb) +
                         " (" + std::to_string(mine.n_rb) + ")");
      return all(DetState::Dtx);
    }
  }
  if (random_.chance(air_.not_processed)) return all(DetState::NotProcessed);
  if (!same_place || random_.chance(air_.uci_missed)) return all(DetState::Dtx);

  // What the gNB reads, which is not always what the UE meant
  std::vector<bool> bits;
  if (mine.format == 0) {
    if (uci.acks.empty() && !*uci.sr) return all(DetState::Dtx);  // negative SR
    const uint32_t sent =
        mine.initial_cyclic_shift + cyclic_shift(uci.acks, uci.sr.value_or(false));
    const uint32_t m_cs = (sent + 12 - pdu.initial_cyclic_shift) % 12;
    std::optional<uint32_t> read;
    for (uint32_t value = 0; value < 1U << pdu.harq_bits; ++value) {
      for (uint32_t sr = 0; sr <= pdu.sr_bits; ++sr) {
        std::vector<bool> hypothesis;
        for (uint32_t i = 0; i < pdu.harq_bits; ++i) hypothesis.push_back((value >> i & 1U) != 0);
        if (cyclic_shift(hypothesis, sr != 0) == m_cs && !(hypothesis.empty() && sr == 0)) {
          read = value | sr << pdu.harq_bits;
        }
      }
    }
    if (!read) return all(DetState::Dtx);
    for (uint32_t i = 0; i < uint32_t{pdu.harq_bits} + pdu.sr_bits; ++i) {
      bits.push_back((*read >> i & 1U) != 0);
    }
  } else {
    bits = uci.acks;
    if (uci.sr) bits.push_back(*uci.sr);
    if (uci.csi) {
      const std::vector<bool> cqi = draw_cqi(slot);
      bits.insert(bits.end(), cqi.begin(), cqi.end());
    }
    const size_t due = size_t{pdu.harq_bits} + pdu.sr_bits + pdu.csi1_bits;
    if (bits.size() > due) return all(DetState::Dtx);
    bits.resize(due, false);  // the code is linear: unused bits read as 0
  }
  auto next = bits.begin();
  const auto take = [&](uint16_t n) {
    std::vector<bool> part(next, next + n);
    next += n;
    return FakeL1::UciPart{
        .state = DetState::Present, .bits = std::move(part), .crc = phy::CrcStatus::NotPresent};
  };
  for (const auto& [harq_id, place] : uci.ack_places) {
    sent_acks_[slot][harq_id] = uci.acks[place];
  }
  FakeL1::UciPart harq = take(pdu.harq_bits);
  FakeL1::UciPart sr = take(pdu.sr_bits);
  FakeL1::UciPart csi1 = take(pdu.csi1_bits);
  return {.harq = std::move(harq),
          .sr = std::move(sr),
          .csi1 = std::move(csi1),
          .csi2 = {},
          .ticks = outcome.ticks,
          .sinr_db = 20,
          .timing_offset_ns = 0};
}

// --- PUSCH -------------------------------------------------------------------------------------

FakeL1::PuschOutcome UeModel::send_pusch(const phy::PuschPdu& pdu, int64_t slot) {
  answered_.insert(slot);
  FakeL1::PuschOutcome outcome;
  outcome.ticks = static_cast<int32_t>(random_.chance(air_.crc_late) ? random_.between(6, 9)
                                                                     : random_.between(2, 5));
  outcome.uci.ticks = draw_uci_ticks();
  if (pdu.new_data) combined_.erase(pdu.harq_id);
  const auto found = grants_.find(slot);
  if (found == grants_.end()) {
    if (agrees(slot)) complain(slot, "PUSCH expected, but the UE has no grant");
    return outcome;
  }
  const Grant& grant = found->second;
  if (grant.harq_id != pdu.harq_id || grant.rb.start != pdu.freq.start_vrb ||
      grant.rb.n_rb != pdu.freq.n_vrb) {
    complain(slot, "the PUSCH is not where the DCI says");
    return outcome;
  }
  ++seen_.compared_pusch;
  const Uci uci = uci_for(slot, grant.ul_dai, true);
  // 2.13: nobody could see that one of them is missing.
  if (!grant.ul_dai && (pdu.uci.harq_bits != 0 || !uci.acks.empty())) {
    complain(slot, "HARQ-ACK on a PUSCH without a UL DAI");
  }
  const bool same_uci =
      pdu.uci.harq_bits == uci.acks.size() && pdu.uci.csi1_bits == (uci.csi ? 4 : 0);
  if (compares_acks(slot)) {
    seen_.compared_uci_on_pusch += pdu.uci.harq_bits + pdu.uci.csi1_bits > 0 ? 1U : 0U;
    if (!same_uci) {
      complain(slot, "the gNB expects " + std::to_string(pdu.uci.harq_bits) + "+" +
                         std::to_string(pdu.uci.csi1_bits) +
                         " UCI bits on the PUSCH, the UE sends " + std::to_string(uci.acks.size()) +
                         "+" + (uci.csi ? "4" : "0"));
    }
  }
  if (random_.chance(air_.not_processed)) {
    outcome.state = DetState::NotProcessed;
    return outcome;
  }
  const UlProcess& process = ul_[pdu.harq_id];
  combined_[pdu.harq_id].insert(process.serial);
  if (combined_[pdu.harq_id].size() > 1) complain(slot, "L1 combines two TBs");
  std::vector<uint8_t> tb(7);
  std::memcpy(tb.data(), &process.serial, tb.size());
  const bool uci_heard =
      pdu.uci.harq_bits + pdu.uci.csi1_bits > 0 && same_uci && !random_.chance(air_.uci_missed);
  if (uci_heard) {
    for (const auto& [harq_id, place] : uci.ack_places) {
      sent_acks_[slot][harq_id] = uci.acks[place];
    }
  }
  const auto part = [&](bool present, std::vector<bool> bits) {
    return uci_heard ? FakeL1::UciPart{.state = DetState::Present,
                                       .bits = present ? std::move(bits) : std::vector<bool>(),
                                       .crc = phy::CrcStatus::NotPresent}
                     : FakeL1::UciPart{};
  };
  return {
      .state = DetState::Present,
      .good = same_uci && random_.chance(air_.pusch_decoded),
      .tb = std::move(tb),
      .deadline_hit = random_.chance(air_.deadline_hit),
      .pool_exhausted = random_.chance(air_.pool_exhausted),
      .ticks = outcome.ticks,
      .sinr_db = 20,
      .timing_offset_ns = 0,
      .uci = {.harq = part(true, uci.acks),
              .sr = {},
              .csi1 = part(uci.csi, uci_heard && uci.csi ? draw_cqi(slot) : std::vector<bool>()),
              .csi2 = {},
              .ticks = outcome.uci.ticks}};
}

void UeModel::finish_slot(int64_t slot) {
  if (answered_.count(slot) == 0 && compares_acks(slot)) {
    if (grants_.count(slot) != 0) {
      complain(slot, "the gNB does not expect the PUSCH");
    } else {
      const Uci uci = uci_for(slot, std::nullopt, false);
      if (!uci.acks.empty() || (compares_all(slot) && (uci.sr || uci.csi))) {
        complain(slot, "the gNB does not expect the UCI");
      }
    }
  }
  const int64_t old = slot - 40;
  const auto forget = [old](auto& map) { map.erase(map.begin(), map.lower_bound(old)); };
  forget(assignments_);
  forget(grants_);
  forget(offered_);
  forget(sent_acks_);
  forget(sent_cqi_);
  forget(disagree_);
  forget(answered_);
  while (periodic_.size() > 1 && std::next(periodic_.begin())->first <= old) {
    periodic_.erase(periodic_.begin());
  }
}

}  // namespace gstack::ran::test
