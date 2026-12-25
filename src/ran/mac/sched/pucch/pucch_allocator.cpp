#include "ran/mac/sched/pucch/pucch_allocator.h"

#include <algorithm>
#include <bit>

namespace gstack::ran {
namespace {

constexpr uint8_t kSrBits = 1;    // one SR resource
constexpr uint16_t kCqiBits = 4;  // wideband CQI of one port, TS 38.212 V17.13.0 6.3.1.1.2

constexpr uint32_t bit_of(size_t ue) noexcept { return uint32_t{1} << ue; }

PucchShape shape_of(const PucchResource& resource, uint16_t shifts) noexcept {
  return {.first_hop_rb = resource.start_rb,
          .second_hop_rb = resource.second_hop_rb,
          .n_rb = resource.format == 2 ? resource.n_rb : uint8_t{1},
          .start_symbol = resource.start_symbol,
          .n_symbols = resource.n_symbols,
          .shifts = shifts};
}

const PucchResource& resource_of(const PucchConfig& pucch, uint8_t id) noexcept {
  const auto* const found =
      std::find_if(pucch.resources.begin(), pucch.resources.end(),
                   [id](const PucchResource& resource) { return resource.id == id; });
  GSTACK_ASSERT(found != pucch.resources.end() && "no such PUCCH resource");
  return *found;
}

phy::PucchPdu pdu_of(const PucchShape& shape) noexcept {
  phy::PucchPdu pdu{};
  pdu.start_prb = shape.first_hop_rb;
  pdu.n_rb = shape.n_rb;
  pdu.start_symbol = shape.start_symbol;
  pdu.n_symbols = shape.n_symbols;
  pdu.freq_hopping = shape.n_symbols == 2;
  pdu.second_hop_prb = shape.second_hop_rb;
  return pdu;
}

// 9.2.1: the first set only for 1 or 2 HARQ-ACK bits with or without SR
const StaticVector<uint8_t, 8>& resource_set(const PucchConfig& pucch, uint32_t harq_bits,
                                             bool csi) noexcept {
  return harq_bits <= 2 && !csi ? pucch.set0 : pucch.set1;
}

// PRBs that n_bits of UCI need on format 2 at the highest code rate, TS 38.213 V17.14.0 9.2.5.2;
// more than the resource has if they do not fit.
uint32_t format2_rbs(const PucchConfig& pucch, uint32_t n_symbols, uint32_t n_bits) noexcept {
  const uint32_t n_crc = n_bits <= 11 ? 0 : n_bits <= 19 ? 6 : 11;  // TS 38.212 V17.13.0 6.3.1.2
  const uint32_t x100_per_rb = 8 * 2 * n_symbols * pucch.f2_max_code_rate_x100;
  return (100 * (n_bits + n_crc) + x100_per_rb - 1) / x100_per_rb;
}

bool is_due(SlotPoint slot, uint16_t period_slots, uint16_t offset_slots) noexcept {
  return (slot_index(slot) + period_slots - offset_slots) % period_slots == 0;
}

// --- Common resources, TS 38.213 V17.14.0 9.2.1 with row 1 of Table 9.2.1-1 --------------------

constexpr std::array<uint8_t, 3> kCommonShifts = {0, 4, 8};
constexpr uint8_t kCommonStartSymbol = 12, kCommonSymbols = 2;
// Those PUCCH resource indicators whose r mod 8 can be at most 2, so that only the outermost RBs
// are used (2.13)
constexpr std::array<uint8_t, 4> kCommonIndicators = {0, 1, 4, 5};

}  // namespace

PucchAllocator::PucchAllocator(const CellLayout& layout, UlGrid& grid, Harq& harq) noexcept
    : layout_(layout), grid_(grid), harq_(harq) {}

// --- Occasions of SR and CSI -------------------------------------------------------------------

// Whether the other one of the pair has the same place in the slot. That happens when the active
// and the prepared configuration differ in the period or in the offset only.
bool PucchAllocator::shares_place(SlotPoint slot, size_t ue, OccasionPair Ue::*pair,
                                  UeMasks Slot::*masks, size_t i) const noexcept {
  const OccasionPair& occasions = ues_[ue].*pair;
  return ((at(slot).*masks)[1 - i] & bit_of(ue)) != 0 &&
         occasions[1 - i].shape == occasions[i].shape;
}

void PucchAllocator::enter(SlotPoint slot, size_t ue, OccasionPair Ue::*pair, UeMasks Slot::*masks,
                           size_t i) noexcept {
  const Occasions& occasions = (ues_[ue].*pair)[i];
  if (!occasions.enabled || !layout_.is_ul[grid_place(slot)] ||
      !is_due(slot, occasions.period_slots, occasions.offset_slots)) {
    return;
  }
  if (!shares_place(slot, ue, pair, masks, i)) {
    // The UCI of a planned transmission does not change any more.
    const HarqEntity& entity = harq_.ue(UeIndex{static_cast<uint16_t>(ue)});
    if (plan_of(slot, ue) != nullptr || grid_.pusch_of(slot, entity) != nullptr ||
        grid_.has_pusch_in_band(slot) || !grid_.is_pucch_free(slot, occasions.shape)) {
      return;
    }
    grid_.add_pucch(slot, occasions.shape);
    grid_.pucch_users(slot).ues |= bit_of(ue);
  }
  (at(slot).*masks)[i] |= bit_of(ue);
}

void PucchAllocator::leave(SlotPoint slot, size_t ue, OccasionPair Ue::*pair, UeMasks Slot::*masks,
                           size_t i) noexcept {
  uint32_t& mask = (at(slot).*masks)[i];
  if ((mask & bit_of(ue)) == 0) {
    return;
  }
  mask &= ~bit_of(ue);
  const PucchShape& shape = (ues_[ue].*pair)[i].shape;
  const Slot& at_slot = at(slot);
  const AckPlan& plan = at_slot.plans[ue];
  const bool is_planned = (at_slot.planned & bit_of(ue)) != 0;
  if (!shares_place(slot, ue, pair, masks, i) &&
      (!is_planned || std::find(plan.held.begin(), plan.held.end(), shape) == plan.held.end())) {
    grid_.remove_pucch(slot, shape);
  }
  const bool sends =
      is_planned ||
      ((at_slot.sr[0] | at_slot.sr[1] | at_slot.csi[0] | at_slot.csi[1]) & bit_of(ue)) != 0;
  if (!sends) {
    grid_.pucch_users(slot).ues &= ~bit_of(ue);
  }
}

// Leaves what stays the same alone: in slots with a grant for the UE it could not come back.
void PucchAllocator::update(size_t ue, OccasionPair Ue::*pair, UeMasks Slot::*masks,
                            const OccasionPair& wanted) noexcept {
  OccasionPair& present = ues_[ue].*pair;
  for (size_t i = 0; i < present.size(); ++i) {
    if (present[i].enabled && std::find(wanted.begin(), wanted.end(), present[i]) == wanted.end()) {
      for_each_slot([&](SlotPoint slot) { leave(slot, ue, pair, masks, i); });
      present[i] = {};
    }
  }
  for (const Occasions& occasions : wanted) {
    if (!occasions.enabled ||
        std::find(present.begin(), present.end(), occasions) != present.end()) {
      continue;
    }
    const size_t i = present[0].enabled ? 1 : 0;
    present[i] = occasions;
    for_each_slot([&](SlotPoint slot) { enter(slot, ue, pair, masks, i); });
  }
}

void PucchAllocator::set_ue(UeIndex ue, const UeL2Config& active,
                            const UeL2Config* prepared) noexcept {
  const auto index = static_cast<size_t>(ue);
  GSTACK_ASSERT(index < kMaxUe);
  const auto& k1_values = active.pucch.dl_data_to_ul_ack;
  for (size_t i = 0; i < k1_values.size(); ++i) {
    GSTACK_ASSERT(k1_values[i] == i + 1 && "dl-DataToUL-ACK is not that of DCI 1_0");
  }
  const auto has_format = [&](const StaticVector<uint8_t, 8>& set, uint8_t format) {
    return std::all_of(set.begin(), set.end(),
                       [&](uint8_t id) { return resource_of(active.pucch, id).format == format; });
  };
  GSTACK_ASSERT(has_format(active.pucch.set0, 0) && has_format(active.pucch.set1, 2) &&
                "PUCCH resource sets are not those of 2.13");
  // Only full UL slots have PUSCH, and MAC keeps no other symbol free for the SRS (2.13).
  GSTACK_ASSERT((!active.srs.enabled ||
                 !layout_.is_ul[active.srs.offset_slots % layout_.timing.period_slots]) &&
                "SRS in a UL slot");

  OccasionPair sr{};
  OccasionPair csi{};
  size_t i = 0;
  for (const UeL2Config* config : {&active, prepared}) {
    if (config != nullptr && config->sr.enabled) {
      const PucchResource& resource = resource_of(config->pucch, config->sr.pucch_resource);
      GSTACK_ASSERT(resource.format == 0 && resource.initial_cyclic_shift < 12);
      sr[i] = {
          .enabled = true,
          .period_slots = config->sr.period_slots,
          .offset_slots = config->sr.offset_slots,
          .initial_cyclic_shift = resource.initial_cyclic_shift,
          .shape = shape_of(resource, static_cast<uint16_t>(1U << resource.initial_cyclic_shift))};
    }
    if (config != nullptr && config->csi.enabled) {
      const PucchResource& resource = resource_of(config->pucch, config->csi.pucch_resource);
      GSTACK_ASSERT(resource.format == 2);
      csi[i] = {.enabled = true,
                .period_slots = config->csi.period_slots,
                .offset_slots = config->csi.offset_slots,
                .initial_cyclic_shift = 0,
                .shape = shape_of(resource, kAllShifts)};
    }
    ++i;
  }
  ues_[index].config = &active;
  ues_[index].has_periodic = true;
  ues_[index].doubtful_sr = prepared != nullptr ? sr : OccasionPair{};
  ues_[index].doubtful_csi = prepared != nullptr ? csi : OccasionPair{};
  update(index, &Ue::sr, &Slot::sr, sr);
  update(index, &Ue::csi, &Slot::csi, csi);
  for_each_slot([&](SlotPoint slot) { mark_doubt(slot, index); });
}

void PucchAllocator::release_periodic(UeIndex ue) noexcept {
  const auto index = static_cast<size_t>(ue);
  GSTACK_ASSERT(index < kMaxUe);
  ues_[index].has_periodic = false;
  // A prepared configuration stays in doubt: the UE may still get it.
  update(index, &Ue::sr, &Slot::sr, {});
  update(index, &Ue::csi, &Slot::csi, {});
}

void PucchAllocator::remove_ue(UeIndex ue) noexcept {
  release_periodic(ue);
  const auto index = static_cast<size_t>(ue);
  ues_[index].config = nullptr;
  ues_[index].doubtful_sr = ues_[index].doubtful_csi = {};
  // The UE will still answer to what it has received, so its places stay taken without a name.
  for_each_slot([&](SlotPoint slot) {
    mark_doubt(slot, index);
    if ((at(slot).planned & bit_of(index)) != 0) {
      at(slot).planned &= ~bit_of(index);
      UlGrid::PucchUsers& users = grid_.pucch_users(slot);
      users.ues &= ~bit_of(index);
      ++users.others;
    }
  });
}

bool PucchAllocator::has_srs(UeIndex ue) const noexcept {
  const Ue& at_ue = ues_[static_cast<size_t>(ue)];
  return at_ue.config != nullptr && at_ue.has_periodic && at_ue.config->srs.enabled;
}

void PucchAllocator::advance(SlotPoint slot) noexcept {
  const bool all = grid_.advance(slot);
  now_ = slot;
  for (size_t i = all ? 0 : kGridSlots - 1; i < kGridSlots; ++i) {
    const SlotPoint entered = slot + static_cast<int32_t>(i);
    Slot& at_slot = at(entered);
    at_slot.sr = at_slot.csi = {};
    at_slot.planned = 0;
    at_slot.common.clear();
    if (!layout_.is_ul[grid_place(entered)]) {
      continue;
    }
    for (size_t ue = 0; ue < kMaxUe; ++ue) {
      if (ues_[ue].config == nullptr) {
        continue;
      }
      for (size_t k = 0; k < 2; ++k) {
        enter(entered, ue, &Ue::sr, &Slot::sr, k);
        enter(entered, ue, &Ue::csi, &Slot::csi, k);
      }
      mark_doubt(entered, ue);
    }
  }
}

// --- HARQ-ACK ----------------------------------------------------------------------------------

const PucchAllocator::AckPlan* PucchAllocator::plan_of(SlotPoint slot, size_t ue) const noexcept {
  const Slot& at_slot = at(slot);
  const AckPlan& plan = at_slot.plans[ue];
  const bool valid = (at_slot.planned & bit_of(ue)) != 0 &&
                     plan.life == harq_.ue(UeIndex{static_cast<uint16_t>(ue)}).life();
  return valid ? &plan : nullptr;
}

// Whether one more sender fits into UlTtiRequest.pucch; ue_bit: 0 if it is not a UE with an index.
bool PucchAllocator::has_room(SlotPoint slot, uint32_t ue_bit) const noexcept {
  const UlGrid::PucchUsers& users = grid_.pucch_users(slot);
  return (users.ues & ue_bit) != 0 ||
         static_cast<size_t>(std::popcount(users.ues)) + users.others < phy::kMaxPucch;
}

bool PucchAllocator::is_csi_place(SlotPoint slot, size_t ue,
                                  const PucchShape& shape) const noexcept {
  const UeMasks& masks = at(slot).csi;
  return ((masks[0] & bit_of(ue)) != 0 && ues_[ue].csi[0].shape == shape) ||
         ((masks[1] & bit_of(ue)) != 0 && ues_[ue].csi[1].shape == shape);
}

// Whether only one of the two configurations has an SR in the slot
bool PucchAllocator::is_sr_in_doubt(SlotPoint slot, size_t ue) const noexcept {
  const auto has_sr = [&](const Occasions& sr) {
    return sr.enabled && is_due(slot, sr.period_slots, sr.offset_slots);
  };
  const OccasionPair& pair = ues_[ue].doubtful_sr;
  return has_sr(pair[0]) != has_sr(pair[1]);
}

bool PucchAllocator::is_csi_in_doubt(SlotPoint slot, size_t ue) const noexcept {
  const auto is_due_in = [&](const OccasionPair& pair) {
    return std::any_of(pair.begin(), pair.end(), [&](const Occasions& csi) {
      return csi.enabled && is_due(slot, csi.period_slots, csi.offset_slots);
    });
  };
  // Its place was taken when it was to be entered, but the UE sends it all the same.
  const Slot& at_slot = at(slot);
  const bool is_left_out =
      ((at_slot.csi[0] | at_slot.csi[1]) & bit_of(ue)) == 0 && is_due_in(ues_[ue].csi);
  return is_left_out || is_due_in(ues_[ue].doubtful_csi);
}

void PucchAllocator::mark_doubt(SlotPoint slot, size_t ue) noexcept {
  uint32_t& in_doubt = grid_.pucch_users(slot).csi_in_doubt;
  in_doubt = is_csi_in_doubt(slot, ue) ? in_doubt | bit_of(ue) : in_doubt & ~bit_of(ue);
}

bool PucchAllocator::has_common_ack(UeIndex ue, SlotPoint ul_slot) const noexcept {
  return grid_.has_common_ack(ul_slot, harq_.ue(ue));
}

std::optional<AckPlace> PucchAllocator::find_ack(UeIndex ue, SlotPoint dl_slot) const noexcept {
  const auto index = static_cast<size_t>(ue);
  GSTACK_ASSERT(index < kMaxUe && ues_[index].config != nullptr);
  const uint8_t k1 = layout_.timing.dl_at(dl_slot).k1;
  if (k1 == 0) {
    return std::nullopt;
  }
  const SlotPoint ul_slot = dl_slot + k1;
  const Slot& slot = at(ul_slot);
  const HarqEntity& entity = harq_.ue(ue);
  if (grid_.pusch_of(ul_slot, entity) != nullptr || !has_room(ul_slot, bit_of(index)) ||
      has_common_ack(ue, ul_slot) || is_csi_in_doubt(ul_slot, index)) {
    return std::nullopt;
  }
  const AckPlan* plan = plan_of(ul_slot, index);
  const size_t n = plan == nullptr ? 0 : plan->acks.size();
  if (n == kMaxAcks || (n != 0 && plan->acks[n - 1].k1 <= k1)) {
    return std::nullopt;  // no room, or the UE has a PDSCH in this slot already
  }
  const uint32_t bit = bit_of(index);
  const bool csi = plan != nullptr ? plan->csi : ((slot.csi[0] | slot.csi[1]) & bit) != 0;
  const bool sr = plan != nullptr ? plan->sr : ((slot.sr[0] | slot.sr[1]) & bit) != 0;
  const auto harq_bits = static_cast<uint32_t>(n + 1);

  const PucchConfig& pucch = ues_[index].config->pucch;
  const StaticVector<uint8_t, 8>& set = resource_set(pucch, harq_bits, csi);
  const uint32_t n_bits = harq_bits + (sr ? kSrBits : 0U) + (csi ? kCqiBits : 0U);
  std::optional<AckPlace> place;
  for (size_t i = 0; i < set.size(); ++i) {
    const PucchResource& resource = resource_of(pucch, set[i]);
    if ((resource.format == 2 && format2_rbs(pucch, resource.n_symbols, n_bits) > resource.n_rb) ||
        !is_apart(ul_slot, index, resource, harq_bits, sr, csi)) {
      continue;
    }
    const PucchShape shape = shape_of(resource, kAllShifts);
    const bool own = is_csi_place(ul_slot, index, shape) ||
                     (plan != nullptr &&
                      std::find(plan->held.begin(), plan->held.end(), shape) != plan->held.end());
    if (own || (!place && grid_.is_pucch_free(ul_slot, shape))) {
      place = {.ul_slot = ul_slot,
               .pucch_resource = static_cast<uint8_t>(i),
               .harq_timing = static_cast<uint8_t>(k1 - 1),
               .dai = static_cast<uint8_t>(n % 4),
               .initial_cyclic_shift = resource.initial_cyclic_shift,
               .shape = shape};
    }
    if (own) {
      break;  // it costs nothing
    }
  }
  return place;
}

// A UE that has missed the last DCIs answers by the last one it has, or with SR and CSI alone. If
// that is on another resource, the gNB hears nothing here. On the same one:
// - Format 0: one ACK is the same sequence as two, and a NACK with SR as NACK and ACK (TS 38.213
//   V17.14.0 Tables 9.2.3-3, 9.2.3-4, 9.2.5-1). Never apart.
// - Format 2: HARQ-ACK, SR and CSI are one bit string in this order (TS 38.212 V17.13.0 6.3.1.1.3)
//   in a linear block code (5.3.3.3), so on as many RBs the shorter string reads as the longer one
//   with 0s at its end. Without SR and CSI the missing bits are NACKs. With CSI the other parts
//   have moved, and the 0s are in the CSI, where Harq looks for them. With SR alone it cannot be
//   seen.
bool PucchAllocator::is_apart(SlotPoint ul_slot, size_t ue, const PucchResource& resource,
                              uint32_t n_bits, bool sr, bool csi) const noexcept {
  const PucchConfig& pucch = ues_[ue].config->pucch;
  const PucchShape shape = shape_of(resource, kAllShifts);
  const uint32_t n_other = (sr ? kSrBits : 0U) + (csi ? kCqiBits : 0U);
  const auto n_rb = [&](uint32_t harq_bits) -> uint32_t {
    return harq_bits == 0 ? resource.n_rb
                          : format2_rbs(pucch, resource.n_symbols, harq_bits + n_other);
  };
  const auto is_apart_from = [&](uint32_t fewer_bits) {
    return resource.format == 2 && n_rb(fewer_bits) == n_rb(n_bits) &&
           (n_other == 0 || (csi && n_bits - fewer_bits <= kCqiBits));
  };
  if (is_csi_place(ul_slot, ue, shape) && !is_apart_from(0)) {
    return false;
  }
  const AckPlan* const plan = plan_of(ul_slot, ue);
  if (plan == nullptr) {
    return true;
  }
  const HarqEntity& entity = harq_.ue(UeIndex{static_cast<uint16_t>(ue)});
  for (uint32_t i = 0; i < plan->acks.size(); ++i) {
    const Ack& ack = plan->acks[i];
    const bool was_sent = ack.seq == entity.dl_seq(ack.harq_id);
    if (was_sent && plan->held[ack.held] == shape && !is_apart_from(i + 1)) {
      return false;
    }
  }
  return true;
}

void PucchAllocator::add_ack(UeIndex ue, const AckPlace& place, uint8_t harq_id) noexcept {
  const auto index = static_cast<size_t>(ue);
  const uint32_t bit = bit_of(index);
  Slot& slot = at(place.ul_slot);
  UlGrid::PucchUsers& users = grid_.pucch_users(place.ul_slot);
  const HarqEntity& entity = harq_.ue(ue);
  AckPlan& plan = slot.plans[index];
  if (plan_of(place.ul_slot, index) == nullptr) {
    // The answers to a plan from before a MAC reset may still come.
    users.others = static_cast<uint8_t>(users.others + ((slot.planned & bit) != 0 ? 1 : 0));
    slot.planned |= bit;
    users.ues |= bit;
    plan.life = entity.life();
    plan.sr = ((slot.sr[0] | slot.sr[1]) & bit) != 0;
    plan.csi = ((slot.csi[0] | slot.csi[1]) & bit) != 0;
    plan.acks.clear();
    plan.held.clear();
    grid_.add_ack(place.ul_slot, entity);
  }
  const bool is_csi = is_csi_place(place.ul_slot, index, place.shape);
  auto* const held = std::find(plan.held.begin(), plan.held.end(), place.shape);
  const auto held_at = static_cast<uint8_t>(held - plan.held.begin());
  const bool is_new = held == plan.held.end();
  if (is_new) {
    if (!is_csi) {
      grid_.add_pucch(place.ul_slot, place.shape);
    }
    plan.held.push_back(place.shape);
  }
  GSTACK_ASSERT(plan.acks.size() % 4 == place.dai);
  plan.acks.push_back({.harq_id = harq_id,
                       .pucch_resource = place.pucch_resource,
                       .k1 = static_cast<uint8_t>(place.harq_timing + 1),
                       .has_own_place = is_new && !is_csi,
                       .held = held_at,
                       .seq = entity.dl_seq(harq_id)});
}

std::optional<AckPlace> PucchAllocator::find_common_ack(
    SlotPoint dl_slot, uint8_t first_cce, std::optional<UeIndex> configured) const noexcept {
  const uint8_t k1 = k1_of_msg4(layout_.timing.dl_at(dl_slot));
  if (k1 == 0) {
    return std::nullopt;
  }
  const SlotPoint ul_slot = dl_slot + k1;
  const Slot& slot = at(ul_slot);
  if (slot.common.full() || !has_room(ul_slot, 0)) {
    return std::nullopt;
  }
  const PucchConfig* own = nullptr;
  if (configured) {
    const auto index = static_cast<size_t>(*configured);
    GSTACK_ASSERT(index < kMaxUe && ues_[index].config != nullptr);
    if (((slot.sr[0] | slot.sr[1] | slot.csi[0] | slot.csi[1]) & bit_of(index)) != 0) {
      return std::nullopt;
    }
    own = &ues_[index].config->pucch;
  }
  const uint32_t n_cce = layout_.cell.coreset0_n_rb / 6U;
  const auto last_rb = static_cast<uint16_t>(layout_.cell.phy.carrier_n_rb - 1);
  for (const uint8_t indicator : kCommonIndicators) {
    const uint32_t r = 2U * first_cce / n_cce + 2U * indicator;
    if (r % 8 >= kCommonShifts.size()) {
      continue;
    }
    const uint32_t shift = kCommonShifts[r % 8];
    const PucchShape shape{.first_hop_rb = r < 8 ? uint16_t{0} : last_rb,
                           .second_hop_rb = r < 8 ? last_rb : uint16_t{0},
                           .n_rb = 1,
                           .start_symbol = kCommonStartSymbol,
                           .n_symbols = kCommonSymbols,
                           // One bit, Table 9.2.3-3: m_cs is 0 or 6.
                           .shifts = static_cast<uint16_t>(1U << shift | 1U << (shift + 6) % 12)};
    if (!grid_.is_pucch_free(ul_slot, shape)) {
      continue;
    }
    std::optional<PucchShape> own_shape;
    if (own != nullptr) {
      if (indicator >= own->set0.size()) {
        continue;  // no such resource: the UE could send anywhere
      }
      own_shape = shape_of(resource_of(*own, own->set0[indicator]), kAllShifts);
      if (!grid_.is_pucch_free(ul_slot, *own_shape)) {
        continue;
      }
    }
    return AckPlace{.ul_slot = ul_slot,
                    .pucch_resource = indicator,
                    .harq_timing = static_cast<uint8_t>(k1 - 1),
                    .dai = 0,
                    .initial_cyclic_shift = static_cast<uint8_t>(shift),
                    .shape = shape,
                    .own_shape = own_shape};
  }
  return std::nullopt;
}

void PucchAllocator::add_common_ack(HarqEntity& entity, const AckPlace& place,
                                    uint8_t harq_id) noexcept {
  grid_.add_pucch(place.ul_slot, place.shape);
  if (place.own_shape) {
    grid_.add_pucch(place.ul_slot, *place.own_shape);
  }
  ++grid_.pucch_users(place.ul_slot).others;
  at(place.ul_slot)
      .common.push_back({.entity = &entity,
                         .life = entity.life(),
                         .harq_id = harq_id,
                         .seq = entity.dl_seq(harq_id),
                         .initial_cyclic_shift = place.initial_cyclic_shift,
                         .shape = place.shape});
  grid_.add_common_ack(place.ul_slot, entity, harq_id);
}

uint8_t PucchAllocator::ul_dai(UeIndex ue, SlotPoint ul_slot) const noexcept {
  const AckPlan* plan = plan_of(ul_slot, static_cast<size_t>(ue));
  return plan == nullptr ? uint8_t{3} : static_cast<uint8_t>((plan->acks.size() - 1) % 4);
}

// --- The request -------------------------------------------------------------------------------

// What the UE sends. A DCI whose slot was not on the air has never reached it (2.3); the sequence
// number of the process tells, because it goes on at once.
PucchAllocator::Uci PucchAllocator::uci_of(SlotPoint slot, size_t ue,
                                           Channel channel) const noexcept {
  Uci uci{};
  const Slot& at_slot = at(slot);
  const uint32_t bit = bit_of(ue);
  uci.sr = ((at_slot.sr[0] | at_slot.sr[1]) & bit) != 0;
  uci.sr_in_doubt = is_sr_in_doubt(slot, ue);
  uci.csi = ((at_slot.csi[0] | at_slot.csi[1]) & bit) != 0;
  const AckPlan* plan = plan_of(slot, ue);
  if (plan == nullptr) {
    return uci;
  }
  const HarqEntity& entity = harq_.ue(UeIndex{static_cast<uint16_t>(ue)});
  const size_t n = plan->acks.size();
  uint32_t received = 0;
  for (size_t i = 0; i < n; ++i) {
    const Ack& ack = plan->acks[i];
    if (ack.seq == entity.dl_seq(ack.harq_id)) {
      received |= uint32_t{1} << i;
      uci.pucch_resource = ack.pucch_resource;
    }
  }
  const AckCodebook codebook =
      type2_codebook(static_cast<uint8_t>(n), static_cast<uint8_t>(received),
                     channel == Channel::Pusch ? static_cast<uint8_t>((n - 1) % 4) : kNoUlDai);
  uci.harq_bits = codebook.n_bits;
  // Before DCI i: the last one that would bring the answer to the same resource (see is_apart())
  const size_t end = static_cast<size_t>(std::bit_width(received));  // after the last DCI
  const auto shorter_by = [&](size_t i) -> uint8_t {
    if (!plan->csi || channel != Channel::Pucch) {
      return 0;
    }
    const uint8_t here = plan->acks[end - 1].held;
    for (; i != 0; --i) {
      if ((received >> (i - 1) & 1U) != 0 && plan->acks[i - 1].held == here) {
        return static_cast<uint8_t>(end - i);
      }
    }
    return is_csi_place(slot, ue, plan->held[here]) ? static_cast<uint8_t>(end) : uint8_t{0};
  };
  for (size_t i = 0; i < n; ++i) {
    if ((received >> i & 1U) != 0) {
      // A NACK answers a DCI for sure only if that is the last one and the PUCCH is on a resource
      // that nothing else leads to. Any other one can stand for a DCI that the UE has missed.
      const Ack& ack = plan->acks[i];
      const bool is_last = received >> (i + 1) == 0;
      uci.acks.push_back({.harq_id = ack.harq_id,
                          .bit = codebook.bit[i],
                          .seq = ack.seq,
                          .proves_dci = is_last && channel == Channel::Pucch && ack.has_own_place,
                          .shorter_by = shorter_by(i)});
    }
  }
  if (uci.harq_bits != 0) {
    uci.sr = plan->sr;
    uci.csi = plan->csi;
  }
  return uci;
}

void PucchAllocator::build_pusch(SlotPoint ul_slot, phy::UlTtiRequest& request,
                                 uint32_t& served) noexcept {
  struct Entry {
    const PuschGrant* grant;
    uint8_t rank;
    Uci uci;
  };
  StaticVector<Entry, phy::kMaxPusch> entries;
  for (const PuschGrant& grant : grid_.pusch_in(ul_slot)) {
    const HarqOwner owner = grant.entity->owner();
    if (!grant.is_valid()) {
      if (owner.kind == HarqOwner::Kind::Ue && grant.life == grant.entity->life()) {
        // After release_ul() the UE still has the grant, and all its UCI goes on that PUSCH.
        served |= bit_of(owner.index);
        const Uci uci = uci_of(ul_slot, owner.index, Channel::Pusch);
        harq_.skip(*grant.entity, {uci.acks.data(), uci.acks.size()});
      }
      continue;
    }
    Entry entry{.grant = &grant,
                .rank = static_cast<uint8_t>(2 * static_cast<uint8_t>(grant.rank)),
                .uci = {}};
    if (owner.kind == HarqOwner::Kind::Ue) {
      served |= bit_of(owner.index);
      entry.uci = uci_of(ul_slot, owner.index, Channel::Pusch);
      GSTACK_ASSERT((grant.has_dai || entry.uci.harq_bits == 0) && "see UlGrid::pusch_free()");
      if ((entry.uci.harq_bits != 0 || entry.uci.csi) && grant.rank != PuschGrant::Rank::Msg3) {
        entry.rank = 1;
      }
    }
    size_t at_entry = entries.size();
    entries.push_back(entry);
    for (; at_entry != 0 && entries[at_entry - 1].rank > entry.rank; --at_entry) {
      entries[at_entry] = entries[at_entry - 1];
    }
    entries[at_entry] = entry;
  }

  for (const Entry& entry : entries) {
    const Uci& uci = entry.uci;
    // No SR on a PUSCH (TS 38.213 V17.14.0 9): the BSR in it says more.
    const std::optional<uint32_t> handle = harq_.expect({.entity = entry.grant->entity,
                                                         .slot = ul_slot,
                                                         .pusch = true,
                                                         .harq_id = entry.grant->pdu.harq_id,
                                                         .sr = false,
                                                         .csi = uci.csi,
                                                         .harq_bits = uci.harq_bits,
                                                         .acks = uci.acks});
    if (!handle) {
      continue;
    }
    request.pusch.push_back(entry.grant->pdu);
    phy::PuschPdu& pdu = request.pusch[request.pusch.size() - 1];
    pdu.handle = *handle;
    pdu.uci = {};
    if (uci.harq_bits != 0 || uci.csi) {
      const PuschConfig& pusch = ues_[entry.grant->entity->owner().index].config->pusch;
      pdu.uci.harq_bits = uci.harq_bits;
      pdu.uci.csi1_bits = uci.csi ? kCqiBits : uint16_t{0};
      pdu.uci.beta_offset_harq = pusch.beta_offset_harq[uci.harq_bits <= 2    ? 0
                                                        : uci.harq_bits <= 11 ? 1
                                                                              : 2];
      pdu.uci.beta_offset_csi1 = pusch.beta_offset_csi1[0];
      pdu.uci.alpha_scaling = pusch.alpha_scaling;
    }
  }
}

void PucchAllocator::send(SlotPoint ul_slot, HarqEntity& entity, const Uci& uci, phy::PucchPdu pdu,
                          phy::UlTtiRequest& request) noexcept {
  const std::optional<uint32_t> handle = harq_.expect({.entity = &entity,
                                                       .slot = ul_slot,
                                                       .pusch = false,
                                                       .harq_id = 0,
                                                       .sr = uci.sr,
                                                       .csi = uci.csi,
                                                       .sr_in_doubt = uci.sr_in_doubt,
                                                       .harq_bits = uci.harq_bits,
                                                       .acks = uci.acks});
  if (!handle) {
    return;
  }
  pdu.handle = *handle;
  pdu.rnti = entity.rnti();
  pdu.bwp_start_crb = layout_.cell.phy.offset_to_carrier;
  pdu.bwp_size = layout_.cell.phy.carrier_n_rb;
  pdu.group_hopping = phy::kGroupHoppingNeither;
  pdu.hopping_id = layout_.cell.phy.phys_cell_id;  // no hoppingId in SIB1 (6.1)
  pdu.sr_bits = uci.sr ? kSrBits : uint8_t{0};
  pdu.harq_bits = uci.harq_bits;
  pdu.csi1_bits = uci.csi ? kCqiBits : uint16_t{0};
  request.pucch.push_back(pdu);
}

void PucchAllocator::build_common(SlotPoint ul_slot, phy::UlTtiRequest& request,
                                  uint32_t& served) noexcept {
  for (const CommonAck& common : at(ul_slot).common) {
    HarqEntity& entity = *common.entity;
    if (common.life != entity.life() || common.seq != entity.dl_seq(common.harq_id)) {
      continue;  // nobody waits for it, or the UE has not received the PDSCH
    }
    if (entity.owner().kind == HarqOwner::Kind::Ue) {
      served |= bit_of(entity.owner().index);  // it has no other resource before it reads the TB
    }
    Uci uci{};
    uci.harq_bits = 1;
    uci.acks.push_back(
        {.harq_id = common.harq_id, .bit = 0, .seq = common.seq, .proves_dci = true});
    phy::PucchPdu pdu = pdu_of(common.shape);
    pdu.initial_cyclic_shift = common.initial_cyclic_shift;
    send(ul_slot, entity, uci, pdu, request);
  }
}

void PucchAllocator::build_pucch(SlotPoint ul_slot, size_t ue,
                                 phy::UlTtiRequest& request) noexcept {
  const Uci uci = uci_of(ul_slot, ue, Channel::Pucch);
  const Ue& at_ue = ues_[ue];
  if (at_ue.config == nullptr || (uci.harq_bits == 0 && !uci.sr && !uci.csi)) {
    return;
  }
  const PucchConfig& pucch = at_ue.config->pucch;
  const auto entered = [&](const UeMasks& masks) -> size_t {
    return (masks[0] & bit_of(ue)) != 0 ? 0 : 1;
  };
  phy::PucchPdu pdu{};
  if (uci.harq_bits != 0) {
    const PucchResource& resource =
        resource_of(pucch, resource_set(pucch, uci.harq_bits, uci.csi)[uci.pucch_resource]);
    pdu = pdu_of(shape_of(resource, kAllShifts));
    pdu.format = resource.format;
    pdu.initial_cyclic_shift = resource.initial_cyclic_shift;
    if (resource.format == 2) {
      const uint32_t n_bits = uci.harq_bits + (uci.sr ? kSrBits : 0U) + (uci.csi ? kCqiBits : 0U);
      pdu.n_rb = static_cast<uint16_t>(
          std::min<uint32_t>(resource.n_rb, format2_rbs(pucch, resource.n_symbols, n_bits)));
    }
  } else if (uci.csi) {
    pdu = pdu_of(at_ue.csi[entered(at(ul_slot).csi)].shape);
    pdu.format = 2;
  } else {
    const Occasions& sr = at_ue.sr[entered(at(ul_slot).sr)];
    pdu = pdu_of(sr.shape);
    pdu.initial_cyclic_shift = sr.initial_cyclic_shift;
  }
  // TS 38.211 V17.11.0 6.3.2.5.1, 6.4.1.3.2.1: format 2 uses the identities of the PUSCH.
  pdu.data_scrambling_id = at_ue.config->pusch.data_scrambling_id;
  pdu.dmrs_scrambling_id = at_ue.config->pusch.dmrs_scrambling_id;
  send(ul_slot, harq_.ue(UeIndex{static_cast<uint16_t>(ue)}), uci, pdu, request);
}

void PucchAllocator::build(SlotPoint ul_slot, phy::UlTtiRequest& request) noexcept {
  request.slot = ul_slot;
  request.pusch_due = pusch_due(layout_.timing, ul_slot);
  request.pusch.clear();
  request.pucch.clear();
  request.harq_release.clear();
  uint32_t served = 0;
  build_pusch(ul_slot, request, served);
  build_common(ul_slot, request, served);
  for (uint32_t ues = grid_.pucch_users(ul_slot).ues & ~served; ues != 0; ues &= ues - 1) {
    build_pucch(ul_slot, static_cast<size_t>(std::countr_zero(ues)), request);
  }
  harq_.releases().fill(request);
}

}  // namespace gstack::ran
