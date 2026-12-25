#include "ran/mac/sched/policy/scheduler.h"

#include <algorithm>
#include <bit>

namespace gstack::ran {
namespace {

constexpr float kSlotMs = 0.5F;

// n_PRB,LBRM of the carrier, one layer (2.4)
uint32_t lbrm_bytes(const CellConfig& cell, McsTable table) noexcept {
  return tbs_lbrm(cell.phy.carrier_n_rb, 1, table == McsTable::Qam256 ? 8 : 6) / 8;
}

}  // namespace

Scheduler::Scheduler(const Parts& parts, ISchedulerPolicy& policy) noexcept
    : layout_(parts.layout),
      mac_(parts.mac),
      tbs_(parts.tbs),
      harq_(parts.harq),
      dl_grid_(parts.dl_grid),
      ul_grid_(parts.ul_grid),
      pdcch_(parts.pdcch),
      pucch_(parts.pucch),
      policy_(policy),
      link_params_(make_link_params(parts.layout.cell, parts.mac)),
      average_weight_(std::min(1.0F, kSlotMs / static_cast<float>(parts.mac.pf_time_constant_ms))) {
  bool is_odd = false;
  for (size_t slot = 0; slot < kGridSlots; ++slot) {
    if (layout_.is_ul[slot]) {
      odd_ul_slots_ |= uint64_t{is_odd} << slot;
      is_odd = !is_odd;
    }
  }
}

Scheduler::Ue& Scheduler::at(UeIndex ue) noexcept {
  const auto index = static_cast<size_t>(ue);
  GSTACK_ASSERT(index < kMaxUe && ues_[index].has_value() && "no such UE");
  return *ues_[index];
}
const Scheduler::Ue& Scheduler::at(UeIndex ue) const noexcept {
  const auto index = static_cast<size_t>(ue);
  GSTACK_ASSERT(index < kMaxUe && ues_[index].has_value() && "no such UE");
  return *ues_[index];
}

// --- UEs -----------------------------------------------------------------------------------------

void Scheduler::add_ue(UeKey key, const UeL2Config& config, SlotPoint now) noexcept {
  const auto index = static_cast<size_t>(key.index);
  GSTACK_ASSERT(index < kMaxUe && !ues_[index].has_value() && "UE is there already");
  Ue& ue = ues_[index].emplace(link_params_, config);
  ue.place = states_.size();
  ue.entity = &harq_.ue(key.index);
  ue.last_grant = now;
  ue.timing.start(now, config.sched.time_alignment_ms);
  UeSchedState state{};
  state.ue = key;
  state.active_from = state.active_until = now;
  state.phr_n_rb = 0;
  states_.push_back(state);
  set_config(key.index, config, true);
  for (LcSchedState& queue : channels(key.index)) {
    queue.dl_open = true;
  }
}

void Scheduler::set_config(UeIndex index, const UeL2Config& config, bool fallback_only) noexcept {
  Ue& ue = at(index);
  UeSchedState& state = state_of(ue);
  const Result<DciSizes> sizes = dci_sizes(layout_.cell, config);
  GSTACK_ASSERT(sizes && "DCI sizes of the UE configuration");
  ue.dci = sizes.value();
  ue.tbs_lbrm_bytes = lbrm_bytes(layout_.cell, config.pdsch.mcs_table);
  ue.n_cce = static_cast<uint8_t>(std::popcount(config.pdcch.coreset_rb_bitmap) *
                                  config.pdcch.coreset_symbols);
  ue.same_pdsch_rows = std::all_of(
      layout_.cell.pdsch_alloc.begin(), layout_.cell.pdsch_alloc.end(),
      [&](const TimeAlloc& row) { return find_time_alloc(config.pdsch.alloc, row) != kNoRow; });
  ue.link.set_config(config);
  ue.timing.set_timer(config.sched.time_alignment_ms);
  ue.lcg_priority.fill(0xFF);
  for (const LogicalChannelConfig& channel : config.channels) {
    GSTACK_ASSERT(channel.lcg < kMaxLcg);
    ue.lcg_priority[channel.lcg] = std::min(ue.lcg_priority[channel.lcg], channel.priority);
  }
  state.config = &config;
  state.fallback_only = fallback_only;
  ue.is_bare = ue.is_bare && fallback_only;
  const bool is_odd = ue.is_bare || !config.sr.enabled ||
                      (odd_ul_slots_ >> config.sr.offset_slots % kGridSlots & 1U) != 0;
  ue.slots_for_0_0 = is_odd ? odd_ul_slots_ : ~odd_ul_slots_;
  set_channels(ue, config);
  set_rates(ue, config);
}

void Scheduler::set_channels(Ue& ue, const UeL2Config& config) noexcept {
  UeSchedState& state = state_of(ue);
  const auto before = state.channels;
  const auto tokens_before = ue.tokens;
  state.channels.clear();
  ue.tokens.clear();
  for (const LogicalChannelConfig& channel : config.channels) {
    LcSchedState queue{};
    queue.lcid = channel.lcid;
    for (const LcSchedState& old : before) {
      queue = old.lcid == channel.lcid ? old : queue;
    }
    queue.config = &channel;
    state.channels.push_back(queue);
    if (channel.drb != 0 && channel.qos.gbr) {
      ChannelTokens tokens{};
      for (const ChannelTokens& old : tokens_before) {
        tokens = old.lcid == channel.lcid ? old : tokens;
      }
      tokens.lcid = channel.lcid;
      tokens.place = static_cast<uint8_t>(state.channels.size() - 1);
      ue.tokens.push_back(tokens);
    }
  }
}

void Scheduler::set_rates(Ue& ue, const UeL2Config& config) noexcept {
  UeSchedState& state = state_of(ue);
  ue.ambr_dl.set_rate(config.sched.ambr_dl, kRateWindowMs, state.ambr_dl_tokens);
  ue.ambr_ul.set_rate(config.sched.ambr_ul, kRateWindowMs, state.ambr_ul_tokens);
  ue.integrity_ul.set_rate(uint64_t{1000} * config.sched.integrity_max_kbps_ul, kRateWindowMs,
                           state.integrity_ul_tokens);
  for (ChannelTokens& tokens : ue.tokens) {
    LcSchedState& queue = state.channels[tokens.place];
    const FlowQos& qos = queue.config->qos;
    const uint32_t window_ms = qos.averaging_ms == 0 ? kRateWindowMs : qos.averaging_ms;
    tokens.gfbr_dl.set_rate(qos.gfbr_dl, window_ms, queue.gfbr_dl_tokens);
    tokens.mfbr_dl.set_rate(qos.mfbr_dl, window_ms, queue.mfbr_dl_tokens);
    tokens.gfbr_ul.set_rate(qos.gfbr_ul, window_ms, queue.gfbr_ul_tokens);
    tokens.mfbr_ul.set_rate(qos.mfbr_ul, window_ms, queue.mfbr_ul_tokens);
  }
}

void Scheduler::release_config(UeIndex index, SlotPoint now) noexcept {
  Ue& ue = at(index);
  UeSchedState& state = state_of(ue);
  state.fallback_only = ue.is_bare = true;
  // In a worse place it would have to wait until the averages have sunk to the rates that it can
  // have there. As a new UE it has neither them nor a power headroom.
  state.dl_avg_bps = state.ul_avg_bps = 0;
  state.phr_n_rb = 0;
  ue.slots_for_0_0 = odd_ul_slots_;
  ue.link.on_mac_reset();
  on_harq_reset(index);
  ue.ul = {};
  ue.sr_pending = ue.awaits_new_tb = false;
  ue.last_ul_data.reset();
  ue.timing.start(now, state.config->sched.time_alignment_ms);
}

void Scheduler::remove_ue(UeIndex index) noexcept {
  const size_t place = at(index).place;
  ues_[static_cast<size_t>(index)].reset();
  states_.erase_unordered(place);
  if (place < states_.size()) {
    at(states_[place].ue.index).place = place;
  }
  ul_.clear();  // of the last tick
}

void Scheduler::set_service(UeIndex ue, Service service) noexcept { at(ue).service = service; }

// What L1 has not heard stays in doubt: the timer of the UE may run a little longer, and then its
// buffers are not empty yet.
void Scheduler::on_ul_released(UeIndex index) noexcept { at(index).ul.reset(); }

void Scheduler::on_harq_reset(UeIndex index) noexcept {
  on_ul_released(index);
  Ue& ue = at(index);
  ue.dl_given_up = 0;
  ue.ul_heard = 0xFFFF;
  ue.timing.on_harq_reset();
}

void Scheduler::on_random_access(UeIndex index, const UlControl& control, SlotPoint now) noexcept {
  Ue& ue = at(index);
  ue.ul.on_done(0);
  if (control.bsr) {
    ue.ul.on_msg3_report(buffer_status(*control.bsr, ue.lcg_priority), now);
  }
  ue.timing.on_random_access(now);
  const UeL2Config& config = *state_of(ue).config;
  // The CSI resources go together with those for the SRS (PucchAllocator::release_periodic()).
  ue.link.on_random_access(!ue.is_bare && config.csi.enabled &&
                           (!config.srs.enabled || pucch_.has_srs(index)));
  ue.awaits_new_tb = true;
}

LcSchedState* Scheduler::channel(const Ue& ue, Lcid lcid) noexcept {
  for (LcSchedState& queue : state_of(ue).channels) {
    if (queue.lcid == lcid) {
      return &queue;
    }
  }
  return nullptr;
}
std::span<LcSchedState> Scheduler::channels(UeIndex ue) noexcept {
  auto& list = state_of(at(ue)).channels;
  return {list.data(), list.size()};
}
const UeSchedState& Scheduler::state(UeIndex ue) const noexcept { return states_[at(ue).place]; }
const UeLink& Scheduler::link(UeIndex ue) const noexcept { return at(ue).link; }

// --- What comes from the UEs ---------------------------------------------------------------------

void Scheduler::on_crc(const CrcResult& result, const phy::CrcEntry& crc) noexcept {
  GSTACK_ASSERT(result.entity != nullptr && result.entity->owner().kind == HarqOwner::Kind::Ue);
  Ue& ue = at(UeIndex{result.entity->owner().index});
  ue.link.on_pusch(result, crc);
  const auto bit = static_cast<uint16_t>(1U << result.harq_id);
  const auto rest = static_cast<uint16_t>(~bit);
  if (crc.pusch.state == phy::DetState::Dtx) {
    ue.ul_missed_twice = static_cast<uint16_t>(ue.ul_missed_twice | (ue.ul_missed & bit));
    ue.ul_missed = static_cast<uint16_t>(ue.ul_missed | bit);
  } else {
    ue.ul_missed = static_cast<uint16_t>(ue.ul_missed & rest);
    ue.ul_missed_twice = static_cast<uint16_t>(ue.ul_missed_twice & rest);
  }
  if (crc.pusch.state == phy::DetState::Present) {
    ue.ul_heard = static_cast<uint16_t>(ue.ul_heard | bit);
    ue.timing.on_offset(result.slot, crc.timing_offset_ns);
  }
  if (result.tb_ok || result.given_up) {
    ue.ul.on_done(result.harq_id);
  }
  // It may have carried the only report about the buffers, which the UE repeats much later (2.8).
  ue.sr_pending |= result.given_up;
}

void Scheduler::on_uci(const UciResult& result, const phy::UciEntry& uci) noexcept {
  GSTACK_ASSERT(result.entity != nullptr && result.entity->owner().kind == HarqOwner::Kind::Ue);
  Ue& ue = at(UeIndex{result.entity->owner().index});
  ue.link.on_uci(result, uci);
  for (const UciResult::Ack& ack : result.acks) {
    ue.timing.on_result(ack.harq_id, ack.ok, ack.given_up, result.slot);
  }
  const phy::UciPart& part = uci.harq.n_bits != 0 ? uci.harq : uci.csi1;
  if (uci.source == phy::UciEntry::Source::PucchF2 && part.n_bits != 0 &&
      part.detection.state == phy::DetState::Present && part.crc != phy::CrcStatus::Fail) {
    ue.timing.on_offset(result.slot, uci.timing_offset_ns);
  }
  ue.sr_pending |= result.sr == UciResult::Sr::Positive;
}

void Scheduler::on_ul_control(UeIndex index, uint8_t harq_id, SlotPoint /*slot*/,
                              const UlControl& control) noexcept {
  Ue& ue = at(index);
  if (control.bsr) {
    ue.ul.on_report(harq_id, buffer_status(*control.bsr, ue.lcg_priority), slot_);
  }
  if (control.phr) {
    ue.link.on_power_headroom(*control.phr, harq_id);
    state_of(ue).phr_db = control.phr->ph_db;
    state_of(ue).phr_n_rb = ue.entity->ul_tb(harq_id).n_rb;
  }
}

void Scheduler::on_ul_sdu(UeIndex index, uint8_t harq_id, Lcid lcid, uint32_t bytes) noexcept {
  Ue& ue = at(index);
  LcSchedState* const queue = channel(ue, lcid);
  if (queue == nullptr || bytes == 0) {
    return;
  }
  const LogicalChannelConfig& config = *queue->config;
  ue.ul.on_sdu(harq_id, config.lcg, bytes, slot_);
  ue.last_ul_data = slot_;
  if (config.drb == 0) {
    return;
  }
  if (config.qos.gbr) {
    queue->gfbr_ul_tokens -= bytes;
    queue->mfbr_ul_tokens -= bytes;
  } else {
    state_of(ue).ambr_ul_tokens -= bytes;
  }
  if (config.integrity) {
    state_of(ue).integrity_ul_tokens -= bytes;
  }
}

void Scheduler::on_dl_sdu(UeIndex index, Lcid lcid, uint32_t bytes) noexcept {
  Ue& ue = at(index);
  LcSchedState* const queue = channel(ue, lcid);
  if (queue == nullptr || queue->config->drb == 0) {
    return;
  }
  if (queue->config->qos.gbr) {
    queue->gfbr_dl_tokens -= bytes;
    queue->mfbr_dl_tokens -= bytes;
  } else {
    state_of(ue).ambr_dl_tokens -= bytes;
  }
}

void Scheduler::on_dl_block_missing(UeIndex index, uint8_t harq_id) noexcept {
  TimingAdvance& timing = at(index).timing;
  if (timing.carrier() == harq_id) {
    timing.on_harq_reset();
  }
}

// --- The tick ------------------------------------------------------------------------------------

void Scheduler::refill(Ue& ue, UeSchedState& state, uint32_t slots) noexcept {
  ue.ambr_dl.add_slots(slots, state.ambr_dl_tokens);
  ue.ambr_ul.add_slots(slots, state.ambr_ul_tokens);
  ue.integrity_ul.add_slots(slots, state.integrity_ul_tokens);
  for (ChannelTokens& tokens : ue.tokens) {
    LcSchedState& queue = state.channels[tokens.place];
    tokens.gfbr_dl.add_slots(slots, queue.gfbr_dl_tokens);
    tokens.mfbr_dl.add_slots(slots, queue.mfbr_dl_tokens);
    tokens.gfbr_ul.add_slots(slots, queue.gfbr_ul_tokens);
    tokens.mfbr_ul.add_slots(slots, queue.mfbr_ul_tokens);
  }
}

void Scheduler::begin_slot(SlotPoint slot) noexcept {
  const auto elapsed =
      static_cast<uint32_t>(started_ ? std::max(1, slot_distance(slot, slot_)) : 1);
  started_ = true;
  slot_ = slot;
  const float keep = std::max(0.0F, 1 - average_weight_ * static_cast<float>(elapsed));
  uint32_t n_with_ul_data = 0;
  uint32_t n_waiting = 0;
  for (UeSchedState& state : states_) {
    Ue& ue = at(state.ue.index);
    const UeL2Config& config = *state.config;
    refill(ue, state, elapsed);
    if (ue.last_ul_data && slot_distance(slot, *ue.last_ul_data) > kProactiveSlots) {
      ue.last_ul_data.reset();  // before the slot numbers turn round
    }
    state.dl_avg_bps *= keep;
    state.ul_avg_bps *= keep;

    // Without a resource for scheduling requests the UE is asked as often as it could have sent one
    // (2.6).
    constexpr int32_t kAskSlots = 20;
    const bool can_request =
        !ue.is_bare && config.sr.enabled && (!config.srs.enabled || pucch_.has_srs(state.ue.index));
    if (!can_request && slot_distance(slot, ue.last_grant) >= kAskSlots) {
      ue.sr_pending = true;
    }

    state.rnti = ue.entity->rnti();
    state.sr_pending = ue.sr_pending;
    state.ul_bsr_bytes = ue.ul.bytes();
    for (size_t lcg = 0; lcg < kMaxLcg; ++lcg) {
      state.ul_wait_us[lcg] = ue.ul.wait_us(lcg, slot);
    }
    state.ul_granted_bytes = ue.ul.granted_bytes();
    state.dl_free_harq = static_cast<uint8_t>(std::popcount(ue.entity->dl_free()));
    state.ul_free_harq = static_cast<uint8_t>(std::popcount(ue.entity->ul_free()));
    state.dl_mcs = ue.link.dl_mcs(config.pdsch.mcs_table);
    state.ul_mcs = ue.link.ul_mcs(config.pusch.mcs_table, slot);

    n_with_ul_data += std::any_of(state.ul_bsr_bytes.begin(), state.ul_bsr_bytes.end(),
                                  [](uint32_t bytes) { return bytes != 0; })
                          ? 1U
                          : 0U;
    if (n_waiting < 2 && ue.service != Service::None && state.is_active(slot) &&
        (ue.entity->dl_repeat() != 0 || ue.entity->ul_repeat() != 0 ||
         dl_demand(state).bytes != 0 || ul_demand(state).bytes != 0)) {
      ++n_waiting;
    }
  }
  ul_sharing_ = keep * ul_sharing_ + (1 - keep) * static_cast<float>(n_with_ul_data);
  is_shared_ = n_waiting > 1;
  plan_ul();
}

// Urgent data of all UEs first. The rest goes in the order of the UEs, to those with nothing but
// ordinary data before those whose urgent data has brought them to the front.
void Scheduler::share_out(std::span<Share> shares, size_t n_rb) noexcept {
  size_t left = n_rb;
  const auto raise = [&left](Share& share, uint16_t to) {
    const size_t more = std::min<size_t>(left, to - share.given);
    share.given = static_cast<uint16_t>(share.given + more);
    left -= more;
  };
  for (Share& share : shares) {
    share.given = 0;
    raise(share, share.urgent);
  }
  for (const bool has_urgent : {false, true}) {
    for (Share& share : shares) {
      if ((share.urgent != 0) == has_urgent) {
        raise(share, std::max(share.all, share.given));
      }
    }
  }
}

uint8_t Scheduler::dci_level(const Ue& ue, bool fallback) const noexcept {
  // Half of the CORESET is for the others. If there are none, a raised level may have all of it.
  const uint32_t n = is_shared_ ? 1 : 2;
  if (fallback) {
    // The common search space starts with 4 CCEs (2.4).
    constexpr uint8_t kLeast = 4;
    return std::max(kLeast, ue.link.aggregation_level(ue.dci.css.payload_bits,
                                                      n * layout_.cell.coreset0_n_rb / 6U));
  }
  return ue.link.aggregation_level(
      std::max(ue.dci.dci_0_1.payload_bits, ue.dci.dci_1_1.payload_bits), n * ue.n_cce);
}

// UEs that share an UL slot
float Scheduler::ul_sharing() const noexcept {
  return std::clamp(ul_sharing_, 1.0F, static_cast<float>(phy::kMaxPusch));
}

std::optional<PdcchPlace> Scheduler::find_dci(const Ue& ue, UeIndex index, bool fallback,
                                              const RbMask& keep_free) const noexcept {
  for (uint8_t level = dci_level(ue, fallback); level <= 8;
       level = static_cast<uint8_t>(2 * level)) {
    const auto place = fallback ? pdcch_.find_common(slot_, SearchSpace::Common, level, keep_free)
                                : pdcch_.find_ue(slot_, index, level, keep_free);
    if (place) {
      return place;
    }
  }
  return std::nullopt;
}

bool Scheduler::is_out_of_sync(UeIndex ue) const noexcept { return at(ue).timing.expired(slot_); }

Scheduler::Rate Scheduler::link_rate(UeIndex index) const noexcept {
  const Ue& ue = at(index);
  const UeL2Config& config = *states_[ue.place].config;
  const SlotTiming& timing = layout_.timing;
  const uint16_t n_rb = layout_.cell.phy.carrier_n_rb;
  const uint8_t dl_mcs = ue.link.dl_mcs(config.pdsch.mcs_table);
  const uint8_t ul_mcs = ue.link.ul_mcs(config.pusch.mcs_table, slot_);
  const uint16_t ul_rb = std::min(n_rb, ue.link.max_ul_prbs(config.pusch.mcs_table, ul_mcs));
  constexpr TimeAlloc kFullSlot{.k = 0, .start_symbol = 0, .n_symbols = kSymbolsPerSlot};
  uint32_t dl_bytes = 0;
  uint32_t ul_bytes = 0;
  for (size_t slot = 0; slot < timing.period_slots; ++slot) {
    if (const uint8_t row = timing.dl[slot].pdsch_row; row != kNoRow) {
      dl_bytes += tbs_.bytes(
          config.pdsch.mcs_table, dl_mcs,
          data_symbols(layout_.cell.pdsch_alloc[row], config.pdsch.dmrs_additional_pos), n_rb);
    }
    if (timing.ul[slot].last_grant_lead != 0) {
      ul_bytes += tbs_.bytes(config.pusch.mcs_table, ul_mcs,
                             data_symbols(kFullSlot, config.pusch.dmrs_additional_pos), ul_rb);
    }
  }
  // bytes in a period of so many slots of 0.5 ms
  const auto kbps = [&](uint32_t bytes) { return 16 * bytes / timing.period_slots; };
  return {.dl_kbps = kbps(dl_bytes), .ul_kbps = kbps(ul_bytes)};
}

}  // namespace gstack::ran
