#include "ran/mac/sched/grid/ul_grid.h"

#include <algorithm>

namespace gstack::ran {

// --- Slots -------------------------------------------------------------------------------------

void UlGrid::clear(Slot& slot) noexcept {
  slot.pusch = {};
  slot.shifts = {};
  slot.users = {};
  slot.n_cb = 0;
  slot.grants.clear();
  slot.common_acks.clear();
  slot.acks = 0;
}

bool UlGrid::advance(SlotPoint slot) noexcept {
  const bool next = started_ && slot_distance(slot, now_) == 1;
  started_ = true;
  now_ = slot;
  for (size_t i = next ? kGridSlots - 1 : 0; i < kGridSlots; ++i) {
    clear(slots_[grid_place(slot + static_cast<int32_t>(i))]);
  }
  return !next;
}

const UlGrid::Slot& UlGrid::at(SlotPoint slot) const noexcept {
  const int32_t ahead = slot_distance(slot, now_);
  GSTACK_ASSERT(ahead >= 0 && ahead < static_cast<int32_t>(kGridSlots) &&
                "slot is not in the grid");
  return slots_[grid_place(slot)];
}
UlGrid::Slot& UlGrid::at(SlotPoint slot) noexcept {
  const int32_t ahead = slot_distance(slot, now_);
  GSTACK_ASSERT(ahead >= 0 && ahead < static_cast<int32_t>(kGridSlots) &&
                "slot is not in the grid");
  return slots_[grid_place(slot)];
}

// --- PUSCH -------------------------------------------------------------------------------------

RbMask UlGrid::pusch_free(SlotPoint ul_slot, const HarqEntity& entity, SlotPoint dl_slot,
                          bool has_ul_dai) const noexcept {
  const Slot& slot = at(ul_slot);
  const HarqOwner owner = entity.owner();
  const uint32_t own = owner.kind == HarqOwner::Kind::Ue ? uint32_t{1} << owner.index : 0;
  if (slot.grants.full() || pusch_of(ul_slot, entity) != nullptr ||
      (slot.users.csi_in_doubt & own) != 0 || has_common_ack(ul_slot, entity) ||
      (!has_ul_dai && has_ack(ul_slot, entity))) {
    return {};
  }
  const uint8_t last_ack_lead = layout_.last_ack_lead[ul_slot.slot % layout_.timing.period_slots];
  const bool settled = last_ack_lead == 0 || slot_distance(ul_slot, dl_slot) <= last_ack_lead;
  const bool band_is_free = settled && (slot.users.ues & ~own) == 0 && slot.users.others == 0;

  size_t first = band_is_free ? 0 : kPucchBandRbs;
  const size_t end = layout_.cell.phy.carrier_n_rb - (band_is_free ? 0U : kPucchBandRbs);
  if (ul_slot.slot == layout_.prach.slot) {
    first = size_t{layout_.prach.rb.start} + layout_.prach.rb.n_rb;
  }
  return RbMask::range(first, end - first).without(slot.pusch);
}

uint32_t UlGrid::cb_left(SlotPoint ul_slot) const noexcept { return max_cb_ - at(ul_slot).n_cb; }

void UlGrid::add_pusch(SlotPoint ul_slot, const PuschGrant& grant) noexcept {
  const phy::FreqAlloc& freq = grant.pdu.freq;
  GSTACK_ASSERT(freq.type == phy::kFreqAllocRange && freq.n_vrb != 0 && !grant.pdu.freq_hopping);
  const RbMask prbs = RbMask::range(freq.start_vrb, freq.n_vrb);
  GSTACK_ASSERT(
      prbs.without(pusch_free(ul_slot, *grant.entity, grant.granted_in, grant.has_dai)).empty() &&
      "RBs are not free");
  GSTACK_ASSERT(grant.n_cb <= cb_left(ul_slot));
  Slot& slot = at(ul_slot);
  slot.pusch |= prbs;
  slot.n_cb += grant.n_cb;
  slot.grants.push_back(grant);
  PuschGrant& added = slot.grants[slot.grants.size() - 1];
  added.life = grant.entity->life();
  added.ul_seq = grant.entity->ul_seq(grant.pdu.harq_id);
}

const PuschGrant* UlGrid::pusch_of(SlotPoint ul_slot, const HarqEntity& entity) const noexcept {
  for (const PuschGrant& grant : at(ul_slot).grants) {
    if (grant.entity == &entity && grant.life == entity.life()) {
      return &grant;
    }
  }
  return nullptr;
}

std::span<const PuschGrant> UlGrid::pusch_in(SlotPoint ul_slot) const noexcept {
  const auto& grants = at(ul_slot).grants;
  return {grants.data(), grants.size()};
}

// --- PUCCH -------------------------------------------------------------------------------------

size_t UlGrid::band_row(size_t rb) const noexcept {
  const size_t upper = size_t{layout_.cell.phy.carrier_n_rb} - kPucchBandRbs;
  GSTACK_ASSERT((rb < kPucchBandRbs || (rb >= upper && rb < upper + kPucchBandRbs)) &&
                "PUCCH outside of its band");
  return rb < kPucchBandRbs ? rb : rb - upper + kPucchBandRbs;
}

// Calls visit(rb, symbol) for every RB of the PUCCH until it returns false.
template <class Visit>
bool UlGrid::for_each_rb(const PucchShape& shape, Visit visit) const noexcept {
  for (size_t i = 0; i < shape.n_symbols; ++i) {
    const size_t first = i == 0 ? shape.first_hop_rb : shape.second_hop_rb;
    for (size_t rb = first; rb < first + shape.n_rb; ++rb) {
      if (!visit(rb, shape.start_symbol + i)) {
        return false;
      }
    }
  }
  return true;
}

bool UlGrid::is_pucch_free(SlotPoint ul_slot, const PucchShape& shape) const noexcept {
  const Slot& slot = at(ul_slot);
  return for_each_rb(shape, [&](size_t rb, size_t symbol) {
    return !slot.pusch.test(rb) && (slot.shifts[band_row(rb)][symbol] & shape.shifts) == 0;
  });
}

void UlGrid::add_ack(SlotPoint ul_slot, const HarqEntity& entity) noexcept {
  const HarqOwner owner = entity.owner();
  GSTACK_ASSERT(owner.kind == HarqOwner::Kind::Ue);
  Slot& slot = at(ul_slot);
  slot.acks |= uint32_t{1} << owner.index;
  slot.ack_life[owner.index] = entity.life();
}

bool UlGrid::has_ack(SlotPoint ul_slot, const HarqEntity& entity) const noexcept {
  const HarqOwner owner = entity.owner();
  const Slot& slot = at(ul_slot);
  return owner.kind == HarqOwner::Kind::Ue && (slot.acks >> owner.index & 1U) != 0 &&
         slot.ack_life[owner.index] == entity.life();
}

bool UlGrid::has_pusch_in_band(SlotPoint ul_slot) const noexcept {
  const RbMask& pusch = at(ul_slot).pusch;
  const size_t upper = size_t{layout_.cell.phy.carrier_n_rb} - kPucchBandRbs;
  const RbMask inner = RbMask::range(kPucchBandRbs, upper - kPucchBandRbs);
  return !pusch.without(inner).empty();
}

void UlGrid::add_common_ack(SlotPoint ul_slot, const HarqEntity& entity, uint8_t harq_id) noexcept {
  at(ul_slot).common_acks.push_back({.entity = &entity,
                                     .life = entity.life(),
                                     .dl_seq = entity.dl_seq(harq_id),
                                     .harq_id = harq_id});
}

bool UlGrid::has_common_ack(SlotPoint ul_slot, const HarqEntity& entity) const noexcept {
  const auto& acks = at(ul_slot).common_acks;
  return std::any_of(acks.begin(), acks.end(), [&](const CommonAck& ack) {
    return ack.entity == &entity && ack.life == entity.life() &&
           ack.dl_seq == entity.dl_seq(ack.harq_id);
  });
}

void UlGrid::add_pucch(SlotPoint ul_slot, const PucchShape& shape) noexcept {
  GSTACK_ASSERT(is_pucch_free(ul_slot, shape) && "PUCCH resource is not free");
  Slot& slot = at(ul_slot);
  for_each_rb(shape, [&](size_t rb, size_t symbol) {
    slot.shifts[band_row(rb)][symbol] |= shape.shifts;
    return true;
  });
}

void UlGrid::remove_pucch(SlotPoint ul_slot, const PucchShape& shape) noexcept {
  Slot& slot = at(ul_slot);
  for_each_rb(shape, [&](size_t rb, size_t symbol) {
    slot.shifts[band_row(rb)][symbol] &= static_cast<uint16_t>(~shape.shifts);
    return true;
  });
}

// --- Order of the UL grants --------------------------------------------------------------------

std::optional<UlOpportunity> next_ul_slot(const CellLayout& layout, const HarqEntity& entity,
                                          SlotPoint dl_slot, const UeL2Config* ue,
                                          uint64_t ul_slots) noexcept {
  if (entity.last_grant_slot() == dl_slot) {
    return std::nullopt;
  }
  const std::optional<SlotPoint> granted = entity.ul_slot_ahead(dl_slot);
  uint8_t row = kNoRow;
  for (const uint8_t candidate : layout.timing.dl_at(dl_slot).pusch_rows) {
    const TimeAlloc& alloc = layout.cell.pusch_alloc[candidate];
    const SlotPoint ul_slot = dl_slot + alloc.k;
    if ((ul_slots >> grid_place(ul_slot) & 1U) == 0 ||
        (granted && slot_distance(ul_slot, *granted) <= 0)) {
      continue;
    }
    if (row == kNoRow || alloc.k < layout.cell.pusch_alloc[row].k) {
      row = candidate;
    }
  }
  if (row == kNoRow) {
    return std::nullopt;
  }
  const TimeAlloc& alloc = layout.cell.pusch_alloc[row];
  const SlotPoint ul_slot = dl_slot + alloc.k;
  const bool last = layout.timing.ul_at(ul_slot).last_grant_lead == alloc.k;
  if (!last && entity.awaits_pusch(ul_slot + -int32_t{layout.timing.period_slots})) {
    return std::nullopt;
  }
  return UlOpportunity{
      .ul_slot = ul_slot,
      .alloc = alloc,
      .field_0_0 = row,
      .field_0_1 = ue == nullptr ? kNoRow : find_time_alloc(ue->pusch.alloc, alloc),
      .last = last};
}

}  // namespace gstack::ran
