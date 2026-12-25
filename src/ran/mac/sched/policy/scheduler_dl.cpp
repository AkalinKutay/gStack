#include <algorithm>
#include <bit>

#include "ran/mac/dci/dci.h"
#include "ran/mac/pdu/dl_pdu.h"
#include "ran/mac/sched/policy/scheduler.h"

namespace gstack::ran {
namespace {

// TS 38.212 V17.13.0 Table 7.3.1.2.2-1: 2 CDM groups without data, port 1000
constexpr uint8_t kDlAntennaPorts = 3;

// The limited buffer of the rate matching depends on the layers and the MCS table that RRC gives;
// up to this size it changes nothing (2.4).
constexpr uint32_t kMaxBareTbBytes = 2976 / 8;

}  // namespace

// What a DCI format decides on, for a UE in the present slot.
struct Scheduler::DlFormat {
  bool fallback = false;
  McsTable table{};
  uint8_t additional_pos = 0;
  RbMask rbs;          // that it can address
  uint16_t first = 0;  // PRB of its RB 0
  const FreqField* field = nullptr;
};

Scheduler::DlFormat Scheduler::dl_format(const Ue& ue) const noexcept {
  const UeSchedState& state = states_[ue.place];
  if (state.fallback_only || ue.is_bare || !ue.same_pdsch_rows) {
    return {.fallback = true,
            .table = McsTable::Qam64,
            .additional_pos = kFallbackAdditionalPos,
            .rbs = layout_.coreset0,
            .first = layout_.cell.coreset0_start_rb,
            .field = &ue.dci.css.dl};
  }
  return {.fallback = false,
          .table = state.config->pdsch.mcs_table,
          .additional_pos = state.config->pdsch.dmrs_additional_pos,
          .rbs = layout_.carrier,
          .first = 0,
          .field = &ue.dci.dci_1_1.freq};
}

std::optional<Scheduler::DlPlaces> Scheduler::find_dl_places(const Ue& ue, UeIndex index,
                                                             bool fallback) const noexcept {
  const auto is_for_acks = [&](const std::optional<AckPlace>& place) {
    return place && !(has_only_0_0(ue, index) && is_for_0_0(ue, place->ul_slot));
  };
  std::optional<AckPlace> ack;
  if (!ue.is_bare) {
    ack = pucch_.find_ack(index, slot_);
    if (!is_for_acks(ack)) {
      return std::nullopt;
    }
  }
  const std::optional<PdcchPlace> pdcch = find_dci(ue, index, fallback, held_);
  if (!pdcch) {
    return std::nullopt;
  }
  if (ue.is_bare) {
    ack = pucch_.find_common_ack(slot_, pdcch->first_cce);
    // Without pdsch-HARQ-ACK-Codebook the UE has one bit (TS 38.213 V17.14.0 9.2.1).
    if (!is_for_acks(ack) || pucch_.has_common_ack(index, ack->ul_slot)) {
      return std::nullopt;
    }
  }
  return DlPlaces{.ack = *ack, .pdcch = *pdcch};
}

void Scheduler::schedule_dl(phy::DlSlotRequest& request, DlTbs& tbs) noexcept {
  const PdschTime time = pdsch_time(layout_, slot_);
  if (time.field_1_0 == kNoRow) {
    return;
  }
  // Every UE has its turn to be the first with a repetition.
  const size_t n_ues = states_.size();
  const bool has_csi_rs = !layout_.csi_rs_in(slot_).empty();
  for (size_t i = 0; i < n_ues; ++i) {
    const UeIndex index = states_[(slot_index(slot_) + i) % n_ues].ue.index;
    Ue& ue = at(index);
    // A UE that cannot send a HARQ-ACK before it has its command gets that first.
    const bool command_first =
        ue.timing.is_owed() && !ue.timing.carrier() && ue.entity->dl_free() != 0;
    if (ue.entity->dl_repeat() != 0 && !command_first && ue.service == Service::Full &&
        !(ue.is_bare && has_csi_rs) && state_of(ue).is_active(slot_)) {
      repeat_dl(ue, index, time.alloc, request, tbs);
    }
  }

  StaticVector<UeIndex, kMaxUe> order;
  policy_.rank_dl({states_.data(), n_ues}, slot_, order);
  // A Timing Advance Command goes out without data, too, behind the queues that wait.
  for (const UeSchedState& state : states_) {
    if (at(state.ue.index).timing.due(slot_) && state.is_active(slot_) &&
        std::find(order.begin(), order.end(), state.ue.index) == order.end()) {
      order.push_back(state.ue.index);
    }
  }

  StaticVector<UeIndex, kMaxUe> turns;
  StaticVector<Share, kMaxUe> shares;
  for (const UeIndex index : order) {
    const Ue& ue = at(index);
    if (ue.service != Service::Full || ue.entity->dl_free() == 0 || (ue.is_bare && has_csi_rs)) {
      continue;
    }
    const Demand demand = dl_demand(state_of(ue));
    const uint32_t ce_bytes =
        ue.timing.due(slot_) ? static_cast<uint32_t>(kTimingAdvanceCeBytes) : 0;
    const DlFormat format = dl_format(ue);
    const uint8_t n_data_symbols = data_symbols(time.alloc, format.additional_pos);
    const uint8_t mcs = ue.link.dl_mcs(format.table);
    const auto fewest = [&](uint32_t bytes) {
      return prbs_for(tbs_, format.table, mcs, n_data_symbols, bytes);
    };
    const int most = ue.is_bare ? std::max(1, fewest(kMaxBareTbBytes + 1) - 1) : UINT16_MAX;
    const auto rbs = [&](uint32_t bytes) {
      return bytes == 0 ? uint16_t{0}
                        : static_cast<uint16_t>(std::min<int>(most, fewest(bytes + ce_bytes)));
    };
    const uint32_t urgent = demand.urgent_bytes == 0 && ce_bytes != 0 ? 1 : demand.urgent_bytes;
    turns.push_back(index);
    shares.push_back(
        {.urgent = rbs(urgent), .all = rbs(std::max(demand.bytes, urgent)), .given = 0});
  }
  const size_t n_pdsch = phy::kMaxPdsch - request.dl_tti.pdsch.size();
  const std::span<Share> first(shares.data(), std::min(shares.size(), n_pdsch));
  share_out(first, dl_grid_.pdsch_free(slot_, time.alloc).count());

  // What a UE does not get, for want of a DCI or of RBs in a row, the next ones have.
  uint32_t spare = 0;
  for (size_t i = 0; i < turns.size(); ++i) {
    spare += shares[i].given;
    const auto n_rb = static_cast<uint16_t>(std::min<uint32_t>(spare, shares[i].all));
    if (n_rb != 0) {
      spare -= start_dl(at(turns[i]), turns[i], time.alloc, n_rb, request, tbs);
    }
  }
}

uint16_t Scheduler::start_dl(Ue& ue, UeIndex index, const TimeAlloc& alloc, uint16_t max_rb,
                             phy::DlSlotRequest& request, DlTbs& tbs) noexcept {
  const DlFormat format = dl_format(ue);
  const RbMask free = dl_grid_.pdsch_free(slot_, alloc) & format.rbs;
  const std::optional<RbRange> vrb = place_up_to(free, max_rb, *format.field, format.first);
  if (!vrb) {
    return 0;
  }
  const std::optional<DlPlaces> places = find_dl_places(ue, index, format.fallback);
  if (!places) {
    return 0;
  }
  const uint8_t n_data_symbols = data_symbols(alloc, format.additional_pos);
  const RbRange prbs{static_cast<uint16_t>(format.first + vrb->start), vrb->n_rb};
  const uint32_t n_res =
      12U * n_data_symbols * vrb->n_rb -
      reserved_res(layout_.csi_rs_in(slot_), alloc, prbs, layout_.cell.phy.offset_to_carrier);
  uint8_t mcs = ue.link.dl_mcs(format.table);
  while (mcs != 0 && !is_decodable(tbs_.bytes(format.table, mcs, n_data_symbols, vrb->n_rb), n_res,
                                   mcs_modcod(format.table, mcs).qam_order)) {
    --mcs;
  }
  const HarqTb tb = make_tb(tbs_, format.table, mcs, n_data_symbols, vrb->n_rb);
  const auto harq_id = static_cast<uint8_t>(std::countr_zero(ue.entity->dl_free()));
  const HarqTx tx = ue.entity->start_dl(harq_id, slot_, tb);
  ue.link.on_dl_sent(harq_id, format.table, mcs);
  ue.dl_given_up = static_cast<uint16_t>(ue.dl_given_up & ~(1U << harq_id));
  const std::optional<uint8_t> t_a = ue.timing.due(slot_);
  if (t_a) {
    ue.timing.on_sent(slot_, harq_id);
  }
  // bits in a slot of 0.5 ms
  state_of(ue).dl_avg_bps += average_weight_ * static_cast<float>(tb.size_bytes) * 8 * 2000;
  const ModCod modcod = mcs_modcod(format.table, mcs);
  send_dl(ue, index, format, *places, alloc, *vrb,
          {.mcs = mcs,
           .qam_order = modcod.qam_order,
           .code_rate_x10240 = modcod.code_rate_x10240,
           .n_rb = vrb->n_rb},
          tx, t_a, request, tbs);
  return vrb->n_rb;
}

void Scheduler::repeat_dl(Ue& ue, UeIndex index, const TimeAlloc& longest,
                          phy::DlSlotRequest& request, DlTbs& tbs) noexcept {
  const DlFormat format = dl_format(ue);
  const std::optional<DlPlaces> places = find_dl_places(ue, index, format.fallback);
  if (!places) {
    return;
  }
  const std::optional<uint8_t> command = ue.timing.is_owed() ? ue.timing.carrier() : std::nullopt;
  const uint8_t first = command && (ue.entity->dl_repeat() >> *command & 1) != 0
                            ? *command
                            : *ue.entity->oldest_dl_repeat();
  uint32_t others = ue.entity->dl_repeat() & ~(1U << first);
  for (uint8_t harq_id = first;; others &= others - 1) {
    const HarqTb& tb = ue.entity->dl_tb(harq_id);
    std::optional<RepeatShape> shape;
    std::optional<RbRange> vrb;
    TimeAlloc alloc{};
    bool can_wait = false;  // there are slots where the TB fits as it was
    const auto try_shape = [&](const std::optional<RepeatShape>& found, const RbMask& free,
                               const TimeAlloc& in) {
      if (!vrb && found) {
        vrb = place_rbs(free, found->n_rb, *format.field, format.first);
        shape = found;
        alloc = in;
      }
    };
    // To a UE that has missed the DCIs before, the repetition is an initial transmission. Then the
    // code rate may be too high, by the REs that CSI-RS take or, in the table of the fallback, in
    // every slot.
    const auto is_dense = [&](uint8_t n_data_symbols, uint32_t n_reserved) {
      const uint32_t n_res = 12U * n_data_symbols * vrb->n_rb - n_reserved;
      return !ue.entity->is_dl_dci_proven(harq_id) &&
             !is_decodable(tb.size_bytes, n_res, shape->qam_order);
    };
    for (const TimeAlloc& row : layout_.cell.pdsch_alloc) {
      const uint8_t n_data_symbols = data_symbols(row, format.additional_pos);
      can_wait |= tb.mcs_table == format.table && tb.n_data_symbols == n_data_symbols &&
                  tb.n_rb <= format.rbs.count();
      if (!vrb && row.start_symbol + row.n_symbols <= longest.start_symbol + longest.n_symbols) {
        const RbMask free = dl_grid_.pdsch_free(slot_, row) & format.rbs;
        try_shape(repeat_shape(tbs_, tb, format.table, n_data_symbols, longest_run(free).n_rb),
                  free, row);
        if (vrb) {
          const RbRange prbs{static_cast<uint16_t>(format.first + vrb->start), vrb->n_rb};
          const uint32_t n_reserved = reserved_res(layout_.csi_rs_in(slot_), alloc, prbs,
                                                   layout_.cell.phy.offset_to_carrier);
          if (is_dense(n_data_symbols, n_reserved)) {
            can_wait |= !is_dense(n_data_symbols, 0);  // for a slot without CSI-RS
            vrb.reset();
          }
        }
      }
    }
    // The DCI format has changed. A UE that has had the DCI of the TB knows its size; one that may
    // have missed it does not, so the TB rather waits for the end of the fallback. But RRC, which
    // ends it, needs a process, and so does a Timing Advance Command: if all are taken, one TB is
    // given up. For that the UE must have its NDI, so it is sent until there are answers enough, on
    // PUCCH.
    const auto without_rate = [&](RepeatUse use) {
      const RbMask free = dl_grid_.pdsch_free(slot_, longest) & format.rbs;
      try_shape(repeat_without_rate(tb, format.table, data_symbols(longest, format.additional_pos),
                                    longest_run(free).n_rb, use),
                free, longest);
    };
    const uint32_t bit = 1U << harq_id;
    if (!vrb && !can_wait && (ue.entity->is_dl_dci_proven(harq_id) || !format.fallback)) {
      without_rate(RepeatUse::Alone);
    }
    if (!vrb && !can_wait && format.fallback && ue.entity->dl_free() == 0 &&
        (ue.dl_given_up & ~bit) == 0 &&
        (ue.timing.due(slot_) || dl_demand(state_of(ue)).first == TrafficClass::Signalling)) {
      without_rate(RepeatUse::Answer);
      if (vrb) {
        ue.dl_given_up = static_cast<uint16_t>(bit);
      }
    }
    if (vrb) {
      send_dl(ue, index, format, *places, alloc, *vrb, *shape, ue.entity->repeat_dl(harq_id, slot_),
              std::nullopt, request, tbs);
      return;
    }
    if (others == 0) {
      return;
    }
    harq_id = static_cast<uint8_t>(std::countr_zero(others));
  }
}

void Scheduler::send_dl(Ue& ue, UeIndex index, const DlFormat& format, const DlPlaces& places,
                        const TimeAlloc& alloc, RbRange vrb, const RepeatShape& shape,
                        const HarqTx& tx, std::optional<uint8_t> t_a, phy::DlSlotRequest& request,
                        DlTbs& tbs) noexcept {
  const UeL2Config& config = *state_of(ue).config;
  const AckPlace& ack = places.ack;
  const uint8_t tpc = ue.link.pucch_tpc(ack.ul_slot);
  const MaybeDci dci =
      format.fallback
          ? pack_1_0(ue.dci.css,
                     {.pdsch = {.rb = vrb,
                                .time_alloc = find_time_alloc(layout_.cell.pdsch_alloc, alloc),
                                .vrb_interleaved = false,
                                .mcs = shape.mcs},
                      .ndi = tx.ndi,
                      .rv = tx.rv,
                      .harq_id = tx.harq_id,
                      .dai = ack.dai,
                      .tpc = tpc,
                      .pucch_resource = ack.pucch_resource,
                      .harq_timing = ack.harq_timing})
          : pack_1_1(ue.dci.dci_1_1, {.rb = vrb,
                                      .time_alloc = find_time_alloc(config.pdsch.alloc, alloc),
                                      .mcs = shape.mcs,
                                      .ndi = tx.ndi,
                                      .rv = tx.rv,
                                      .harq_id = tx.harq_id,
                                      .dai = ack.dai,
                                      .tpc = tpc,
                                      .pucch_resource = ack.pucch_resource,
                                      .harq_timing = ack.harq_timing,
                                      .antenna_ports = kDlAntennaPorts,
                                      .n_scid = 0});
  GSTACK_ASSERT(dci && "DCI field out of range");
  const Rnti rnti = ue.entity->rnti();
  pdcch_.add(slot_, places.pdcch, rnti, *dci, request.dl_tti.pdcch);
  dl_grid_.add_pdsch(slot_,
                     {.vrb = vrb,
                      .vrb_context = format.fallback ? phy::kVrbCss : phy::kVrbDedicated,
                      .interleaved = false},
                     alloc);
  if (ue.is_bare) {
    pucch_.add_common_ack(*ue.entity, ack, tx.harq_id);
  } else {
    pucch_.add_ack(index, ack, tx.harq_id);
  }

  const HarqTb& tb = ue.entity->dl_tb(tx.harq_id);
  const phy::ConfigRequest& phy = layout_.cell.phy;
  phy::PdschPdu pdu{};
  pdu.rnti = rnti;
  pdu.pdu_index = static_cast<uint16_t>(request.dl_tti.pdsch.size());
  pdu.new_data = tx.new_data;
  pdu.bwp_start_crb = phy.offset_to_carrier;
  pdu.bwp_size = phy.carrier_n_rb;
  pdu.mcs_index = shape.mcs;
  pdu.mcs_table = format.table == McsTable::Qam64 ? phy::kMcsTable64Qam : phy::kMcsTable256Qam;
  pdu.qam_order = shape.qam_order;
  pdu.code_rate_x10240 = shape.code_rate_x10240;
  pdu.rv = tx.rv;
  pdu.tb_size_bytes = tb.size_bytes;
  pdu.tb_scaling = phy::kTbScaling1;
  pdu.ldpc_base_graph = tb.ldpc_base_graph;
  pdu.tbs_lbrm_bytes = ue.tbs_lbrm_bytes;
  // TS 38.211 V17.11.0 7.3.1.1, 7.4.1.1.1: the DMRS keep the identity of the UE with DCI 1_0
  pdu.data_scrambling_id = format.fallback ? phy.phys_cell_id : config.pdsch.data_scrambling_id;
  pdu.n_layers = 1;
  pdu.ref_point = phy::kRefPointCrb0;
  pdu.dmrs_symbol_mask = dmrs_symbols(alloc, format.additional_pos);
  pdu.dmrs_type = phy::kDmrsType1;
  pdu.dmrs_scrambling_id = ue.is_bare ? phy.phys_cell_id : config.pdsch.dmrs_scrambling_id;
  pdu.n_cdm_groups_no_data = 2;
  pdu.dmrs_ports = 1;
  pdu.freq = {
      .type = phy::kFreqAllocRange, .start_vrb = vrb.start, .n_vrb = vrb.n_rb, .vrb_bitmap = {}};
  pdu.vrb_bundle_size = 2;
  pdu.vrb_context = format.fallback ? phy::kVrbCss : phy::kVrbDedicated;
  pdu.coreset_start_prb = layout_.cell.coreset0_start_rb;
  pdu.n_bwp_init_rb = layout_.cell.coreset0_n_rb;
  pdu.start_symbol = alloc.start_symbol;
  pdu.n_symbols = alloc.n_symbols;
  pdu.rate_match_ssb = true;
  for (const phy::ReservedRe& reserved : layout_.csi_rs_in(slot_)) {
    pdu.reserved.push_back(reserved);
  }
  request.dl_tti.pdsch.push_back(pdu);
  tbs.push_back({.ue = index,
                 .harq_id = tx.harq_id,
                 .new_data = tx.new_data,
                 .pdu_index = pdu.pdu_index,
                 .bytes = tb.size_bytes,
                 .t_a = t_a});
}

}  // namespace gstack::ran
