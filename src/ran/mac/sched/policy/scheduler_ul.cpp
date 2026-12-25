#include <algorithm>
#include <bit>

#include "ran/mac/dci/dci.h"
#include "ran/mac/sched/policy/scheduler.h"

namespace gstack::ran {
namespace {

// TS 38.212 V17.13.0 Table 7.3.1.1.2-8: 2 CDM groups without data, port 0
constexpr uint8_t kUlAntennaPorts = 2;

// A grant that nobody asked for (2.4) has room for a packet of 1500 bytes and a report; a longer
// queue is known after it.
constexpr uint32_t kProactiveBytes = 1540;

}  // namespace

struct Scheduler::UlFormat {
  bool fallback = false;
  McsTable table{};
  uint8_t additional_pos = 0;
  const FreqField* field = nullptr;
};

Scheduler::UlFormat Scheduler::ul_format(const Ue& ue, UeIndex index,
                                         const UlOpportunity& opportunity) const noexcept {
  const UeSchedState& state = states_[ue.place];
  if (has_only_0_0(ue, index) || opportunity.field_0_1 == kNoRow) {
    return {.fallback = true,
            .table = McsTable::Qam64,
            .additional_pos = kFallbackAdditionalPos,
            .field = &ue.dci.css.ul};
  }
  return {.fallback = false,
          .table = state.config->pusch.mcs_table,
          .additional_pos = state.config->pusch.dmrs_additional_pos,
          .field = &ue.dci.dci_0_1.freq};
}

// --- Which grants belong into this slot ----------------------------------------------------------

void Scheduler::add_ul_candidate(UeIndex index, bool proactive) noexcept {
  Ue& ue = at(index);
  const UeSchedState& state = state_of(ue);
  const auto opportunity = next_ul_slot(layout_, *ue.entity, slot_, state.config,
                                        has_only_0_0(ue, index) ? ue.slots_for_0_0 : ~uint64_t{0});
  const bool answers = ue.awaits_new_tb;
  const bool repeats = !answers && ue.service == Service::Full && ue.entity->ul_repeat() != 0;
  if (!opportunity || (proactive && !opportunity->last) ||
      (!repeats && ue.entity->ul_free() == 0)) {
    return;
  }
  Demand demand = ul_demand(state);
  if (proactive || ue.service == Service::RequestsOnly) {
    demand.urgent_bytes = proactive ? 0 : kFirstGrantBytes;
    demand.bytes = proactive ? kProactiveBytes : kFirstGrantBytes;
  } else if (answers) {
    demand.urgent_bytes = std::max(demand.urgent_bytes, kFirstGrantBytes);
    demand.bytes = std::max(demand.bytes, kFirstGrantBytes);
  }
  const UlFormat format = ul_format(ue, index, *opportunity);
  const uint8_t mcs = ue.link.ul_mcs(format.table, opportunity->ul_slot);
  const uint8_t n_data_symbols = data_symbols(opportunity->alloc, format.additional_pos);
  const uint16_t most = ue.link.max_ul_prbs(format.table, mcs);
  const auto rbs = [&](uint32_t bytes) {
    return bytes == 0 ? uint16_t{0}
                      : std::min(most, prbs_for(tbs_, format.table, mcs, n_data_symbols, bytes));
  };
  ul_.push_back(
      {.ue = index,
       .opportunity = *opportunity,
       .answers = answers,
       .repeats = repeats,
       .proactive = proactive,
       .fallback = format.fallback,
       .now = false,
       .holds = false,
       .share = {.urgent = rbs(demand.urgent_bytes), .all = rbs(demand.bytes), .given = 0},
       .held = {}});
}

// Whether a grant that the UE has not asked for would be for new data within its rates (2.4). What
// it has reported waits for its turn, or for tokens.
bool Scheduler::may_have_more(const UeSchedState& state) noexcept {
  const bool has_data = std::any_of(state.ul_bsr_bytes.begin(), state.ul_bsr_bytes.end(),
                                    [](uint32_t bytes) { return bytes != 0; });
  const bool has_no_integrity_tokens =
      state.config->sched.integrity_max_kbps_ul != 0 && state.integrity_ul_tokens <= 0;
  return !has_data && !has_no_integrity_tokens &&
         std::all_of(state.channels.begin(), state.channels.end(), [&](const LcSchedState& queue) {
           const LogicalChannelConfig& channel = *queue.config;
           return channel.drb == 0 ||
                  (channel.qos.gbr ? queue.mfbr_ul_tokens : state.ambr_ul_tokens) > 0;
         });
}

void Scheduler::plan_ul() noexcept {
  ul_.clear();
  held_ = held_for_last_ = {};
  if (layout_.timing.dl_at(slot_).pusch_rows.empty()) {
    return;
  }
  const auto is_new = [&](UeIndex index) {
    return std::none_of(ul_.begin(), ul_.end(),
                        [index](const UlCandidate& candidate) { return candidate.ue == index; });
  };
  const size_t n_ues = states_.size();
  // Those in a random access monitor the PDCCH, with DRX as well (TS 38.321 V17.15.0 5.7).
  for (const UeSchedState& state : states_) {
    const Ue& ue = at(state.ue.index);
    if (ue.awaits_new_tb && ue.service != Service::None) {
      add_ul_candidate(state.ue.index, false);
    }
  }
  for (size_t i = 0; i < n_ues; ++i) {
    const UeSchedState& state = states_[(slot_index(slot_) + i) % n_ues];
    const Ue& ue = at(state.ue.index);
    if (ue.service == Service::Full && ue.entity->ul_repeat() != 0 && state.is_active(slot_) &&
        is_new(state.ue.index)) {
      add_ul_candidate(state.ue.index, false);
    }
  }
  StaticVector<UeIndex, kMaxUe> order;
  policy_.rank_ul({states_.data(), n_ues}, slot_, order);
  for (const UeIndex index : order) {
    const Ue& ue = at(index);
    const bool is_served =
        ue.service == Service::Full || (ue.service == Service::RequestsOnly && ue.sr_pending);
    if (is_served && is_new(index)) {
      add_ul_candidate(index, false);
    }
  }
  if (mac_.ul_proactive_grant) {
    for (const UeSchedState& state : states_) {
      const Ue& ue = at(state.ue.index);
      if (ue.service == Service::Full && ue.last_ul_data && state.is_active(slot_) &&
          may_have_more(state) && is_new(state.ue.index)) {
        add_ul_candidate(state.ue.index, true);
      }
    }
  }
  for_each_ul_slot([this](SlotPoint ul_slot) { choose_ul(ul_slot); });
}

// Calls visit() once for every UL slot that somebody can get a grant for now.
template <class Visit>
void Scheduler::for_each_ul_slot(Visit visit) noexcept {
  StaticVector<SlotPoint, kMaxK1> done;
  for (size_t i = 0; i < ul_.size(); ++i) {
    const SlotPoint ul_slot = ul_[i].opportunity.ul_slot;
    if (std::find(done.begin(), done.end(), ul_slot) == done.end() && done.try_push_back(ul_slot)) {
      visit(ul_slot);
    }
  }
}

// A grant is best in the last DL slot that can give it. By then the results of the PUSCHs one
// period before are there and the buffer status is the latest one, no HARQ-ACK can be added to the
// UL slot any more, so that a UE alone gets the PUCCH band, too, and the UE does not lose the DL
// slots whose HARQ-ACK would have to go into the UL slot (PucchAllocator::find_ack()). Earlier ones
// are for what the PDCCH of the later slots has no room for.
void Scheduler::choose_ul(SlotPoint ul_slot) noexcept {
  const SlotTiming& timing = layout_.timing;
  const int32_t last_grant_lead = timing.ul_at(ul_slot).last_grant_lead;
  const uint8_t last_ack_lead = layout_.last_ack_lead[ul_slot.slot % timing.period_slots];
  // Whether a grant in the slot costs the UE no DL slot: DL comes first in a tick.
  const auto is_free = [&](int32_t lead) { return last_ack_lead == 0 || lead <= last_ack_lead; };
  uint32_t later = 0;
  uint32_t later_common = 0;  // For DCI 0_0 all are free: no HARQ-ACK of the UE is in the UL slot.
  const int32_t lead = slot_distance(ul_slot, slot_);
  for (int32_t i = lead - 1; i >= last_grant_lead; --i) {
    const bool can_grant = !timing.dl_at(ul_slot + -i).pusch_rows.empty();
    later += can_grant && is_free(i) ? 1U : 0U;
    later_common += can_grant ? 1U : 0U;
  }

  // The DCIs of the first UEs that fill the slot, or of as many as it can take. In the UE CORESET
  // the grants of a slot get half of the CCEs; the common search space has room for one DCI.
  size_t n_pusch = ul_grid_.pusch_in(ul_slot).size();
  size_t n_rb = 0;
  uint32_t needed_cces = 0;
  uint32_t half = 0;
  uint32_t n_common = 0;
  for (UlCandidate& candidate : ul_) {
    if (candidate.opportunity.ul_slot != ul_slot) {
      continue;
    }
    candidate.now = later == 0 || candidate.answers;
    if (candidate.proactive || n_rb >= layout_.cell.phy.carrier_n_rb || n_pusch >= phy::kMaxPusch) {
      continue;
    }
    candidate.holds = candidate.now;
    const Ue& ue = at(candidate.ue);
    n_rb += candidate.repeats ? ue.entity->ul_tb(*ue.entity->oldest_ul_repeat()).n_rb
                              : candidate.share.all;
    ++n_pusch;
    half = std::max(half, ue.n_cce / 2U);
    if (candidate.fallback) {
      ++n_common;
    } else {
      needed_cces += dci_level(ue, false);
    }
  }
  if (later == 0) {
    return;
  }
  auto surplus = static_cast<int32_t>(needed_cces) - static_cast<int32_t>(later * half);
  bool common_surplus = n_common > later_common;
  for (UlCandidate& candidate : ul_) {
    if (candidate.opportunity.ul_slot != ul_slot || candidate.proactive || candidate.now ||
        (candidate.fallback ? !common_surplus : surplus <= 0)) {
      continue;
    }
    const Ue& ue = at(candidate.ue);
    if (!candidate.fallback && !is_free(lead) &&
        (ue.entity->dl_repeat() != 0 || dl_demand(state_of(ue)).bytes != 0)) {
      continue;
    }
    candidate.now = candidate.holds = true;
    if (candidate.fallback) {
      common_surplus = false;
    } else {
      surplus -= dci_level(ue, false);
    }
  }
}

const RbMask& Scheduler::hold_ul_places() noexcept {
  uint32_t n_held = 0;
  for (UlCandidate& candidate : ul_) {
    if (!candidate.holds) {
      continue;
    }
    const Ue& ue = at(candidate.ue);
    const auto place = find_dci(ue, candidate.ue, candidate.fallback, held_);
    if (place && (n_held == 0 || n_held + place->aggregation_level <= ue.n_cce / 2U)) {
      candidate.held = place->prbs;
      held_ |= place->prbs;
      held_for_last_ |= candidate.opportunity.last ? place->prbs : RbMask{};
      n_held += place->aggregation_level;
    }
  }
  return held_for_last_;
}

// --- The grants ----------------------------------------------------------------------------------

void Scheduler::schedule_ul(phy::UlDciRequest& request) noexcept {
  for_each_ul_slot([&](SlotPoint ul_slot) { schedule_ul(ul_slot, request); });
}

// RBs of the PUSCHs one period before that have no result yet: their repetitions belong into the
// slot, but can be granted only later (2.2, rule 3).
uint32_t Scheduler::rbs_to_keep(SlotPoint ul_slot) const noexcept {
  const SlotPoint before = ul_slot + -int32_t{layout_.timing.period_slots};
  uint32_t n_rb = 0;
  for (const UeSchedState& state : states_) {
    const Ue& ue = at(state.ue.index);
    if (!ue.entity->awaits_pusch(before)) {
      continue;
    }
    for (uint8_t harq_id = 0; harq_id < kMaxHarq; ++harq_id) {
      const uint32_t idle = ue.entity->ul_free() | ue.entity->ul_repeat();
      if ((idle >> harq_id & 1U) == 0 && ue.pusch_slot[harq_id] == before) {
        n_rb += ue.entity->ul_tb(harq_id).n_rb;
      }
    }
  }
  return n_rb;
}

void Scheduler::schedule_ul(SlotPoint ul_slot, phy::UlDciRequest& request) noexcept {
  // Not every UE can have a PUSCH in the slot, whatever is free there: see UlGrid::pusch_free().
  const auto free_for = [&](const UlCandidate& candidate) {
    return ul_grid_.pusch_free(ul_slot, *at(candidate.ue).entity, slot_, !candidate.fallback);
  };
  const auto is_due = [&](const UlCandidate& candidate) {
    return candidate.now && candidate.opportunity.ul_slot == ul_slot &&
           free_for(candidate).count() != 0;
  };
  for (UlCandidate& candidate : ul_) {
    if (is_due(candidate) && candidate.repeats) {
      candidate.now = !repeat_ul(at(candidate.ue), candidate, request);
      candidate.repeats = false;  // no room: a new TB may fit
    }
  }
  // Only UEs whose DCI has a place share the RBs. What another one could not use would be lost for
  // those before it, and they are the ones with little urgent data.
  const size_t n_pusch = phy::kMaxPusch - ul_grid_.pusch_in(ul_slot).size();
  StaticVector<size_t, kMaxUe> turns;  // places in ul_
  StaticVector<Share, kMaxUe> shares;
  for (size_t i = 0; i < ul_.size() && turns.size() < n_pusch; ++i) {
    UlCandidate& candidate = ul_[i];
    const Ue& ue = at(candidate.ue);
    if (!is_due(candidate) || candidate.share.all == 0 || ue.entity->ul_free() == 0) {
      continue;
    }
    held_ = held_.without(candidate.held);
    const auto place = find_dci(ue, candidate.ue, candidate.fallback, held_);
    candidate.held = place ? place->prbs : RbMask{};
    held_ |= candidate.held;
    if (place) {
      turns.push_back(i);
      shares.push_back(candidate.share);
    }
  }
  if (turns.empty()) {
    return;
  }
  const UlCandidate& leader = ul_[turns[0]];
  const size_t free = free_for(leader).count();
  const size_t kept = leader.opportunity.last ? 0 : rbs_to_keep(ul_slot);
  // The answer to a random access does not wait for them.
  const size_t least = leader.answers ? leader.share.urgent : 0;
  share_out({shares.data(), shares.size()},
            std::max(free - std::min(free, kept), std::min(free, least)));

  uint32_t spare = 0;
  for (size_t i = 0; i < turns.size(); ++i) {
    spare += shares[i].given;
    const auto n_rb = static_cast<uint16_t>(std::min<uint32_t>(spare, shares[i].all));
    const UlCandidate& candidate = ul_[turns[i]];
    held_ = held_.without(candidate.held);
    if (n_rb != 0) {
      spare -= start_ul(at(candidate.ue), candidate, n_rb, request);
    }
  }
}

uint16_t Scheduler::start_ul(Ue& ue, const UlCandidate& candidate, uint16_t max_rb,
                             phy::UlDciRequest& request) noexcept {
  const SlotPoint ul_slot = candidate.opportunity.ul_slot;
  const uint32_t cb_left = ul_grid_.cb_left(ul_slot);
  const RbMask free = ul_grid_.pusch_free(ul_slot, *ue.entity, slot_, !candidate.fallback);
  const UlFormat format = ul_format(ue, candidate.ue, candidate.opportunity);
  const std::optional<RbRange> longest = place_up_to(free, max_rb, *format.field, 0);
  if (cb_left == 0 || !longest) {
    return 0;
  }
  const std::optional<PdcchPlace> place = find_dci(ue, candidate.ue, format.fallback, held_);
  if (!place) {
    return 0;
  }
  const uint8_t tpc = ue.link.pusch_tpc(ul_slot, ul_sharing());
  const uint8_t n_data_symbols = data_symbols(candidate.opportunity.alloc, format.additional_pos);
  uint8_t mcs = ue.link.ul_mcs(format.table, ul_slot);
  RbRange vrb = *longest;
  HarqTb tb = make_tb(tbs_, format.table, mcs, n_data_symbols, vrb.n_rb);
  while (tb.n_cb > cb_left) {  // the MCS first, then the RBs (2.4)
    if (mcs != 0) {
      --mcs;
    } else {
      --vrb.n_rb;
    }
    tb = make_tb(tbs_, format.table, mcs, n_data_symbols, vrb.n_rb);
  }
  const uint32_t free_processes = ue.entity->ul_free();
  // After a DCI that the UE has missed, the next one has the NDI that the UE knows. If its buffer
  // is not empty, for example with Msg3 in process 0, it takes that for a repetition (TS 38.321
  // V17.15.0 5.4.2.1). So such a process is the last choice.
  const uint32_t safe = free_processes & ue.ul_heard;
  const auto harq_id = static_cast<uint8_t>(std::countr_zero(safe != 0 ? safe : free_processes));
  const HarqTx tx = ue.entity->start_ul(harq_id, slot_, ul_slot, tb);
  ue.link.on_ul_sent(harq_id, true, format.table, mcs, vrb.n_rb, ul_slot);
  ue.ul.on_grant(harq_id, tb.size_bytes);
  const auto rest = static_cast<uint16_t>(~(1U << harq_id));
  ue.ul_heard = static_cast<uint16_t>(ue.ul_heard & rest);
  ue.ul_missed = static_cast<uint16_t>(ue.ul_missed & rest);
  ue.ul_missed_twice = static_cast<uint16_t>(ue.ul_missed_twice & rest);
  ue.sr_pending = ue.awaits_new_tb = false;
  ue.last_grant = slot_;
  if (!candidate.proactive) {
    state_of(ue).ul_avg_bps += average_weight_ * static_cast<float>(tb.size_bytes) * 8 * 2000;
  }
  const ModCod modcod = mcs_modcod(format.table, mcs);
  send_ul(ue, candidate, format, *place, vrb,
          {.mcs = mcs,
           .qam_order = modcod.qam_order,
           .code_rate_x10240 = modcod.code_rate_x10240,
           .n_rb = vrb.n_rb},
          tx, tpc, request);
  return vrb.n_rb;
}

bool Scheduler::repeat_ul(Ue& ue, const UlCandidate& candidate,
                          phy::UlDciRequest& request) noexcept {
  const SlotPoint ul_slot = candidate.opportunity.ul_slot;
  const RbMask free = ul_grid_.pusch_free(ul_slot, *ue.entity, slot_, !candidate.fallback);
  const UlFormat format = ul_format(ue, candidate.ue, candidate.opportunity);
  const uint8_t n_data_symbols = data_symbols(candidate.opportunity.alloc, format.additional_pos);
  const uint16_t longest = longest_run(free).n_rb;
  const auto sure_rbs = static_cast<uint16_t>(layout_.cell.phy.carrier_n_rb - 2 * kPucchBandRbs);
  held_ = held_.without(candidate.held);
  const std::optional<PdcchPlace> place = find_dci(ue, candidate.ue, format.fallback, held_);
  if (longest == 0 || !place) {
    return false;
  }
  const uint8_t oldest = *ue.entity->oldest_ul_repeat();
  uint32_t others = ue.entity->ul_repeat() & ~(1U << oldest);
  for (uint8_t harq_id = oldest;; others &= others - 1) {
    const HarqTb& tb = ue.entity->ul_tb(harq_id);
    if (tb.n_cb <= ul_grid_.cb_left(ul_slot)) {
      std::optional<RepeatShape> shape =
          repeat_shape(tbs_, tb, format.table, n_data_symbols, longest);
      // The RBs that the TB had may stay out of reach, for example because other UEs have PUCCH
      // now. A UE that was heard with the TB knows its size, so the repetition needs no code rate,
      // unless the UE has emptied its buffers since then because its timeAlignmentTimer has expired
      // (TS 38.321 V17.15.0 5.2). The other UE does not wait for more RBs than a slot surely has.
      // If L1 has found nothing, it has probably missed the DCI and has nothing to lose. If L1 has
      // not looked, it probably has the TB, and RLC UM would not send its data again.
      const auto has = [harq_id](uint16_t processes) {
        return (uint32_t{processes} >> harq_id & 1U) != 0;
      };
      const bool is_heard = has(ue.ul_heard);
      if (!shape && (is_heard ||
                     !repeat_shape(tbs_, tb, format.table, n_data_symbols, sure_rbs).has_value())) {
        if (!has(is_heard ? ue.ul_missed_twice : ue.ul_missed)) {
          shape =
              repeat_without_rate(tb, format.table, n_data_symbols, longest, RepeatUse::Combined);
        } else {
          is_heard ? ue.entity->release_ul(harq_id) : ue.entity->release_unheard_ul(harq_id);
          ue.ul.on_done(harq_id);
        }
      }
      if (const auto vrb = shape ? place_rbs(free, shape->n_rb, *format.field, 0) : std::nullopt) {
        const uint8_t tpc = ue.link.pusch_tpc(ul_slot, ul_sharing());
        const HarqTx tx = ue.entity->repeat_ul(harq_id, slot_, ul_slot);
        const bool has_rate = shape->mcs <= max_mcs(format.table);
        ue.link.on_ul_sent(harq_id, false, has_rate ? format.table : tb.mcs_table,
                           has_rate ? shape->mcs : tb.mcs, shape->n_rb, ul_slot);
        send_ul(ue, candidate, format, *place, *vrb, *shape, tx, tpc, request);
        return true;
      }
    }
    if (others == 0) {
      return false;
    }
    harq_id = static_cast<uint8_t>(std::countr_zero(others));
  }
}

void Scheduler::send_ul(Ue& ue, const UlCandidate& candidate, const UlFormat& format,
                        const PdcchPlace& place, RbRange vrb, const RepeatShape& shape,
                        const HarqTx& tx, uint8_t tpc, phy::UlDciRequest& request) noexcept {
  const UeL2Config& config = *state_of(ue).config;
  const UlOpportunity& opportunity = candidate.opportunity;
  const MaybeDci dci =
      format.fallback
          ? pack_0_0(ue.dci.css, {.rb = vrb,
                                  .time_alloc = opportunity.field_0_0,
                                  .mcs = shape.mcs,
                                  .ndi = tx.ndi,
                                  .rv = tx.rv,
                                  .harq_id = tx.harq_id,
                                  .tpc = tpc})
          : pack_0_1(ue.dci.dci_0_1, {.rb = vrb,
                                      .time_alloc = opportunity.field_0_1,
                                      .mcs = shape.mcs,
                                      .ndi = tx.ndi,
                                      .rv = tx.rv,
                                      .harq_id = tx.harq_id,
                                      .dai = pucch_.ul_dai(candidate.ue, opportunity.ul_slot),
                                      .tpc = tpc,
                                      .antenna_ports = kUlAntennaPorts,
                                      .n_scid = 0});
  GSTACK_ASSERT(dci && "DCI field out of range");
  const Rnti rnti = ue.entity->rnti();
  pdcch_.add(slot_, place, rnti, *dci, request.pdcch);
  ue.pusch_slot[tx.harq_id] = opportunity.ul_slot;

  const HarqTb& tb = ue.entity->ul_tb(tx.harq_id);
  const phy::ConfigRequest& phy = layout_.cell.phy;
  PuschGrant grant{};
  grant.rank = candidate.repeats ? PuschGrant::Rank::Repetition : PuschGrant::Rank::NewData;
  grant.entity = ue.entity;
  grant.granted_in = slot_;
  grant.has_dai = !format.fallback;
  grant.n_cb = tb.n_cb;
  phy::PuschPdu& pdu = grant.pdu;
  pdu.rnti = rnti;
  pdu.harq_id = tx.harq_id;
  // A repetition without a code rate may be the first PUSCH of the TB that L1 looks at. As a new
  // one L1 would calculate its size, which it cannot. Otherwise it opens a record all the same,
  // with the size in the PDU (phy.md 2.3, 6.1).
  pdu.new_data = tx.new_data && shape.mcs <= max_mcs(format.table);
  pdu.bwp_start_crb = phy.offset_to_carrier;
  pdu.bwp_size = phy.carrier_n_rb;
  pdu.mcs_index = shape.mcs;
  pdu.mcs_table = format.table == McsTable::Qam64 ? phy::kMcsTable64Qam : phy::kMcsTable256Qam;
  pdu.qam_order = shape.qam_order;
  pdu.rv = tx.rv;
  pdu.code_rate_x10240 = shape.code_rate_x10240;
  pdu.tb_size_bytes = tb.size_bytes;
  pdu.ldpc_base_graph = tb.ldpc_base_graph;
  // TS 38.211 V17.11.0 6.3.1.1, 6.4.1.1.1.1: the DMRS keep the identity of the UE with DCI 0_0
  pdu.data_scrambling_id = format.fallback ? phy.phys_cell_id : config.pusch.data_scrambling_id;
  pdu.dmrs_symbol_mask = dmrs_symbols(opportunity.alloc, format.additional_pos);
  pdu.dmrs_type = phy::kDmrsType1;
  pdu.dmrs_scrambling_id = ue.is_bare ? phy.phys_cell_id : config.pusch.dmrs_scrambling_id;
  pdu.n_cdm_groups_no_data = 2;
  pdu.dmrs_ports = 1;
  pdu.freq = {
      .type = phy::kFreqAllocRange, .start_vrb = vrb.start, .n_vrb = vrb.n_rb, .vrb_bitmap = {}};
  pdu.start_symbol = opportunity.alloc.start_symbol;
  pdu.n_symbols = opportunity.alloc.n_symbols;
  ul_grid_.add_pusch(opportunity.ul_slot, grant);
}

}  // namespace gstack::ran
