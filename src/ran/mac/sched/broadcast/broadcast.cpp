#include "ran/mac/sched/broadcast/broadcast.h"

#include <algorithm>
#include <utility>

namespace gstack::ran {
namespace {

// TS 38.213 V17.14.0 13 with searchSpaceZero 0 and SSB 0: UEs look for SIB1 and for paging in slot
// n0 = 0 of the even frames and in the one after it. SIB1 is in the second one, because the first
// one has the SSB (ran-protocols.md 2.5).
constexpr uint8_t kSib1Slot = 1;
constexpr bool is_type0_slot(SlotPoint slot) noexcept {
  return slot.sfn % 2 == 0 && slot.slot <= kSib1Slot;
}

// The most significant one of the 8 bits: TS 38.331 V17.18.0 Table 6.5-1
constexpr uint8_t kSystemInfoModification = 0x80;

constexpr int32_t slots_of(uint32_t frames) noexcept {
  return static_cast<int32_t>(frames * static_cast<uint32_t>(kSlotsPerFrame));
}

}  // namespace

Broadcast::Broadcast(const CellLayout& layout, CommonPdsch& pdsch, PdcchAllocator& pdcch) noexcept
    : layout_(layout), pdsch_(pdsch), pdcch_(pdcch), mib_(layout.cell.phy.ssb.mib) {
  GSTACK_ASSERT(pdsch.is_open({.hsfn = 0, .sfn = 0, .slot = kSib1Slot}) &&
                "the slot of SIB1 has CSI-RS");
}

// --- Commands -----------------------------------------------------------------------------------

void Broadcast::set_system_info(const L2Command::SystemInfo& info) noexcept {
  Message message{.sdu = BufferPtr::adopt(info.sdu),
                  .period_frames = info.period_frames,
                  .window_slots = info.window_slots};
  GSTACK_ASSERT(info.index < kMaxMessages && "index of the SI message");
  GSTACK_ASSERT(!message.sdu || message.sdu.bytes().size() <= CommonPdsch::kMaxSiBytes);
  GSTACK_ASSERT(info.index == 0 || !message.sdu ||
                (message.period_frames != 0 && message.window_slots != 0));
  if (!info.at_next_period || !next_slot_) {
    announced_[info.index].reset();
    messages_[info.index] = std::move(message);
    return;
  }
  announced_[info.index] = std::move(message);
  if (change_) {
    return;  // UEs that have heard of it read everything again at the same time
  }
  const uint32_t period = layout_.cell.si_modification_period_frames;
  const SlotPoint frame{.hsfn = next_slot_->hsfn, .sfn = next_slot_->sfn, .slot = 0};
  const SlotPoint boundary = frame + slots_of(period - next_slot_->sfn % period);
  const bool all_hear =
      slot_distance(boundary, *next_slot_) >= slots_of(layout_.cell.default_paging_cycle_frames);
  // UEs read the new content in the period after the one with the Short Message (TS 38.331
  // V17.18.0 5.2.2.2.2), so a notification that comes too late for some waits for the next period.
  change_ = all_hear ? Change{.notify_from = *next_slot_, .at = boundary}
                     : Change{.notify_from = boundary, .at = boundary + slots_of(period)};
}

void Broadcast::apply_change() noexcept {
  change_.reset();
  for (size_t i = 0; i < kMaxMessages; ++i) {
    if (announced_[i]) {
      messages_[i] = std::move(*announced_[i]);
      announced_[i].reset();
    }
  }
}

void Broadcast::page(const L2Command::PagingMessage& page) noexcept {
  BufferPtr pcch = BufferPtr::adopt(page.pcch);
  GSTACK_ASSERT(pcch && page.sfn < kFrames);
  if (n_pages_ == kMaxPages) {
    ++counters_.pages_unsent;
    return;
  }
  pages_[n_pages_++] = {.sfn = page.sfn, .pcch = std::move(pcch)};
}

void Broadcast::on_stopped() noexcept {
  apply_change();
  next_slot_.reset();
  short_message_.reset();
  windows_ = {};
  while (n_pages_ != 0) {
    pages_[--n_pages_].pcch.reset();
  }
}

// --- The tick -----------------------------------------------------------------------------------

void Broadcast::schedule(SlotPoint slot, phy::DlSlotRequest& request) noexcept {
  next_slot_ = slot + 1;
  if (change_ && slot_distance(slot, change_->at) >= 0) {
    apply_change();
  }
  if (layout_.has_ssb(slot)) {
    request.dl_tti.ssb.push_back({.block_index = 0, .mib = mib_});
  }
  if (is_type0_slot(slot)) {
    if (slot.slot == kSib1Slot) {
      send_sib1(slot, request);
    }
    send_paging(slot, request);
  } else {
    // A window has other slots, too; these two are for SIB1 and paging.
    send_si(slot, request);
  }
}

// TS 38.331 V17.18.0 8.5 and TS 38.321 V17.15.0 6.1.2: BCCH and PCCH go without MAC header, and
// zero bits fill the TB.
BufferPtr Broadcast::padded_block(uint32_t tb_bytes, std::span<const uint8_t> message) noexcept {
  BufferPtr block = pdsch_.block(tb_bytes);
  if (!block) {
    ++counters_.no_block;
    return block;
  }
  const std::span<uint8_t> tb = block.bytes();
  std::fill(std::copy(message.begin(), message.end(), tb.begin()), tb.end(), uint8_t{0});
  return block;
}

bool Broadcast::send_si_message(const CommonPdsch::Plan& plan, const PdcchPlace& place,
                                bool other_si, const BufferPtr& sdu,
                                phy::DlSlotRequest& request) noexcept {
  BufferPtr tb = padded_block(plan.tb_bytes, sdu.bytes());
  if (!tb) {
    return false;
  }
  const MaybeDci dci =
      pack_1_0_si(pdsch_.dci(), {.pdsch = plan.alloc, .rv = 0, .other_si = other_si});
  pdcch_.add(plan.slot, place, kSiRnti, dci.value(), request.dl_tti.pdcch);
  pdsch_.add(plan, {.rnti = kSiRnti, .sib1 = !other_si, .rv = 0, .new_data = true}, tb.release(),
             request);
  return true;
}

void Broadcast::send_sib1(SlotPoint slot, phy::DlSlotRequest& request) noexcept {
  const BufferPtr& sdu = messages_[0].sdu;
  if (!sdu) {
    return;
  }
  // Level 4 is as robust as the PDSCH and leaves half of the CORESET to others. That must be the
  // half with the only candidate of level 4 in the other common search space, or RAR, Msg4 and
  // fallback DCIs would have no place in the slot.
  const auto common = pdsch_.find_pdcch(slot, SearchSpace::Common, {4});
  auto place = pdsch_.find_pdcch(slot, SearchSpace::Type0, {4}, common ? common->prbs : RbMask());
  if (!place) {
    place = pdsch_.find_pdcch(slot, SearchSpace::Type0, {4});
  }
  const auto plan = pdsch_.plan_sib1(slot, sdu.bytes().size());
  if (!place || !plan || !send_si_message(*plan, *place, false, sdu, request)) {
    ++counters_.si_unsent;
  }
}

// TS 38.331 V17.18.0 5.2.2.3.2: the window of the n-th message starts (n - 1) w slots after a frame
// whose SFN is a multiple of its period. One transmission in each window.
void Broadcast::send_si(SlotPoint slot, phy::DlSlotRequest& request) noexcept {
  for (size_t index = 1; index < kMaxMessages; ++index) {
    const Message& message = messages_[index];
    if (!message.sdu) {
      continue;
    }
    const auto period = static_cast<uint32_t>(slots_of(message.period_frames));
    const uint32_t offset = static_cast<uint32_t>(index - 1) * message.window_slots % period;
    const uint32_t in_window = (slot_index(slot) + period - offset) % period;
    if (in_window >= message.window_slots) {
      continue;
    }
    Window& window = windows_[index];
    const SlotPoint start = slot + -static_cast<int32_t>(in_window);
    if (window.start != start) {
      counters_.si_unsent += window.start && !window.sent ? 1U : 0U;
      window = {.start = start, .sent = false};
    }
    if (window.sent) {
      continue;
    }
    const auto place = pdsch_.find_pdcch(slot, SearchSpace::Common, {4});
    const auto plan = pdsch_.plan(slot, message.sdu.bytes().size(), CommonPdsch::kMaxSiBytes);
    window.sent = place && plan && send_si_message(*plan, *place, true, message.sdu, request);
  }
}

// Pages leave the list from anywhere in it; the others keep their order.
template <class Predicate>
uint64_t Broadcast::drop_pages(Predicate is_over) noexcept {
  const auto end = pages_.begin() + static_cast<ptrdiff_t>(n_pages_);
  const auto kept = std::remove_if(pages_.begin(), end, is_over);
  std::for_each(kept, end, [](Page& page) { page.pcch.reset(); });
  n_pages_ = static_cast<size_t>(kept - pages_.begin());
  return static_cast<uint64_t>(end - kept);
}

void Broadcast::send_paging(SlotPoint slot, phy::DlSlotRequest& request) noexcept {
  // SFNs up to half their range ahead are still to come.
  constexpr int32_t kHalf = kFrames / 2;
  const auto frames_ahead = [slot](const Page& page) {
    return (page.sfn - slot.sfn + kFrames + kHalf) % kFrames - kHalf;
  };
  const auto is_due = [&](const Page& page) { return frames_ahead(page) == 0; };
  counters_.pages_late += drop_pages([&](const Page& page) { return frames_ahead(page) < 0; });

  const auto end = pages_.begin() + static_cast<ptrdiff_t>(n_pages_);
  const auto page = std::find_if(pages_.begin(), end, is_due);
  const SlotPoint frame{.hsfn = slot.hsfn, .sfn = slot.sfn, .slot = 0};
  const bool notify = change_ && slot_distance(slot, change_->notify_from) >= 0 &&
                      slot_distance(slot, change_->at) < 0 && short_message_ != frame;
  std::optional<PdcchPlace> place;
  std::optional<CommonPdsch::Plan> plan;
  BufferPtr tb;
  if (page != end) {
    // A missed page costs seconds, so it gets the most robust PDCCH there is.
    place = pdsch_.find_pdcch(slot, SearchSpace::Type0, {8, 4});
    plan = place ? pdsch_.plan(slot, page->pcch.bytes().size()) : std::nullopt;
    tb = plan ? padded_block(plan->tb_bytes, page->pcch.bytes()) : BufferPtr();
  } else if (notify) {
    place = pdsch_.find_pdcch(slot, SearchSpace::Type0, {4});
  }
  if (place && (tb || notify)) {
    const Dci10Paging dci{.has_short_message = notify,
                          .has_scheduling = static_cast<bool>(tb),
                          .short_message = notify ? kSystemInfoModification : uint8_t{0},
                          .pdsch = tb ? plan->alloc : PdschAlloc{},
                          .tb_scaling = phy::kTbScaling1};
    pdcch_.add(slot, *place, kPRnti, pack_1_0_paging(pdsch_.dci(), dci).value(),
               request.dl_tti.pdcch);
  }
  if (place && notify) {
    short_message_ = frame;
  }
  if (tb) {
    pdsch_.add(*plan, {.rnti = kPRnti, .sib1 = false, .rv = 0, .new_data = true}, tb.release(),
               request);
    const Page* const sent = &*page;
    drop_pages([sent](const Page& other) { return &other == sent; });
  }
  if (slot.slot == kSib1Slot) {  // the last slot of the paging occasion
    counters_.pages_unsent += drop_pages(is_due);
  }
}

}  // namespace gstack::ran
