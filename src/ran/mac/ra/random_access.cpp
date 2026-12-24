#include "ran/mac/ra/random_access.h"

#include <algorithm>
#include <utility>

namespace gstack::ran {
namespace {

// Msg3 has exactly 7 bytes: a CCCH SDU of 48 bits with its subheader. With more room a UE could
// put a segment of SRB1 behind the C-RNTI MAC CE, which must not happen in a key refresh
// (ran-protocols.md 2.6).
constexpr uint16_t kMsg3Rbs = 2;
constexpr uint8_t kMsg3Mcs = 0;
constexpr uint32_t kMsg3Bytes = 7;
// In all, also without a result (ran-protocols.md 2.6): HarqEntity counts no Dtx and would go on
// for ever. RRC has no parameter for it.
constexpr uint8_t kMaxMsg3Tx = 4;
// Of the 8 PUSCHs in a slot, so that a flood of preambles leaves room for the connected UEs
constexpr size_t kMaxMsg3PerSlot = 4;
constexpr size_t kMaxRarsPerPdu = 8;
// 80 ms, TS 38.321 V17.15.0 Table 7.2-1: when an occasion has more preambles than the cell can
// answer and ran-cp has set no backoff
constexpr uint8_t kOverloadBackoffIndex = 6;

// PUSCH by RAR, DCI 0_0: symbols 0 to 13 with DMRS in 2, 7 and 11
constexpr uint8_t kPuschDataSymbols = 11;

// 10 ms, TS 38.331 V17.18.0 Table 12.1-1: by then a UE has applied the RRCSetup.
constexpr int32_t kSetupProcessingSlots = 20;

constexpr uint8_t kRarTpc0Db = 3;     // TS 38.213 V17.14.0 Table 8.2-2
constexpr uint8_t kDciTpc0Db = 1;     // Tables 7.1.1-1 and 7.2.1-1
constexpr uint16_t kMaxRarTa = 3846;  // 4.2

// TS 38.321 V17.15.0 5.1.3; t_id is the slot of the frame at 30 kHz.
constexpr Rnti ra_rnti(const phy::RachEntry& rach, SlotPoint slot) noexcept {
  return static_cast<Rnti>(1 + rach.start_symbol + 14 * slot.slot + 14 * 80 * rach.fd_occasion);
}

constexpr bool is_before(SlotPoint a, SlotPoint b) noexcept { return slot_distance(a, b) < 0; }

HarqTb make_msg3_tb(const TbsTable& tbs) noexcept {
  const uint32_t bytes = tbs.bytes(McsTable::Qam64, kMsg3Mcs, kPuschDataSymbols, kMsg3Rbs);
  const uint8_t base_graph =
      ldpc_base_graph(8 * bytes, mcs_modcod(McsTable::Qam64, kMsg3Mcs).code_rate_x10240);
  return {.size_bytes = bytes,
          .ldpc_base_graph = base_graph,
          .n_cb = static_cast<uint8_t>(n_code_blocks(8 * bytes, base_graph)),
          .mcs_table = McsTable::Qam64,
          .mcs = kMsg3Mcs,
          .n_rb = kMsg3Rbs,
          .n_data_symbols = kPuschDataSymbols};
}

}  // namespace

RandomAccess::RandomAccess(const CellLayout& layout, const TbsTable& tbs, CommonPdsch& pdsch,
                           PdcchAllocator& pdcch, UlGrid& ul_grid, PucchAllocator& pucch,
                           Harq& harq) noexcept
    : layout_(layout),
      pdsch_(pdsch),
      pdcch_(pdcch),
      ul_grid_(ul_grid),
      pucch_(pucch),
      harq_(harq),
      msg3_tb_(make_msg3_tb(tbs)),
      // 14 bits; the UE reads as many of them as DCI 0_0 needs for the BWP (TS 38.213
      // V17.14.0 8.3).
      rar_freq_{.n_units = layout.cell.phy.carrier_n_rb, .rbs_per_unit = 1, .bits = 14},
      contention_slots_(2 * layout.cell.ra_contention_resolution_ms) {
  GSTACK_ASSERT(msg3_tb_.size_bytes == kMsg3Bytes);
}

// --- Accesses -----------------------------------------------------------------------------------

HarqEntity& RandomAccess::dl_entity(const Access& access) noexcept {
  return access.ue ? harq_.ue(*access.ue)
                   : harq_.ra(static_cast<size_t>(&access - accesses_.data()));
}

RandomAccess::Access* RandomAccess::access_of(Rnti tc_rnti) noexcept {
  auto* const found = std::find_if(accesses_.begin(), accesses_.end(), [&](const Access& access) {
    return access.step != Access::Step::Free && access.tc_rnti == tc_rnti;
  });
  return found == accesses_.end() ? nullptr : found;
}
RandomAccess::Access* RandomAccess::access_of(UeIndex ue) noexcept {
  auto* const found = std::find_if(accesses_.begin(), accesses_.end(),
                                   [&](const Access& access) { return access.ue == ue; });
  return found == accesses_.end() ? nullptr : found;
}

void RandomAccess::close(Access& access) noexcept {
  if (!access.ue) {
    dl_entity(access).close();
    rntis_.put(access.tc_rnti);
  }
  access = {};
}

size_t RandomAccess::n_open() const noexcept {
  return static_cast<size_t>(
      std::count_if(accesses_.begin(), accesses_.end(),
                    [](const Access& access) { return access.step != Access::Step::Free; }));
}

bool RandomAccess::awaits_msg3() const noexcept {
  return !preambles_.empty() ||
         std::any_of(accesses_.begin(), accesses_.end(), [](const Access& access) {
           return access.step == Access::Step::Msg3 || access.step == Access::Step::Decoded;
         });
}

bool RandomAccess::awaits_msg4_ack(UeIndex ue) const noexcept {
  return std::any_of(accesses_.begin(), accesses_.end(),
                     [ue](const Access& access) { return access.ue == ue; });
}

// --- Commands -----------------------------------------------------------------------------------

void RandomAccess::set_admission(const L2Command::Admission& admission) noexcept {
  enabled_ = admission.ra_enabled;
  backoff_index_.reset();
  if (admission.backoff_index != 0xFF) {
    backoff_index_ = admission.backoff_index;
  }
}

// If the contention resolution of the TC-RNTI has ended, the UE is not there any more. ran-cp could
// not know that and will find out by its own guard time.
void RandomAccess::bind(UeIndex ue, Rnti rnti, Access::Step step) noexcept {
  rntis_.claim(rnti);
  Access* const access = access_of(rnti);
  if (access != nullptr) {
    GSTACK_ASSERT(access->step == Access::Step::Ccch && !access->ue);
    dl_entity(*access).close_bound();
    access->ue = ue;
    access->step = step;
  }
}

void RandomAccess::add_ue(UeIndex ue, Rnti c_rnti, const HarqConfig& harq) noexcept {
  harq_.ue(ue).open(c_rnti, std::min(kDefaultDlProcesses, harq.dl_processes), harq.ul_processes,
                    harq.max_tx);
  links_.add(ue);
  bind(ue, c_rnti, Access::Step::Ccch);
}

void RandomAccess::answer_ccch(const L2Command::CcchMessage& message) noexcept {
  BufferPtr sdu = BufferPtr::adopt(message.sdu);
  Access* const access = access_of(message.tc_rnti);
  if (access == nullptr || access->step != Access::Step::Ccch) {
    ++counters_.late_answers;
    return;
  }
  GSTACK_ASSERT(sdu && message.release_rnti != access->ue.has_value() &&
                "AddUe comes before the RRCSetup, and never for an RRCReject");
  access->ccch = std::move(sdu);
  access->step = Access::Step::Msg4;
}

void RandomAccess::change_rnti(UeIndex ue, Rnti rnti) noexcept {
  if (Access* const old = access_of(ue); old != nullptr) {
    close(*old);
  }
  HarqEntity& entity = harq_.ue(ue);
  const Rnti before = entity.rnti();
  entity.reset(rnti);
  rntis_.put(before);
  links_.change_over(ue, links_.awaited(ue) == rnti);
  bind(ue, rnti, Access::Step::Msg4);
}

void RandomAccess::remove_ue(UeIndex ue) noexcept {
  if (Access* const access = access_of(ue); access != nullptr) {
    close(*access);
  }
  const Rnti rnti = harq_.ue(ue).rnti();
  harq_.ue(ue).close();
  rntis_.put(rnti);
  links_.remove(ue);
}

void RandomAccess::on_stopped() noexcept {
  preambles_.clear();
  backoff_sent_.reset();
  for (Access& access : accesses_) {
    if (access.step != Access::Step::Free) {
      close(access);
    }
  }
  links_.on_cell_stopped();
}

bool RandomAccess::fail_link(UeIndex ue, L2Event::RlfCause cause) noexcept {
  const bool was_broken = links_.state(ue) == UeLinks::State::Broken;
  const bool report = links_.fail(ue, cause);
  if (!was_broken && links_.state(ue) == UeLinks::State::Broken) {
    harq_.ue(ue).release_all();
  }
  return report;
}

void RandomAccess::lose_timing(UeIndex ue) noexcept {
  harq_.ue(ue).release_ul_and_repeat_dl();
  links_.lose_timing(ue);
}

// --- Results ------------------------------------------------------------------------------------

void RandomAccess::on_rach(const phy::RachEntry& rach, SlotPoint slot) noexcept {
  ++counters_.preambles;
  // TS 38.213 V17.14.0 8.2: the window starts with the first CORESET after the occasion, which is
  // that of the next slot, because no occasion of this cell has the last symbol of a slot.
  const SlotPoint window_end = slot + 1 + layout_.cell.ra_response_window_slots;
  if (!enabled_ ||
      !preambles_.try_push_back({.slot = slot, .window_end = window_end, .rach = rach})) {
    ++counters_.preambles_dropped;
  }
}

void RandomAccess::on_crc(const CrcResult& result) noexcept {
  if (result.entity == nullptr || result.entity->owner().kind != HarqOwner::Kind::RandomAccess) {
    return;
  }
  Access& access = accesses_[result.entity->owner().index];
  GSTACK_ASSERT(access.step == Access::Step::Msg3);
  if (result.tb_ok) {
    access.step = Access::Step::Decoded;
  }
  if (result.effect.contact == Contact::Heard) {
    access.heard = true;
    access.deadline = result.slot + 1 + contention_slots_;  // the UE starts its timer again
  } else if (!access.heard && (result.effect.contact == Contact::Missed || result.grant_lost)) {
    // Nobody has sent: the preamble was a false alarm, or the UE has no RAR and does not listen to
    // this TC-RNTI. A repetition would take the only common DCI of a slot for nothing.
    access.n_msg3 = kMaxMsg3Tx;
  }
}

std::optional<UeIndex> RandomAccess::on_uci(const UciResult& result) noexcept {
  if (result.entity == nullptr) {
    return std::nullopt;
  }
  for (Access& access : accesses_) {
    if (access.step != Access::Step::Msg4 || !access.msg4_sent ||
        &dl_entity(access) != result.entity) {
      continue;
    }
    for (const UciResult::Ack& ack : result.acks) {
      if (ack.harq_id == 0 && ack.ok) {
        const std::optional<UeIndex> ue = access.ue;
        close(access);
        return ue;
      }
    }
  }
  return std::nullopt;
}

std::optional<UeIndex> RandomAccess::find_ue(Rnti c_rnti) const noexcept {
  for (size_t i = 0; i < kMaxUe; ++i) {
    const auto ue = static_cast<UeIndex>(i);
    if (links_.state(ue) != UeLinks::State::Absent && c_rnti != 0 &&
        (harq_.ue(ue).rnti() == c_rnti || links_.awaited(ue) == c_rnti)) {
      return ue;
    }
  }
  return std::nullopt;
}

Msg3 RandomAccess::on_msg3(const RxDataResult& result, std::span<const uint8_t> tb) noexcept {
  GSTACK_ASSERT(result.entity != nullptr &&
                result.entity->owner().kind == HarqOwner::Kind::RandomAccess);
  Access& access = accesses_[result.entity->owner().index];
  GSTACK_ASSERT(access.step == Access::Step::Decoded);
  Msg3 msg3{};
  msg3.kind = Msg3::Kind::Useless;
  msg3.t_a = access.t_a;
  const UlControl control = read_ul_control(tb);

  if (control.c_rnti) {
    close(access);
    const std::optional<UeIndex> ue = find_ue(*control.c_rnti);
    if (!ue) {  // it gives up and asks for a re-establishment
      ++counters_.msg3_useless;
      return msg3;
    }
    msg3.kind = Msg3::Kind::CRnti;
    msg3.ue = *ue;
    // A broken link gets no answer, whichever C-RNTI the UE comes with: only a re-establishment
    // helps, and ran-cp waits for one (2.12).
    const UeLinks::State state = links_.state(*ue);
    if (links_.awaited(*ue) == *control.c_rnti && state != UeLinks::State::Broken) {
      msg3.recovered = state == UeLinks::State::Failed;
      change_rnti(*ue, *control.c_rnti);
      msg3.refreshed = msg3.answered = true;
    } else {
      msg3.contention_resolved = end_msg4(*ue);
      const UeLinks::Answer answer = links_.on_msg3(*ue, result.slot);
      msg3.answered = answer.answered;
      if (answer.answered) {
        // Msg3 is in the buffer of UL process 0 now (TS 38.321 V17.15.0 5.4.2.1), and the UE would
        // send it again if the TB from before was repeated.
        harq_.ue(*ue).release_ul(0);
      }
      msg3.recovered = answer.recovered;
      msg3.resources_lost = answer.resources_lost;
    }
    return msg3;
  }
  // The other CCCH types do not fit or are for UEs that SIB1 does not admit (2.7).
  if (!control.ccch || control.ccch->lcid != kUlLcidCcch) {
    ++counters_.msg3_useless;
    close(access);
    return msg3;
  }
  msg3.kind = Msg3::Kind::Ccch;
  msg3.tc_rnti = access.tc_rnti;
  msg3.ccch = *control.ccch;
  std::copy_n(tb.begin() + control.ccch->offset, access.identity.size(), access.identity.begin());
  access.step = Access::Step::Ccch;
  return msg3;
}

RandomAccess::Heard RandomAccess::on_pusch(UeIndex ue) noexcept {
  const bool recovered = links_.on_pusch(ue);
  return {.recovered = recovered, .contention_resolved = end_msg4(ue)};
}

// The scheduler takes over DL process 0, if the TB is still in it.
bool RandomAccess::end_msg4(UeIndex ue) noexcept {
  Access* const access = access_of(ue);
  if (access == nullptr || !access->msg4_sent) {
    return false;
  }
  close(*access);
  return true;
}

// --- The tick -----------------------------------------------------------------------------------

// Looks at the HARQ processes themselves: a TB can also be given up without a result of L1, when
// the table of results is full.
void RandomAccess::drop_ended(Access& access, SlotPoint slot) noexcept {
  const bool too_late = !is_before(slot, access.deadline);
  switch (access.step) {
    case Access::Step::Free:
    case Access::Step::Decoded:  // the TB is about to come
      return;
    case Access::Step::Msg3: {
      const HarqEntity& entity = dl_entity(access);
      const bool repeats = (entity.ul_repeat() & 1U) != 0;
      if ((entity.ul_free() & 1U) != 0 || (repeats && (too_late || access.n_msg3 >= kMaxMsg3Tx))) {
        ++counters_.msg3_lost;
        close(access);
      }
      return;
    }
    case Access::Step::Ccch:
      if (too_late) {
        close(access);
      }
      return;
    case Access::Step::Msg4: {
      const HarqEntity& entity = dl_entity(access);
      const bool given_up = access.msg4_sent && (entity.dl_free() & 1U) != 0;
      const bool waits_for_ack =
          access.msg4_sent && ((entity.dl_free() | entity.dl_repeat()) & 1U) == 0;
      if (given_up || (too_late && !waits_for_ack)) {
        ++counters_.msg4_lost;
        close(access);
      }
      return;
    }
  }
}

uint32_t RandomAccess::advance(SlotPoint slot) noexcept {
  size_t kept = 0;
  for (size_t i = 0; i < preambles_.size(); ++i) {
    if (is_before(slot, preambles_[i].window_end)) {
      preambles_[kept++] = preambles_[i];
    }
  }
  counters_.preambles_dropped += preambles_.size() - kept;
  preambles_.resize(kept);

  for (Access& access : accesses_) {
    drop_ended(access, slot);
  }
  return links_.advance(slot);
}

std::optional<PdcchPlace> RandomAccess::find_dci(SlotPoint slot,
                                                 const RbMask& keep_free) const noexcept {
  return pdsch_.find_pdcch(slot, SearchSpace::Common, {8, 4}, keep_free);
}

void RandomAccess::schedule_dl(SlotPoint slot, IMsg4Source& source, uint32_t listening,
                               const RbMask& keep_free, phy::DlSlotRequest& request) noexcept {
  schedule_rar(slot, keep_free, request);

  // One Msg4, first that of the UE that gives up first. Some cannot have their ACK in the UL slot
  // that belongs to this slot.
  StaticVector<uint8_t, kMaxRaHarq> waiting;  // places in accesses_
  for (uint8_t i = 0; i < kMaxRaHarq; ++i) {
    Access& access = accesses_[i];
    if (access.step == Access::Step::Msg4 &&
        (!access.msg4_sent || (dl_entity(access).dl_repeat() & 1U) != 0) &&
        (access.ccch || access.msg4_sent || source.srb1_bytes(*access.ue, slot) != 0)) {
      waiting.push_back(i);
    }
  }
  std::sort(waiting.begin(), waiting.end(), [&](uint8_t a, uint8_t b) {
    const int32_t later = slot_distance(accesses_[a].deadline, accesses_[b].deadline);
    return later == 0 ? a < b : later < 0;
  });
  for (const uint8_t i : waiting) {
    if (send_msg4(accesses_[i], slot, source, keep_free, request)) {
      break;
    }
  }

  schedule_order(slot, listening, keep_free, request);
}

// --- Msg2 ---------------------------------------------------------------------------------------

// The lowest RBs in the slot: next to the PUCCH band or to other Msg3s, so that the rest stays in
// one piece. nullopt: there is no room.
std::optional<RbRange> RandomAccess::find_msg3_rbs(SlotPoint ul_slot, const HarqEntity& entity,
                                                   SlotPoint dl_slot) const noexcept {
  const std::span<const PuschGrant> grants = ul_grid_.pusch_in(ul_slot);
  const auto n_msg3 = std::count_if(grants.begin(), grants.end(), [](const PuschGrant& grant) {
    return grant.rank == PuschGrant::Rank::Msg3;
  });
  if (static_cast<size_t>(n_msg3) >= kMaxMsg3PerSlot || ul_grid_.cb_left(ul_slot) < msg3_tb_.n_cb) {
    return std::nullopt;
  }
  return first_run(ul_grid_.pusch_free(ul_slot, entity, dl_slot), kMsg3Rbs);
}

// The first UL slot that the RAR can point to and that has room
std::optional<RandomAccess::Msg3Place> RandomAccess::find_msg3_place(
    SlotPoint rar_slot, const HarqEntity& entity) const noexcept {
  std::optional<Msg3Place> first;
  for (const uint8_t row : layout_.timing.dl_at(rar_slot).msg3_rows) {
    const SlotPoint ul_slot = rar_slot + layout_.cell.pusch_alloc[row].k + kMsg3Delta;
    if (first && !is_before(ul_slot, first->slot)) {
      continue;
    }
    if (const auto rb = find_msg3_rbs(ul_slot, entity, rar_slot)) {
      first = {.slot = ul_slot, .time_alloc = row, .rb = *rb};
    }
  }
  return first;
}

// nullopt: there is no room for another access now.
std::optional<RandomAccessResponse> RandomAccess::open(const Preamble& preamble,
                                                       SlotPoint rar_slot) noexcept {
  auto* const access = std::find_if(accesses_.begin(), accesses_.end(), [](const Access& each) {
    return each.step == Access::Step::Free;
  });
  if (access == accesses_.end()) {
    return std::nullopt;
  }
  HarqEntity& entity = dl_entity(*access);
  const std::optional<Msg3Place> place = find_msg3_place(rar_slot, entity);
  const std::optional<Rnti> tc_rnti = place ? rntis_.take(harq_.releases()) : std::nullopt;
  if (!tc_rnti) {
    return std::nullopt;
  }
  access->step = Access::Step::Msg3;
  access->tc_rnti = *tc_rnti;
  access->t_a = std::min(preamble.rach.timing_advance, kMaxRarTa);
  access->n_msg3 = 1;
  access->deadline = place->slot + 1 + contention_slots_;
  entity.open(*tc_rnti, 1, 1, kMaxMsg3Tx);
  add_msg3(entity, entity.start_ul(0, rar_slot, place->slot, msg3_tb_), rar_slot, place->slot,
           place->rb);
  return RandomAccessResponse{
      .preamble = preamble.rach.preamble_index,
      .t_a = access->t_a,
      .grant = {.freq_hopping = false,
                .freq_alloc = static_cast<uint16_t>(to_riv(rar_freq_, place->rb).value()),
                .time_alloc = place->time_alloc,
                .mcs = kMsg3Mcs,
                .tpc = kRarTpc0Db,
                .csi_request = false},
      .tc_rnti = *tc_rnti};
}

// One PDU for the preambles of one PRACH occasion, those that have waited longest: their RA-RNTI
// is the same.
void RandomAccess::schedule_rar(SlotPoint slot, const RbMask& keep_free,
                                phy::DlSlotRequest& request) noexcept {
  if (preambles_.empty() || layout_.timing.dl_at(slot).msg3_rows.empty()) {
    return;
  }
  const Preamble first = preambles_[0];
  const Rnti rnti = ra_rnti(first.rach, first.slot);
  const auto is_answered_here = [&](const Preamble& preamble) {
    return preamble.slot == first.slot && ra_rnti(preamble.rach, preamble.slot) == rnti;
  };
  const auto n_waiting =
      static_cast<size_t>(std::count_if(preambles_.begin(), preambles_.end(), is_answered_here));
  const auto place = find_dci(slot, keep_free);
  size_t n_max = std::min(n_waiting, kMaxRarsPerPdu);
  while (n_max != 0 && !pdsch_.plan(slot, kBackoffBytes + n_max * kRarBytes)) {
    --n_max;
  }
  // The TB must be there before any Msg3 is granted.
  BufferPtr tb = place && n_max != 0 ? pdsch_.block(0) : BufferPtr();
  if (!tb) {
    return;
  }

  StaticVector<RandomAccessResponse, kMaxRarsPerPdu> responses;
  size_t kept = 0;
  bool has_room = true;
  for (size_t i = 0; i < preambles_.size(); ++i) {
    if (has_room && responses.size() < n_max && is_answered_here(preambles_[i])) {
      if (const auto response = open(preambles_[i], slot)) {
        responses.push_back(*response);
        continue;
      }
      has_room = false;
    }
    preambles_[kept++] = preambles_[i];
  }
  preambles_.resize(kept);

  // UEs whose preamble still waits read this PDU, too, and one without a backoff indicator would
  // take away the backoff that they have (TS 38.321 V17.15.0 5.1.4).
  std::optional<uint8_t> backoff = backoff_index_;
  if (!backoff && std::any_of(preambles_.begin(), preambles_.end(), is_answered_here)) {
    backoff = kOverloadBackoffIndex;
  }
  // Without a response a PDU is worth its place only once: it spreads the next attempts.
  if (responses.empty() && (!backoff || backoff_sent_ == first.slot)) {
    return;
  }
  if (backoff) {
    backoff_sent_ = first.slot;
  }
  const size_t bytes = (backoff ? kBackoffBytes : 0) + responses.size() * kRarBytes;
  const CommonPdsch::Plan plan = pdsch_.plan(slot, bytes).value();
  tb.set_window(0, plan.tb_bytes);
  const bool written =
      write_rar_pdu(tb.bytes(), backoff, std::span(responses.data(), responses.size()));
  GSTACK_ASSERT(written);
  const MaybeDci dci =
      pack_1_0_ra(pdsch_.dci(), {.pdsch = plan.alloc, .tb_scaling = phy::kTbScaling1});
  pdcch_.add(slot, *place, rnti, dci.value(), request.dl_tti.pdcch);
  pdsch_.add(plan, {.rnti = rnti, .sib1 = false, .rv = 0, .new_data = true}, tb.release(), request);
  counters_.rars += responses.size();
}

// --- Msg3 ---------------------------------------------------------------------------------------

// PUSCH by RAR or DCI 0_0: DMRS pos2 with 2 CDM groups without data (TS 38.214 V17.16.0 6.2.2).
// With a TC-RNTI both scrambling identities are that of the cell (TS 38.211
// V17.11.0 6.3.1.1, 6.4.1.1.1.1).
void RandomAccess::add_msg3(HarqEntity& entity, const HarqTx& tx, SlotPoint granted_in,
                            SlotPoint ul_slot, RbRange rb) noexcept {
  const HarqTb& tb = entity.ul_tb(tx.harq_id);
  const phy::ConfigRequest& phy = layout_.cell.phy;
  const ModCod modcod = mcs_modcod(tb.mcs_table, tb.mcs);
  PuschGrant grant{};
  grant.rank = PuschGrant::Rank::Msg3;
  grant.entity = &entity;
  grant.granted_in = granted_in;
  grant.has_dai = false;
  grant.n_cb = tb.n_cb;
  phy::PuschPdu& pdu = grant.pdu;
  pdu.rnti = entity.rnti();
  pdu.harq_id = tx.harq_id;
  pdu.new_data = tx.new_data;
  pdu.bwp_start_crb = phy.offset_to_carrier;
  pdu.bwp_size = phy.carrier_n_rb;
  pdu.mcs_index = tb.mcs;
  pdu.mcs_table = phy::kMcsTable64Qam;
  pdu.qam_order = modcod.qam_order;
  pdu.code_rate_x10240 = modcod.code_rate_x10240;
  pdu.rv = tx.rv;
  pdu.tb_size_bytes = tb.size_bytes;
  pdu.ldpc_base_graph = tb.ldpc_base_graph;
  pdu.data_scrambling_id = phy.phys_cell_id;
  pdu.dmrs_symbol_mask = dmrs_symbols_pos2(kSymbolsPerSlot);
  pdu.dmrs_type = phy::kDmrsType1;
  pdu.dmrs_scrambling_id = phy.phys_cell_id;
  pdu.n_cdm_groups_no_data = 2;
  pdu.dmrs_ports = 1;
  pdu.freq.type = phy::kFreqAllocRange;
  pdu.freq.start_vrb = rb.start;
  pdu.freq.n_vrb = rb.n_rb;
  pdu.n_symbols = kSymbolsPerSlot;
  ul_grid_.add_pusch(ul_slot, grant);
}

void RandomAccess::schedule_msg3_repetition(SlotPoint slot, const RbMask& keep_free,
                                            phy::DlSlotRequest& request) noexcept {
  for (Access& access : accesses_) {
    if (access.step != Access::Step::Msg3) {
      continue;
    }
    HarqEntity& entity = dl_entity(access);
    if ((entity.ul_repeat() & 1U) == 0) {
      continue;
    }
    const auto place = find_dci(slot, keep_free);
    if (!place) {
      return;
    }
    const auto opportunity = next_ul_slot(layout_, entity, slot, nullptr);
    if (!opportunity) {
      continue;
    }
    const SlotPoint ul_slot = opportunity->ul_slot;
    const auto rb = find_msg3_rbs(ul_slot, entity, slot);
    if (!rb) {
      continue;
    }
    const HarqTx tx = entity.repeat_ul(0, slot, ul_slot);
    ++access.n_msg3;
    add_msg3(entity, tx, slot, ul_slot, *rb);
    const MaybeDci dci = pack_0_0(pdsch_.dci(), {.rb = *rb,
                                                 .time_alloc = opportunity->field_0_0,
                                                 .mcs = kMsg3Mcs,
                                                 .ndi = false,
                                                 .rv = tx.rv,
                                                 .harq_id = 0,
                                                 .tpc = kDciTpc0Db});
    pdcch_.add(slot, *place, access.tc_rnti, dci.value(), request.ul_dci.pdcch);
  }
}

// --- Msg4 ---------------------------------------------------------------------------------------

// false: not in this slot
bool RandomAccess::send_msg4(Access& access, SlotPoint slot, IMsg4Source& source,
                             const RbMask& keep_free, phy::DlSlotRequest& request) noexcept {
  HarqEntity& entity = dl_entity(access);
  const auto place = find_dci(slot, keep_free);
  // A UE that has applied the RRCSetup answers a repetition on its own PUCCH resource, together
  // with its SR if that is due (TS 38.213 V17.14.0 9.2.1, 9.2.5.1), and nobody listens there. So
  // its SR gets slots of its own: the grant for it shows that Msg4 has arrived (2.6).
  const bool may_be_configured =
      access.setup_sent &&
      slot_distance(slot, *access.setup_sent) + kMaxK1 >= kSetupProcessingSlots;
  const std::optional<UeIndex> configured = may_be_configured ? access.ue : std::nullopt;
  const auto ack =
      place ? pucch_.find_common_ack(slot, place->first_cce, configured) : std::nullopt;
  // A UE whose ACK was lost may have got a grant for an SR: after that no PDSCH may bring a
  // HARQ-ACK into the slot of its PUSCH (9).
  if (!ack || ul_grid_.pusch_of(ack->ul_slot, entity) != nullptr) {
    return false;
  }
  std::optional<CommonPdsch::Plan> plan;
  HarqTx tx{};
  if (access.msg4_sent) {
    plan = pdsch_.plan_repetition(slot, entity.dl_tb(0));
    if (!plan) {
      return false;
    }
    tx = entity.repeat_dl(0, slot);
  } else {
    const size_t bytes = access.ccch ? sdu_with_subheader(access.ccch.bytes().size())
                                     : source.srb1_bytes(*access.ue, slot);
    plan = pdsch_.plan(slot, kContentionResolutionCeBytes + bytes);
    BufferPtr tb = plan ? pdsch_.block(plan->tb_bytes) : BufferPtr();
    if (!tb) {
      return false;
    }
    DlPduWriter writer(tb.bytes());
    bool written = writer.add_contention_resolution(access.identity);
    if (access.ccch) {
      written = writer.add_sdu(kDlLcidCcch, access.ccch.bytes()) && written;
    } else {
      source.write_srb1(*access.ue, slot, writer);
    }
    GSTACK_ASSERT(written);
    writer.finish();
    const uint8_t base_graph = ldpc_base_graph(
        8 * plan->tb_bytes, mcs_modcod(McsTable::Qam64, plan->alloc.mcs).code_rate_x10240);
    tx = entity.start_dl(
        0, slot,
        {.size_bytes = plan->tb_bytes,
         .ldpc_base_graph = base_graph,
         .n_cb = static_cast<uint8_t>(n_code_blocks(8 * plan->tb_bytes, base_graph)),
         .mcs_table = McsTable::Qam64,
         .mcs = plan->alloc.mcs,
         .n_rb = plan->alloc.rb.n_rb,
         .n_data_symbols = plan->n_data_symbols});
    entity.set_dl_block(0, std::move(tb));
    access.msg4_sent = true;
    if (access.ue && access.ccch) {
      access.setup_sent = slot;
    }
    access.ccch.reset();
  }
  pucch_.add_common_ack(entity, *ack, 0);
  const MaybeDci dci = pack_1_0(pdsch_.dci(), {.pdsch = plan->alloc,
                                               .ndi = tx.ndi,
                                               .rv = tx.rv,
                                               .harq_id = 0,
                                               .dai = ack->dai,
                                               .tpc = kDciTpc0Db,
                                               .pucch_resource = ack->pucch_resource,
                                               .harq_timing = ack->harq_timing});
  pdcch_.add(slot, *place, access.tc_rnti, dci.value(), request.dl_tti.pdcch);
  pdsch_.add(*plan, {.rnti = access.tc_rnti, .sib1 = false, .rv = tx.rv, .new_data = tx.new_data},
             entity.share_dl_block(0), request);
  return true;
}

// --- PDCCH orders ------------------------------------------------------------------------------

// Contention-based, so nobody knows whose preamble is on the way until its Msg3 has come. An order
// in between could end the random access of that very UE (2.10).
void RandomAccess::schedule_order(SlotPoint slot, uint32_t listening, const RbMask& keep_free,
                                  phy::DlSlotRequest& request) noexcept {
  const std::optional<UeIndex> ue = links_.next_order(slot, listening);
  if (!ue || !enabled_ || awaits_msg3()) {
    return;
  }
  const auto place = find_dci(slot, keep_free);
  if (!place) {
    return;
  }
  const MaybeDci dci =
      pack_pdcch_order(pdsch_.dci(), {.preamble_index = 0, .ssb_index = 0, .prach_mask_index = 0});
  pdcch_.add(slot, *place, harq_.ue(*ue).rnti(), dci.value(), request.dl_tti.pdcch);
  links_.on_order(*ue, slot);
  ++counters_.orders;
}

// --- Msg1 ---------------------------------------------------------------------------------------

void RandomAccess::add_prach(SlotPoint slot, phy::UlTtiRequest& request) const noexcept {
  if (enabled_ && slot.slot == layout_.prach.slot) {
    request.prach.push_back({.format = layout_.cell.phy.prach.format,
                             .start_symbol = layout_.prach.start_symbol,
                             .n_occasions_time = 1,
                             .fd_occasion = 0});
  }
}

}  // namespace gstack::ran
