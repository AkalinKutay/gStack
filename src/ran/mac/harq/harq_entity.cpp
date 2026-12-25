#include "ran/mac/harq/harq_entity.h"

#include <bit>
#include <utility>

namespace gstack::ran {
namespace {

constexpr std::array<uint8_t, 4> kRvs = {0, 2, 3, 1};
// No grant is for a slot further ahead: K2 is at most 32 (TS 38.331 V17.18.0), and 3 more after an
// RAR.
constexpr int32_t kMaxUlLead = 35;

constexpr uint16_t first_processes(uint8_t n) noexcept {
  return static_cast<uint16_t>((1U << n) - 1);
}

constexpr bool contains(uint32_t set, uint8_t harq_id) noexcept {
  return harq_id < kMaxHarq && (set >> harq_id & 1U) != 0;
}

template <class Processes>
std::optional<uint8_t> oldest_of(const Processes& processes, uint32_t mask) noexcept {
  std::optional<uint8_t> oldest;
  for (; mask != 0; mask &= mask - 1) {
    const auto id = static_cast<uint8_t>(std::countr_zero(mask));
    if (!oldest || slot_distance(processes[id].slot, processes[*oldest].slot) < 0) {
      oldest = id;
    }
  }
  return oldest;
}

}  // namespace

// --- Life --------------------------------------------------------------------------------------

void HarqEntity::open(Rnti rnti, uint8_t n_dl, uint8_t n_ul, uint8_t max_tx) noexcept {
  GSTACK_ASSERT(rnti_ == 0 && rnti != 0 && "HARQ entity is open");
  GSTACK_ASSERT(max_tx != 0 && max_tx <= kRvs.size());
  rnti_ = rnti;
  max_tx_ = max_tx;
  set_processes(n_dl, n_ul);
}

void HarqEntity::set_processes(uint8_t n_dl, uint8_t n_ul) noexcept {
  GSTACK_ASSERT(n_dl <= kMaxHarq && n_ul <= kMaxHarq);
  const auto set = [](Sets& sets, uint8_t n) {
    const uint16_t usable = first_processes(n);
    GSTACK_ASSERT((sets.usable & ~usable & ~sets.free) == 0 && "HARQ processes in use");
    sets.usable = usable;
  };
  set(dl_sets_, n_dl);
  set(ul_sets_, n_ul);
}

void HarqEntity::free_dl(uint8_t harq_id) noexcept {
  dl_sets_.to_free(harq_id);
  ++dl_[harq_id].seq;
  dl_[harq_id].block.reset();
}
void HarqEntity::free_ul(uint8_t harq_id) noexcept {
  ul_sets_.to_free(harq_id);
  ++ul_[harq_id].seq;
}

// Everything that is on the way becomes stale.
void HarqEntity::drop_all() noexcept {
  ++life_;
  for (uint8_t id = 0; id < kMaxHarq; ++id) {
    free_dl(id);
    free_ul(id);
    ul_[id].ndi_in_doubt = ul_[id].keeps_ndi = false;
  }
}

// TS 38.321 V17.15.0 5.12: a MAC reset sets the NDIs to 0, so the first TB comes with 1.
void HarqEntity::start_over() noexcept {
  for (DlProcess& process : dl_) {
    process.ndi = false;
  }
  for (Process& process : ul_) {
    process.ndi = false;
    process.ndi_known = true;
  }
  last_ul_slot_.reset();
  last_grant_slot_.reset();
}

void HarqEntity::release_all() noexcept {
  GSTACK_ASSERT(rnti_ != 0);
  drop_all();
  releases_->add(rnti_, ul_sets_.usable);
}

void HarqEntity::release_ul_and_repeat_dl() noexcept {
  GSTACK_ASSERT(rnti_ != 0);
  ++life_;
  for (uint8_t id = 0; id < kMaxHarq; ++id) {
    free_ul(id);
    ul_[id].ndi_in_doubt = !ul_[id].ndi_known;
    ul_[id].keeps_ndi = false;
    if (!contains(dl_sets_.free, id)) {
      DlProcess& process = dl_[id];
      dl_sets_.to_repeat(id);
      ++process.seq;
      process.rv_index = process.not_processed = 0;
      process.had_result = true;  // the UE may have received it
    }
  }
  releases_->add(rnti_, ul_sets_.usable);
}

void HarqEntity::reset(Rnti rnti) noexcept {
  release_all();
  start_over();
  rnti_ = rnti;
}

void HarqEntity::close() noexcept {
  reset(0);
  dl_sets_.usable = ul_sets_.usable = 0;
}

void HarqEntity::close_bound() noexcept {
  drop_all();
  start_over();
  rnti_ = 0;
  dl_sets_.usable = ul_sets_.usable = 0;
}

// --- DL ----------------------------------------------------------------------------------------

std::optional<uint8_t> HarqEntity::oldest_dl_repeat() const noexcept {
  return oldest_of(dl_, dl_repeat());
}

HarqTx HarqEntity::start_dl(uint8_t harq_id, SlotPoint slot, const HarqTb& tb) noexcept {
  GSTACK_ASSERT(contains(dl_free(), harq_id) && "HARQ process is not free");
  DlProcess& process = dl_[harq_id];
  dl_sets_.to_waiting(harq_id);
  process.ndi = !process.ndi;
  process.ndi_known = false;
  process.rv_index = process.n_tx = process.not_processed = 0;
  process.had_result = false;
  ++process.seq;
  process.slot = slot;
  process.tb = tb;
  return {.harq_id = harq_id, .ndi = process.ndi, .rv = kRvs[0], .new_data = true};
}

HarqTx HarqEntity::repeat_dl(uint8_t harq_id, SlotPoint slot) noexcept {
  GSTACK_ASSERT(contains(dl_repeat(), harq_id) && "HARQ process has nothing to repeat");
  DlProcess& process = dl_[harq_id];
  dl_sets_.to_waiting(harq_id);
  ++process.seq;
  process.slot = slot;
  return {.harq_id = harq_id, .ndi = process.ndi, .rv = kRvs[process.rv_index], .new_data = false};
}

void HarqEntity::set_dl_block(uint8_t harq_id, BufferPtr block) noexcept {
  GSTACK_ASSERT(!contains(dl_sets_.free, harq_id) && "HARQ process without a TB");
  dl_[harq_id].block = std::move(block);
}
BufferRef HarqEntity::share_dl_block(uint8_t harq_id) const noexcept {
  GSTACK_ASSERT(harq_id < kMaxHarq);
  return dl_[harq_id].block.share();
}

HarqEntity::Step HarqEntity::on_ack(uint8_t harq_id, AckState state, bool proves_dci) noexcept {
  GSTACK_ASSERT(contains(dl_sets_.waiting(), harq_id));
  DlProcess& process = dl_[harq_id];
  const bool first = !process.had_result;
  process.had_result = true;
  Step step{.olla = Olla::None, .given_up = false, .not_processed = false};
  if (state == AckState::Ack) {
    step.olla = first ? Olla::Ack : Olla::None;
    process.ndi_known = true;
    free_dl(harq_id);
    return step;
  }
  if (state != AckState::NotProcessed) {
    process.not_processed = 0;
  } else if (++process.not_processed == kMaxNotProcessed) {
    step.not_processed = true;  // an internal error, but nothing is known of the UE: the TB stays
    process.not_processed = 0;
  }
  if (state == AckState::Nack) {
    step.olla = first ? Olla::Nack : Olla::None;
    process.ndi_known |= proves_dci;
    ++process.n_tx;
    step.given_up = process.n_tx >= (process.ndi_known ? max_tx_ : kMaxUnprovenTx);
    process.rv_index = static_cast<uint8_t>((process.rv_index + 1) % kRvs.size());
  } else {
    process.rv_index = 0;  // the UE may have nothing of the TB
  }
  if (step.given_up) {
    free_dl(harq_id);
  } else {
    dl_sets_.to_repeat(harq_id);
  }
  return step;
}

// --- UL ----------------------------------------------------------------------------------------

std::optional<uint8_t> HarqEntity::oldest_ul_repeat() const noexcept {
  return oldest_of(ul_, ul_repeat());
}

std::optional<SlotPoint> HarqEntity::ul_slot_ahead(SlotPoint dl_slot) const noexcept {
  const int32_t ahead = last_ul_slot_ ? slot_distance(*last_ul_slot_, dl_slot) : 0;
  return ahead > 0 && ahead <= kMaxUlLead ? last_ul_slot_ : std::nullopt;
}

void HarqEntity::note_grant(SlotPoint granted_in, SlotPoint ul_slot) noexcept {
  const std::optional<SlotPoint> before = ul_slot_ahead(granted_in);
  GSTACK_ASSERT((!before || slot_distance(ul_slot, *before) > 0) && "UL grants out of order");
  last_ul_slot_ = ul_slot;
  last_grant_slot_ = granted_in;
}

HarqTx HarqEntity::start_ul(uint8_t harq_id, SlotPoint granted_in, SlotPoint ul_slot,
                            const HarqTb& tb) noexcept {
  GSTACK_ASSERT(contains(ul_free(), harq_id) && "HARQ process is not free");
  note_grant(granted_in, ul_slot);
  Process& process = ul_[harq_id];
  ul_sets_.to_waiting(harq_id);
  process.ndi = process.ndi != !process.keeps_ndi;
  process.ndi_known = false;
  process.rv_index = process.n_tx = process.not_processed = 0;
  process.had_result = process.grant_lost = false;
  ++process.seq;
  process.slot = ul_slot;
  process.granted_in = granted_in;
  process.tb = tb;
  return {.harq_id = harq_id, .ndi = process.ndi, .rv = kRvs[0], .new_data = true};
}

HarqTx HarqEntity::repeat_ul(uint8_t harq_id, SlotPoint granted_in, SlotPoint ul_slot) noexcept {
  GSTACK_ASSERT(contains(ul_repeat(), harq_id) && "HARQ process has nothing to repeat");
  note_grant(granted_in, ul_slot);
  Process& process = ul_[harq_id];
  ul_sets_.to_waiting(harq_id);
  process.grant_lost = false;
  process.slot = ul_slot;
  process.granted_in = granted_in;
  return {.harq_id = harq_id,
          .ndi = process.ndi,
          .rv = kRvs[process.rv_index],
          .new_data = !process.had_result};
}

void HarqEntity::release_ul(uint8_t harq_id) noexcept {
  GSTACK_ASSERT(rnti_ != 0 && contains(ul_sets_.usable, harq_id));
  free_ul(harq_id);
  ul_[harq_id].ndi_in_doubt = !ul_[harq_id].ndi_known;
  ul_[harq_id].keeps_ndi = false;
  releases_->add(rnti_, static_cast<uint16_t>(1U << harq_id));
}

void HarqEntity::release_unheard_ul(uint8_t harq_id) noexcept {
  GSTACK_ASSERT(!ul_[harq_id].ndi_known);
  release_ul(harq_id);
  ul_[harq_id].keeps_ndi = true;
}

bool HarqEntity::awaits_pusch(SlotPoint ul_slot) const noexcept {
  for (uint32_t waiting = ul_sets_.waiting(); waiting != 0; waiting &= waiting - 1) {
    if (ul_[static_cast<size_t>(std::countr_zero(waiting))].slot == ul_slot) {
      return true;
    }
  }
  return false;
}

HarqEntity::Step HarqEntity::on_pusch(uint8_t harq_id, const PuschState& state) noexcept {
  GSTACK_ASSERT(contains(ul_sets_.waiting(), harq_id));
  Process& process = ul_[harq_id];
  const bool first = !process.had_result;
  Step step{.olla = Olla::None, .given_up = false, .not_processed = false};
  ul_sets_.to_repeat(harq_id);
  if (state.detected == phy::DetState::NotProcessed) {
    step.given_up = step.not_processed = ++process.not_processed == kMaxNotProcessed;
  } else {
    process.not_processed = 0;
  }
  // Otherwise L1 has combined nothing, and the same RV goes again (2.3).
  if (state.detected == phy::DetState::Present) {
    process.had_result = process.ndi_known = true;
    process.keeps_ndi = false;
    if (first && !state.cut_short && (state.tb_ok || !process.ndi_in_doubt)) {
      step.olla = state.tb_ok ? Olla::Ack : Olla::Nack;
    }
    if (state.tb_ok) {
      process.ndi_in_doubt = false;
      free_ul(harq_id);
      return step;
    }
    ++process.rv_index;
    step.given_up = ++process.n_tx == max_tx_;
  }
  if (step.given_up || process.ndi_in_doubt) {
    step.given_up = true;
    process.keeps_ndi ? release_unheard_ul(harq_id) : release_ul(harq_id);
  }
  return step;
}

// --- Slots that were not on the air ------------------------------------------------------------

void HarqEntity::on_dl_lost(SlotPoint slot) noexcept {
  for (uint32_t waiting = dl_sets_.waiting(); waiting != 0; waiting &= waiting - 1) {
    const auto id = static_cast<uint8_t>(std::countr_zero(waiting));
    if (dl_[id].slot == slot) {
      dl_sets_.to_repeat(id);
      dl_[id].rv_index = 0;
      ++dl_[id].seq;  // whatever the UE reports is not about this transmission
    }
  }
  for (uint32_t waiting = ul_sets_.waiting(); waiting != 0; waiting &= waiting - 1) {
    Process& process = ul_[static_cast<size_t>(std::countr_zero(waiting))];
    process.grant_lost |= process.granted_in == slot;
  }
}

}  // namespace gstack::ran
