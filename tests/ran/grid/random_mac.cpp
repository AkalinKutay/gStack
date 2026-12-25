#include "tests/ran/grid/random_mac.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <limits>
#include <numeric>
#include <utility>

#include "common/rt/guard.h"
#include "tests/ran/grid/test_cell.h"

namespace gstack::ran::test {
namespace {

using fakes::FakeL1;

constexpr uint32_t kTbBlockBytes = 256, kTbBlocks = 1024;
constexpr Rnti kRaRnti = 276, kSiRnti = 0xFFFF, kPRnti = 0xFFFE;
constexpr uint8_t kMsg3Bytes = 7;

int64_t count_of(SlotPoint slot) { return slot_index(slot); }

template <class Map>
void forget_before(Map& map, int64_t slot) {
  map.erase(map.begin(), map.lower_bound(slot));
}

// A UL slot is planned at most 8 slots ahead (K1, K2); then what was planned before a change is
// over
constexpr int64_t kPlanned = 12;

}  // namespace

// Only the code under test runs under rt_guard; the test around it uses the heap.
template <class Call>
auto RandomMac::rt_call(Call call) {
  const rt::RtScope scope;
  return call();
}

RandomMac::RandomMac(const LoadChoice& choice)
    : auditor(choice.cell),
      choice_(choice),
      random_(choice.seed),
      tb_memory_(BufferPool::required_bytes(kTbBlockBytes, kTbBlocks)),
      tb_pool_(
          std::move(BufferPool::create("tb_dl", kTbBlockBytes, kTbBlocks, tb_memory_).value())),
      l1_(ran_),
      layout_(std::make_unique<CellLayout>(make_cell_layout(choice.cell).value())),
      harq_(std::make_unique<Harq>()),
      dl_(std::make_unique<DlGrid>(*layout_)),
      ul_(std::make_unique<UlGrid>(*layout_, choice.max_cb)),
      pdcch_(std::make_unique<PdcchAllocator>(*layout_, *dl_)),
      pucch_(std::make_unique<PucchAllocator>(*layout_, *ul_, *harq_)),
      css_(css_fallback_dci(choice.cell).value()) {
  tb_pool_->bind_owner();
  ran_.stop_recording();
  for (size_t ue = 0; ue < kMaxUe; ++ue) {
    ues_[ue].configs.fill(make_test_ue(choice_.cell, static_cast<uint8_t>(ue)));
    for (UeL2Config& config : ues_[ue].configs) config.csi.enabled = choice_.csi;
  }
  l1_.on_dl = [this](const FakeL1::DlSlot& slot) {
    const int64_t now = count_of(slot.request.dl_tti.slot);
    const bool reported = random_.chance(choice_.lost_slot);
    const bool lost = reported || random_.chance(choice_.unreported_slot);
    if (reported) reported_lost_[now] = true;
    seen_.lost_slots += lost ? 1U : 0U;
    // The indication comes in the tick of this slot, and that tick makes the request for the third
    // slot after it.
    const std::optional<int64_t> known_from =
        reported ? std::optional<int64_t>(now + 3) : std::nullopt;
    for (const auto& [rnti, model] : models_) {
      model->receive(slot.request, slot.tbs, !lost, known_from);
    }
    for (const Rar& rar : rars_[now]) {
      if (UeModel* const ue = model(rar.tc_rnti)) {
        ue->grant_msg3(now, rar.ul_slot, rar.rb, !lost);
      }
    }
    forget_before(rars_, now + 1);
    return !lost                 ? FakeL1::DlOutcome::Sent
           : !reported           ? FakeL1::DlOutcome::SlotMissedUnreported
           : random_.chance(0.5) ? FakeL1::DlOutcome::LateRequest
                                 : FakeL1::DlOutcome::SlotMissed;
  };
  l1_.on_pucch = [this](const phy::PucchPdu& pdu, SlotPoint slot) {
    apply_releases(slot);
    UeModel* const ue = model(pdu.rnti);
    return ue == nullptr ? FakeL1::UciOutcome{} : ue->send_pucch(pdu, count_of(slot));
  };
  l1_.on_pusch = [this](const phy::PuschPdu& pdu, SlotPoint slot) {
    apply_releases(slot);
    UeModel* const ue = model(pdu.rnti);
    return ue == nullptr ? FakeL1::PuschOutcome{} : ue->send_pusch(pdu, count_of(slot));
  };
  l1_.ul_late = [this](SlotPoint) { return random_.chance(choice_.late_ul); };

  phy::PhyControlRequest control{};
  phy::SlotIndication tick{};
  phy::PhyIndication indication{};
  for (const auto type :
       {phy::PhyControlRequest::Type::Config, phy::PhyControlRequest::Type::Start}) {
    control.type = type;
    control.config = choice_.cell.phy;
    GSTACK_ASSERT(l1_.send_control(control) && l1_.wait(tick) == IPhyPort::Wake::Control);
    while (l1_.poll(indication)) {
    }
  }
  target_ = slot_point(l1_.first_slot);
  for (size_t ue = 0; ue < choice_.n_ue; ++ue) {
    add_ue(ue, next_rnti());
  }
}

RandomMac::~RandomMac() = default;

UeModel* RandomMac::model(Rnti rnti) {
  const auto found = models_.find(rnti);
  return found == models_.end() ? nullptr : found->second.get();
}

UeModel::Seen RandomMac::ue_seen() const {
  UeModel::Seen sum;
  for (const auto& [rnti, model] : models_) {
    const UeModel::Seen& seen = model->seen();
    sum.compared_pucch += seen.compared_pucch;
    sum.compared_pusch += seen.compared_pusch;
    sum.compared_uci_on_pusch += seen.compared_uci_on_pusch;
    sum.repetitions += seen.repetitions;
    sum.new_tbs += seen.new_tbs;
    sum.ndi_mistaken += seen.ndi_mistaken;
  }
  return sum;
}

void RandomMac::apply_releases(SlotPoint slot) {
  for (auto it = releases_.begin(); it != releases_.end() && it->first <= count_of(slot);
       it = releases_.erase(it)) {
    for (const phy::HarqRelease& release : it->second) {
      if (UeModel* const ue = model(release.rnti)) ue->release_soft_buffers(release.harq_mask);
    }
  }
}

// --- UEs ---------------------------------------------------------------------------------------

Rnti RandomMac::next_rnti() {
  do {
    last_rnti_ = last_rnti_ == kLastTcRnti ? kFirstTcRnti : static_cast<Rnti>(last_rnti_ + 1);
  } while (harq_->releases().is_pending(last_rnti_) || model(last_rnti_) != nullptr);
  return last_rnti_;
}

void RandomMac::add_ue(size_t ue, Rnti rnti) {
  Ue& at_ue = ues_[ue];
  const UeL2Config& config = at_ue.configs[at_ue.active];
  const UeIndex index{static_cast<uint16_t>(ue)};
  at_ue.sizes = dci_sizes(choice_.cell, config).value();
  at_ue.present = at_ue.has_periodic = true;
  at_ue.waits_for_msg4 = false;
  at_ue.activate_at = at_ue.silent_until = 0;
  at_ue.fallback = random_.chance(choice_.fallback);
  rt_call([&] {
    harq_->ue(index).open(rnti, 16, 16, 4);
    pdcch_->set_ue(index, rnti, config.pdcch);
    pucch_->set_ue(index, config, nullptr);
  });
  if (model(rnti) == nullptr) {
    models_[rnti] =
        std::make_unique<UeModel>(choice_.cell, &config, rnti, choice_.air, random_, findings);
    // Its places may still be taken in the next slots; a real UE is not that fast.
    const int64_t now = count_of(target_);
    models_[rnti]->set_periodic(&config, now);
    models_[rnti]->compare_from(now + kPlanned, now + kPlanned);
  }
}

void RandomMac::remove_ue(size_t ue) {
  const UeIndex index{static_cast<uint16_t>(ue)};
  HarqEntity& entity = harq_->ue(index);
  drop_tbs(entity);
  models_.erase(entity.rnti());
  ues_[ue].present = false;
  rt_call([&] {
    pucch_->remove_ue(index);
    entity.close();
  });
}

// ReconfigureUe, now and then with another CSI report or SR period (10.3). The UE applies it after
// the RRC processing delay, and ActivateConfig follows its RRCReconfigurationComplete.
void RandomMac::reconfigure_ue(size_t ue) {
  Ue& at_ue = ues_[ue];
  const UeIndex index{static_cast<uint16_t>(ue)};
  UeModel& at_model = *models_.at(harq_->ue(index).rnti());
  const UeL2Config& present = at_ue.configs[at_ue.active];
  UeL2Config& other = at_ue.configs[at_ue.active ^ 1U];
  other = present;
  const bool new_csi = choice_.csi && random_.chance(0.3);
  const bool new_sr = random_.chance(0.3);
  other.csi.enabled = present.csi.enabled != new_csi;
  if (new_sr) other.sr.period_slots = present.sr.period_slots == 10 ? 20 : 10;
  rt_call([&] { pucch_->set_ue(index, present, &other); });
  const int64_t applied_at = count_of(target_) + random_.between(20, 40);
  at_ue.activate_at = applied_at + random_.between(8, 30);
  at_model.set_periodic(&other, applied_at);
  if (new_csi || new_sr || !at_ue.has_periodic) {
    at_model.compare_all_from(at_ue.activate_at + kPlanned);
  }
  at_ue.has_periodic = true;
}

void RandomMac::activate_config(size_t ue) {
  Ue& at_ue = ues_[ue];
  const UeIndex index{static_cast<uint16_t>(ue)};
  at_ue.activate_at = 0;
  at_ue.active ^= 1U;
  const UeL2Config& config = at_ue.configs[at_ue.active];
  rt_call([&] { pucch_->set_ue(index, config, nullptr); });
  models_.at(harq_->ue(index).rnti())->apply(config);
  ++seen_.reconfigured;
}

void RandomMac::draw_events() {
  const int64_t now = count_of(target_);
  for (size_t ue = 0; ue < choice_.n_ue; ++ue) {
    const Ue& at_ue = ues_[ue];
    if (!at_ue.present || at_ue.waits_for_msg4) continue;
    if (!at_ue.has_periodic && now >= at_ue.reconfigure_at) reconfigure_ue(ue);
    if (at_ue.activate_at != 0 && now >= at_ue.activate_at) activate_config(ue);
  }
  if (!random_.chance(choice_.event)) return;
  const size_t ue = random_.below(static_cast<uint32_t>(choice_.n_ue));
  Ue& at_ue = ues_[ue];
  const UeIndex index{static_cast<uint16_t>(ue)};
  HarqEntity& entity = harq_->ue(index);
  if (!at_ue.present) {
    if (random_.chance(0.5)) add_ue(ue, next_rnti());
    return;
  }
  if (at_ue.waits_for_msg4) return;
  UeModel& at_model = *models_.at(entity.rnti());
  const auto lose_periodic = [&] {
    at_ue.has_periodic = false;
    at_ue.activate_at = 0;
    at_ue.reconfigure_at = now + random_.between(10, 80);
  };
  using Event = LoadChoice::Event;
  switch (choice_.events[random_.below(static_cast<uint32_t>(choice_.events.size()))]) {
    case Event::Leave:
      remove_ue(ue);
      ++seen_.removed_ues;
      break;
    case Event::TimingLoss:  // 2.10: the DL TBs stay
      drop_tbs(entity, true);
      rt_call([&] {
        entity.release_ul_and_repeat_dl();
        pucch_->release_periodic(index);
      });
      at_model.flush(now);
      at_model.compare_from(now, now);
      lose_periodic();
      // Nothing for the UE until its random access is over (2.10)
      at_ue.silent_until = now + random_.between(kPlanned, 60);
      ++seen_.timing_losses;
      break;
    case Event::NewRnti: {  // MAC reset
      const Rnti rnti = next_rnti();
      drop_tbs(entity);
      models_.erase(entity.rnti());
      rt_call([&] {
        entity.reset(rnti);
        pucch_->release_periodic(index);
        pdcch_->set_ue(index, rnti, at_ue.configs[at_ue.active].pdcch);
      });
      models_[rnti] = std::make_unique<UeModel>(choice_.cell, &at_ue.configs[at_ue.active], rnti,
                                                choice_.air, random_, findings);
      lose_periodic();
      ++seen_.resets;
      break;
    }
    case Event::ResourcesLost:  // 2.6: HARQ goes on
      if (at_ue.has_periodic) {
        rt_call([&] { pucch_->release_periodic(index); });
        at_model.set_periodic(nullptr, now);
        at_model.compare_from(now + kPlanned, now + kPlanned);
        lose_periodic();
      }
      break;
    case Event::Reconfigure:
      if (at_ue.has_periodic && at_ue.activate_at == 0) reconfigure_ue(ue);
      break;
    case Event::Fallback:
      at_ue.fallback = !at_ue.fallback;
      break;
  }
}

// --- TBs ---------------------------------------------------------------------------------------

uint64_t RandomMac::new_tb(const HarqEntity& entity, bool ul, uint8_t harq_id) {
  const uint64_t serial = ++last_serial_;
  if (!tbs_.emplace(TbKey{entity.owner(), ul, harq_id}, serial).second) {
    findings.add("a new TB in a process that has one");
  }
  ++(ul ? seen_.ul_tbs : seen_.dl_tbs);
  return serial;
}

void RandomMac::finish_tb(const HarqEntity& entity, bool ul, uint8_t harq_id) {
  if (const auto tb = tbs_.find(TbKey{entity.owner(), ul, harq_id}); tb != tbs_.end()) {
    n_dl_tx_.erase(tb->second);
    heard_ul_.erase(tb->second);
  }
  if (tbs_.erase(TbKey{entity.owner(), ul, harq_id}) != 1) {
    findings.add("a result for a process without a TB");
  }
}

void RandomMac::drop_tbs(const HarqEntity& entity, bool only_ul) {
  const auto is_dropped = [&](const TbKey& key) {
    return key.owner == entity.owner() && (key.ul || !only_ul);
  };
  for (auto it = tbs_.begin(); it != tbs_.end();) {
    if (is_dropped(it->first)) {
      ++(it->first.ul ? seen_.ul_dropped : seen_.dl_dropped);
      it = tbs_.erase(it);
    } else {
      ++it;
    }
  }
}

BufferPtr RandomMac::tb_block(uint64_t serial, uint32_t size) {
  BufferPtr block = tb_pool_->try_acquire();
  GSTACK_ASSERT(block);
  block.set_window(0, size);
  std::fill(block.bytes().begin(), block.bytes().end(), uint8_t{0});
  std::memcpy(block.bytes().data(), &serial, std::min<size_t>(7, size));
  return block;
}

// --- Results of L1 -----------------------------------------------------------------------------

void RandomMac::take_crc(const phy::CrcEntry& crc, SlotPoint slot) {
  const CrcResult result = rt_call([&] { return harq_->on_crc(crc); });
  const bool lost = reported_lost_.count(granted_in_[crc.handle]) != 0;
  if (result.entity == nullptr) return;
  if (result.slot != slot || result.entity->rnti() != crc.rnti || result.harq_id != crc.harq_id) {
    findings.add("Crc for another PUSCH");
  }
  if (result.grant_lost != lost) findings.add("grant_lost is wrong");
  const bool missed = crc.pusch.state == phy::DetState::Dtx && !lost;
  if ((result.effect.contact == Contact::Missed) != missed || result.effect.raise_al != missed) {
    findings.add("Dtx of a PUSCH is counted wrongly");
  }
  ++(missed ? seen_.missed_contacts : seen_.explained_misses);
  const uint64_t serial = tbs_.at(TbKey{result.entity->owner(), true, result.harq_id});
  if (crc.pusch.state == phy::DetState::Present) heard_ul_.insert(serial);
  const bool is_ra = result.entity->owner().kind == HarqOwner::Kind::RandomAccess;
  if (result.given_up) {
    if (heard_ul_.count(serial) == 0) unheard_ul_.insert(serial);
    finish_tb(*result.entity, true, result.harq_id);
    ++seen_.ul_given_up;
    if (is_ra) end_access(result.entity->owner().index);
  }
}

void RandomMac::take_data(const phy::RxDataEntry& data) {
  const BufferPtr block = BufferPtr::adopt(data.tb);
  const RxDataResult result = rt_call([&] { return harq_->on_rx_data(data); });
  if (result.entity == nullptr) return;
  uint64_t serial = 0;
  std::memcpy(&serial, block.bytes().data(), 7);
  const auto found = tbs_.find(TbKey{result.entity->owner(), true, data.harq_id});
  if (found == tbs_.end() || found->second != serial) {
    if (found != tbs_.end() && unheard_ul_.erase(serial) != 0) {
      ++seen_.late_ul_tbs;
    } else {
      findings.add("a TB came out of UL HARQ that is not the one of the process");
    }
  }
  finish_tb(*result.entity, true, data.harq_id);
  ++seen_.ul_delivered;
  if (result.entity->owner().kind == HarqOwner::Kind::RandomAccess) {
    on_msg3(result.entity->owner().index);
  }
}

void RandomMac::take_uci(const phy::UciEntry& uci, SlotPoint slot) {
  const UciResult result = rt_call([&] { return harq_->on_uci(uci); });
  if (result.entity == nullptr) return;
  if (result.slot != slot || result.entity->rnti() != uci.rnti) {
    findings.add("Uci for another transmission");
  }
  UeModel* const ue = model(uci.rnti);
  const bool present = uci.harq.detection.state == phy::DetState::Present;
  const auto* sent = ue->received_acks(count_of(slot));
  if (result.cqi && ue->knows_config(count_of(slot)) &&
      result.cqi != ue->received_cqi(count_of(slot))) {
    ++seen_.wrong_cqis;
    if (!result.cqi_in_doubt) findings.add("the CQI is not what the UE has sent");
  }
  for (const UciResult::Ack& ack : result.acks) {
    const uint64_t serial = tbs_.at(TbKey{result.entity->owner(), false, ack.harq_id});
    const auto bit = sent == nullptr ? std::optional<bool>() : [&]() -> std::optional<bool> {
      const auto found = sent->find(ack.harq_id);
      return found == sent->end() ? std::nullopt : std::optional<bool>(found->second);
    }();
    if (present && ue->agrees(count_of(slot)) && bit != ack.ok) {
      // 2.13: it does not trust an ACK if the CSI after it ends in 0.
      const bool doubted = bit == true && result.cqi && *result.cqi % 2 == 0;
      seen_.doubted_acks += doubted ? 1U : 0U;
      if (!doubted) findings.add("a HARQ-ACK bit was taken for that of another process");
    }
    // The worst of all: nobody would send this TB again. Either the UE has not received it at all,
    // or it took it for the one before the last because of the NDI.
    if (ack.ok && !ue->has_decoded(serial)) {
      findings.add("false ACK, slot " + std::to_string(count_of(slot)) + ", RNTI " +
                   std::to_string(uci.rnti) +
                   (ue->has_mistaken(serial) ? ", for a TB with an old NDI" : ""));
    }
    if (ack.ok || ack.given_up) {
      finish_tb(*result.entity, false, ack.harq_id);
      ++(ack.ok ? seen_.dl_delivered : seen_.dl_given_up);
      const HarqOwner owner = result.entity->owner();
      if (owner.kind == HarqOwner::Kind::RandomAccess || ues_[owner.index].waits_for_msg4) {
        on_msg4(*result.entity, ack.ok);
        return;
      }
    }
  }
}

void RandomMac::take_results() {
  phy::PhyIndication indication{};
  while (l1_.poll(indication)) {
    switch (indication.type) {
      case phy::PhyIndication::Type::Crc:
        take_crc(indication.crc, indication.slot);
        break;
      case phy::PhyIndication::Type::RxData:
        take_data(indication.rx_data);
        break;
      case phy::PhyIndication::Type::Uci:
        take_uci(indication.uci, indication.slot);
        break;
      case phy::PhyIndication::Type::Error:
        rt_call([&] { harq_->on_error(indication.error, indication.slot); });
        break;
      default:
        break;
    }
  }
}

// --- DL ----------------------------------------------------------------------------------------

std::optional<PdschRbs> RandomMac::draw_rbs(SlotPoint slot, const TimeAlloc& time,
                                            uint8_t vrb_context, bool may_interleave) {
  const bool dedicated = vrb_context == phy::kVrbDedicated;
  if (may_interleave && random_.chance(0.4)) {
    for (uint32_t n_rb = random_.between(1, 48); n_rb != 0; n_rb /= 2) {
      const PdschRbs rbs{
          .vrb = {static_cast<uint16_t>(random_.below(49 - n_rb)), static_cast<uint16_t>(n_rb)},
          .vrb_context = vrb_context,
          .interleaved = true};
      if (rt_call([&] { return dl_->is_pdsch_free(slot, rbs, time); })) return rbs;
    }
    return std::nullopt;
  }
  RbMask free = rt_call([&] { return dl_->pdsch_free(slot, time); });
  if (!dedicated) free = free & layout_->coreset0;
  std::vector<RbRange> runs;
  for (RbRange run = free.run_from(0); run.n_rb != 0; run = free.run_from(run.start + run.n_rb)) {
    runs.push_back(run);
  }
  if (runs.empty()) return std::nullopt;
  const RbRange run = runs[random_.below(static_cast<uint32_t>(runs.size()))];
  // All of it, now and then
  const uint32_t n_rb =
      random_.chance(0.3) ? run.n_rb : random_.between(1, std::min<uint32_t>(run.n_rb, 24));
  const uint32_t start = run.start + random_.below(run.n_rb - n_rb + 1);
  const uint32_t origin = dedicated ? 0 : choice_.cell.coreset0_start_rb;
  return PdschRbs{.vrb = {static_cast<uint16_t>(start - origin), static_cast<uint16_t>(n_rb)},
                  .vrb_context = vrb_context,
                  .interleaved = false};
}

phy::PdschPdu& RandomMac::add_pdsch_pdu(phy::DlSlotRequest& request, Rnti rnti, const PdschRbs& rbs,
                                        const TimeAlloc& time, uint8_t additional_dmrs) {
  phy::PdschPdu pdu{};
  pdu.rnti = rnti;
  pdu.pdu_index = static_cast<uint16_t>(request.dl_tti.pdsch.size());
  pdu.bwp_size = choice_.cell.phy.carrier_n_rb;
  pdu.tbs_lbrm_bytes = 7172;
  pdu.dmrs_type = 1;
  // TS 38.211 V17.11.0 Table 7.4.1.1.2-3
  pdu.dmrs_symbol_mask = time.start_symbol + time.n_symbols < 14 ? 0b100
                         : additional_dmrs == 1                  ? 0b1000'0000'0100
                                                                 : 0b1000'1000'0100;
  pdu.n_cdm_groups_no_data = 2;
  pdu.freq.type = phy::kFreqAllocRange;
  pdu.freq.start_vrb = rbs.vrb.start;
  pdu.freq.n_vrb = rbs.vrb.n_rb;
  pdu.vrb_interleaved = rbs.interleaved;
  pdu.vrb_bundle_size = 2;
  pdu.vrb_context = rbs.vrb_context;
  pdu.coreset_start_prb = choice_.cell.coreset0_start_rb;
  pdu.n_bwp_init_rb = choice_.cell.coreset0_n_rb;
  pdu.start_symbol = time.start_symbol;
  pdu.n_symbols = time.n_symbols;
  for (const phy::ReservedRe& reserved : layout_->csi_rs_in(target_)) {
    pdu.reserved.push_back(reserved);
  }
  request.dl_tti.pdsch.push_back(pdu);
  return request.dl_tti.pdsch[request.dl_tti.pdsch.size() - 1];
}

// SIB1 where 2.5 puts it, and PDSCHs of paging and RAR size anywhere
void RandomMac::schedule_broadcast(phy::DlSlotRequest& request) {
  const auto send = [&](SearchSpace space, Rnti rnti, uint8_t context, const TimeAlloc& time,
                        auto pack) {
    const uint8_t level = random_.chance(0.5) ? 4 : 8;
    const auto place = rt_call([&] { return pdcch_->find_common(target_, space, level); });
    const auto rbs = draw_rbs(target_, time, context, true);
    if (!place || !rbs) return;
    const PdschAlloc alloc{
        .rb = rbs->vrb, .time_alloc = 0, .vrb_interleaved = rbs->interleaved, .mcs = 0};
    const MaybeDci dci = pack(alloc);
    GSTACK_ASSERT(dci);
    rt_call([&] {
      dl_->add_pdsch(target_, *rbs, time);
      pdcch_->add(target_, *place, rnti, *dci, request.dl_tti.pdcch);
    });
    phy::PdschPdu& pdu = add_pdsch_pdu(request, rnti, *rbs, time, 2);
    pdu.tb_size_bytes = 50;
    request.tx_data.tbs.push_back(
        {.pdu_index = pdu.pdu_index, .tb = tb_block(0, pdu.tb_size_bytes).release()});
  };
  if (target_.sfn % 2 == 0 && target_.slot == 1) {
    send(SearchSpace::Type0, kSiRnti, phy::kVrbType0Css, kSib1PdschAlloc,
         [&](const PdschAlloc& alloc) {
           return pack_1_0_si(css_, {.pdsch = alloc, .rv = 0, .other_si = false});
         });
  }
  const PdschTime time = pdsch_time(*layout_, target_);
  if (time.field_1_0 != kNoRow && !has_csi_rs() && random_.chance(choice_.broadcast)) {
    const bool type0 = target_.sfn % 2 == 0 && target_.slot < 2 && random_.chance(0.5);
    send(type0 ? SearchSpace::Type0 : SearchSpace::Common, kPRnti, phy::kVrbCss, time.alloc,
         [&](PdschAlloc alloc) {
           alloc.time_alloc = time.field_1_0;
           return pack_1_0_paging(css_, {.has_short_message = false,
                                         .has_scheduling = true,
                                         .short_message = 0,
                                         .pdsch = alloc,
                                         .tb_scaling = 0});
         });
  }
}

bool RandomMac::schedule_pdsch(phy::DlSlotRequest& request, size_t ue) {
  Ue& at_ue = ues_[ue];
  const UeIndex index{static_cast<uint16_t>(ue)};
  const UeL2Config& config = at_ue.configs[at_ue.active];
  HarqEntity& entity = harq_->ue(index);
  const auto ack = rt_call([&] { return pucch_->find_ack(index, target_); });
  const std::optional<uint8_t> repeat = rt_call([&] { return entity.oldest_dl_repeat(); });
  const uint16_t free = entity.dl_free();
  seen_.no_ack_place += ack ? 0U : 1U;
  seen_.no_harq += !repeat && free == 0 ? 1U : 0U;
  if (!ack || (!repeat && free == 0)) return false;
  const PdschTime time = pdsch_time(*layout_, target_);
  const uint8_t row_1_1 = find_time_alloc(config.pdsch.alloc, time.alloc);
  const bool fallback = at_ue.fallback || row_1_1 == kNoRow || random_.chance(choice_.fallback);
  const auto level =
      static_cast<uint8_t>(fallback ? 4U << random_.below(2) : 2U << random_.below(3));
  const auto place = rt_call([&] {
    return fallback ? pdcch_->find_common(target_, SearchSpace::Common, level)
                    : pdcch_->find_ue(target_, index, level);
  });
  const auto rbs =
      draw_rbs(target_, time.alloc, fallback ? phy::kVrbCss : phy::kVrbDedicated, fallback);
  seen_.no_dci_place += place ? 0U : 1U;
  seen_.no_rbs += rbs ? 0U : 1U;
  if (!place || !rbs) return false;

  HarqTx tx{};
  if (repeat) {
    tx = rt_call([&] { return entity.repeat_dl(*repeat, target_); });
  } else {
    uint16_t choice = free;
    for (uint32_t skip = random_.below(static_cast<uint32_t>(std::popcount(free))); skip != 0;
         --skip) {
      choice = static_cast<uint16_t>(choice & (choice - 1));
    }
    const auto harq_id = static_cast<uint8_t>(std::countr_zero(choice));
    HarqTb tb{};
    tb.size_bytes = random_.between(16, 120);
    tx = rt_call([&] { return entity.start_dl(harq_id, target_, tb); });
    BufferPtr block = tb_block(new_tb(entity, false, harq_id), tb.size_bytes);
    rt_call([&] { entity.set_dl_block(harq_id, std::move(block)); });
    models_.at(entity.rnti())->start_dl_tb(harq_id);
  }
  const uint64_t serial = tbs_.at(TbKey{entity.owner(), false, tx.harq_id});
  seen_.max_dl_tx = std::max(seen_.max_dl_tx, ++n_dl_tx_[serial]);
  MaybeDci dci;
  if (fallback) {
    dci = pack_1_0(css_, {.pdsch = {.rb = rbs->vrb,
                                    .time_alloc = time.field_1_0,
                                    .vrb_interleaved = rbs->interleaved,
                                    .mcs = 5},
                          .ndi = tx.ndi,
                          .rv = tx.rv,
                          .harq_id = tx.harq_id,
                          .dai = ack->dai,
                          .tpc = 1,
                          .pucch_resource = ack->pucch_resource,
                          .harq_timing = ack->harq_timing});
    ++seen_.dci_1_0;
  } else {
    dci = pack_1_1(at_ue.sizes.dci_1_1, {.rb = rbs->vrb,
                                         .time_alloc = row_1_1,
                                         .mcs = 5,
                                         .ndi = tx.ndi,
                                         .rv = tx.rv,
                                         .harq_id = tx.harq_id,
                                         .dai = ack->dai,
                                         .tpc = 1,
                                         .pucch_resource = ack->pucch_resource,
                                         .harq_timing = ack->harq_timing,
                                         .antenna_ports = 0,
                                         .n_scid = 0});
    ++seen_.dci_1_1;
  }
  GSTACK_ASSERT(dci);
  rt_call([&] {
    pucch_->add_ack(index, *ack, tx.harq_id);
    dl_->add_pdsch(target_, *rbs, time.alloc);
    pdcch_->add(target_, *place, entity.rnti(), *dci, request.dl_tti.pdcch);
  });
  phy::PdschPdu& pdu = add_pdsch_pdu(request, entity.rnti(), *rbs, time.alloc, fallback ? 2 : 1);
  pdu.new_data = tx.new_data;
  pdu.rv = tx.rv;
  pdu.tb_size_bytes = entity.dl_tb(tx.harq_id).size_bytes;
  request.tx_data.tbs.push_back(
      {.pdu_index = pdu.pdu_index, .tb = entity.share_dl_block(tx.harq_id)});
  const auto busy = static_cast<uint32_t>(16 - std::popcount(entity.dl_free()));
  seen_.max_dl_busy = std::max(seen_.max_dl_busy, busy);
  ++seen_.dl_by_place[grid_place(target_)];
  return true;
}

void RandomMac::schedule_dl(phy::DlSlotRequest& request) {
  if (target_.sfn % 2 == 0 && target_.slot == 0) {
    request.dl_tti.ssb.push_back({.block_index = 0, .mib = 0});
  }
  schedule_broadcast(request);
  schedule_access(request);
  std::vector<size_t> order(choice_.n_ue);
  std::iota(order.begin(), order.end(), size_t{0});
  for (size_t i = order.size(); i > 1; --i) {
    std::swap(order[i - 1], order[random_.below(static_cast<uint32_t>(i))]);
  }
  for (const size_t ue : order) {
    if (request.dl_tti.pdsch.full()) break;
    if (ues_[ue].is_open(count_of(target_)) && random_.chance(choice_.dl_load)) {
      schedule_pdsch(request, ue);
    }
  }
}

// --- UL ----------------------------------------------------------------------------------------

bool RandomMac::schedule_pusch(phy::DlSlotRequest& request, size_t ue) {
  Ue& at_ue = ues_[ue];
  const UeIndex index{static_cast<uint16_t>(ue)};
  const UeL2Config& config = at_ue.configs[at_ue.active];
  HarqEntity& entity = harq_->ue(index);
  const auto chance = rt_call([&] { return next_ul_slot(*layout_, entity, target_, &config); });
  if (!chance || (!chance->last && random_.chance(0.6))) return false;
  const std::optional<uint8_t> repeat = rt_call([&] { return entity.oldest_ul_repeat(); });
  const uint16_t free_processes = entity.ul_free();
  if (!repeat && free_processes == 0) return false;
  const bool fallback = at_ue.fallback || chance->field_0_1 == kNoRow || !pucch_->has_srs(index) ||
                        random_.chance(choice_.fallback);
  const uint32_t cb_left = ul_->cb_left(chance->ul_slot);
  const uint32_t n_cb = repeat         ? entity.ul_tb(*repeat).n_cb
                        : cb_left == 0 ? 0
                                       : random_.between(1, std::min(cb_left, 14U));
  if (n_cb == 0 || n_cb > cb_left) return false;

  const RbMask free =
      rt_call([&] { return ul_->pusch_free(chance->ul_slot, entity, target_, !fallback); });
  const RbRange run = longest_run(free);
  if (run.n_rb == 0) return false;
  RbRange rb = run;
  if (random_.chance(0.7)) {
    rb.n_rb = static_cast<uint16_t>(random_.between(1, std::min<uint32_t>(run.n_rb, 30)));
    rb.start = static_cast<uint16_t>(run.start + random_.below(run.n_rb - rb.n_rb + 1U));
  }
  if (fallback && !to_riv(css_.ul, rb)) return false;  // the field is cut (2.4)
  const auto level =
      static_cast<uint8_t>(fallback ? 4U << random_.below(2) : 2U << random_.below(3));
  const auto place = rt_call([&] {
    return fallback ? pdcch_->find_common(target_, SearchSpace::Common, level)
                    : pdcch_->find_ue(target_, index, level);
  });
  if (!place) return false;

  HarqTx tx{};
  if (repeat) {
    tx = rt_call([&] { return entity.repeat_ul(*repeat, target_, chance->ul_slot); });
  } else {
    HarqTb tb{};
    tb.size_bytes = random_.between(16, 120);
    tb.ldpc_base_graph = 2;
    tb.n_cb = static_cast<uint8_t>(n_cb);
    const auto harq_id = static_cast<uint8_t>(std::countr_zero(free_processes));
    tx = rt_call([&] { return entity.start_ul(harq_id, target_, chance->ul_slot, tb); });
    new_tb(entity, true, harq_id);
  }
  models_.at(entity.rnti())
      ->offer_tb(count_of(chance->ul_slot), tbs_.at(TbKey{entity.owner(), true, tx.harq_id}));
  MaybeDci dci;
  if (fallback) {
    dci = pack_0_0(css_, {.rb = rb,
                          .time_alloc = chance->field_0_0,
                          .mcs = 5,
                          .ndi = tx.ndi,
                          .rv = tx.rv,
                          .harq_id = tx.harq_id,
                          .tpc = 1});
    ++seen_.dci_0_0;
  } else {
    dci = pack_0_1(at_ue.sizes.dci_0_1, {.rb = rb,
                                         .time_alloc = chance->field_0_1,
                                         .mcs = 5,
                                         .ndi = tx.ndi,
                                         .rv = tx.rv,
                                         .harq_id = tx.harq_id,
                                         .dai = pucch_->ul_dai(index, chance->ul_slot),
                                         .tpc = 1,
                                         .antenna_ports = 0,
                                         .n_scid = 0});
    ++seen_.dci_0_1;
  }
  GSTACK_ASSERT(dci);
  PuschGrant grant{};
  grant.rank = repeat ? PuschGrant::Rank::Repetition : PuschGrant::Rank::NewData;
  grant.entity = &entity;
  grant.granted_in = target_;
  grant.has_dai = !fallback;
  grant.n_cb = static_cast<uint8_t>(n_cb);
  grant.pdu.rnti = entity.rnti();
  grant.pdu.harq_id = tx.harq_id;
  grant.pdu.new_data = tx.new_data;
  grant.pdu.rv = tx.rv;
  grant.pdu.tb_size_bytes = entity.ul_tb(tx.harq_id).size_bytes;
  grant.pdu.ldpc_base_graph = entity.ul_tb(tx.harq_id).ldpc_base_graph;
  grant.pdu.freq = {
      .type = phy::kFreqAllocRange, .start_vrb = rb.start, .n_vrb = rb.n_rb, .vrb_bitmap = {}};
  grant.pdu.n_symbols = chance->alloc.n_symbols;
  rt_call([&] {
    ul_->add_pusch(chance->ul_slot, grant);
    pdcch_->add(target_, *place, entity.rnti(), *dci, request.ul_dci.pdcch);
  });
  return true;
}

void RandomMac::schedule_ul(phy::DlSlotRequest& request) {
  const uint32_t first = random_.below(static_cast<uint32_t>(choice_.n_ue));
  for (size_t i = 0; i < choice_.n_ue; ++i) {
    const size_t ue = (first + i) % choice_.n_ue;
    if (ues_[ue].is_open(count_of(target_)) && random_.chance(choice_.ul_load)) {
      schedule_pusch(request, ue);
    }
  }
}

// --- Random access -----------------------------------------------------------------------------

void RandomMac::end_access(size_t access) {
  HarqEntity& entity = harq_->ra(access);
  drop_tbs(entity);
  models_.erase(entity.rnti());
  rt_call([&] { entity.close(); });
  accesses_[access].state = Access::State::Free;
}

void RandomMac::schedule_access(phy::DlSlotRequest& request) {
  constexpr int64_t kContentionResolutionSlots = 128;  // sf64 (2.6)
  const PdschTime time = pdsch_time(*layout_, target_);
  for (size_t i = 0; i < kMaxRaHarq; ++i) {
    Access& access = accesses_[i];
    HarqEntity& entity = harq_->ra(i);
    // Dtx does not count as a transmission (2.3): without a limit in time the Msg3 of a UE that has
    // not got its RAR would be granted for ever.
    if (access.state != Access::State::Free &&
        count_of(target_) - access.started > kContentionResolutionSlots) {
      end_access(i);
      ++seen_.expired_accesses;
    }
    if (access.state == Access::State::Msg4) {
      schedule_msg4(request, entity);
    } else if (access.state == Access::State::Msg3 && entity.ul_repeat() != 0) {
      const auto chance = rt_call([&] { return next_ul_slot(*layout_, entity, target_, nullptr); });
      if (!chance) continue;
      const auto place =
          rt_call([&] { return pdcch_->find_common(target_, SearchSpace::Common, 4); });
      const auto rb =
          first_run(rt_call([&] { return ul_->pusch_free(chance->ul_slot, entity, target_); }), 2);
      if (!place || !rb || ul_->cb_left(chance->ul_slot) == 0 || !to_riv(css_.ul, *rb)) continue;
      const HarqTx tx = rt_call([&] { return entity.repeat_ul(0, target_, chance->ul_slot); });
      const MaybeDci dci = pack_0_0(css_, {.rb = *rb,
                                           .time_alloc = chance->field_0_0,
                                           .mcs = 0,
                                           .ndi = false,
                                           .rv = tx.rv,
                                           .harq_id = 0,
                                           .tpc = 1});
      GSTACK_ASSERT(dci);
      PuschGrant grant{};
      grant.rank = PuschGrant::Rank::Msg3;
      grant.entity = &entity;
      grant.granted_in = target_;
      grant.n_cb = 1;
      grant.pdu.rnti = entity.rnti();
      grant.pdu.new_data = tx.new_data;
      grant.pdu.rv = tx.rv;
      grant.pdu.tb_size_bytes = kMsg3Bytes;
      grant.pdu.ldpc_base_graph = 2;
      grant.pdu.freq = {
          .type = phy::kFreqAllocRange, .start_vrb = rb->start, .n_vrb = 2, .vrb_bitmap = {}};
      grant.pdu.n_symbols = 14;
      rt_call([&] {
        ul_->add_pusch(chance->ul_slot, grant);
        pdcch_->add(target_, *place, entity.rnti(), *dci, request.ul_dci.pdcch);
      });
    } else if (access.state == Access::State::Free && !has_csi_rs() &&
               random_.chance(choice_.random_access / 4)) {
      // RAR
      const auto& rows = layout_->timing.dl_at(target_).msg3_rows;
      if (rows.empty()) continue;
      const uint8_t row = rows[random_.below(static_cast<uint32_t>(rows.size()))];
      const SlotPoint ul_slot = target_ + (choice_.cell.pusch_alloc[row].k + kMsg3Delta);
      const auto place =
          rt_call([&] { return pdcch_->find_common(target_, SearchSpace::Common, 8); });
      const auto rbs = draw_rbs(target_, time.alloc, phy::kVrbCss, true);
      const auto rb =
          first_run(rt_call([&] { return ul_->pusch_free(ul_slot, entity, target_); }), 2);
      if (!place || !rbs || !rb || ul_->cb_left(ul_slot) == 0) continue;
      const Rnti rnti = next_rnti();
      const MaybeDci dci = pack_1_0_ra(css_, {.pdsch = {.rb = rbs->vrb,
                                                        .time_alloc = time.field_1_0,
                                                        .vrb_interleaved = rbs->interleaved,
                                                        .mcs = 0},
                                              .tb_scaling = 0});
      GSTACK_ASSERT(dci);
      HarqTb tb{};
      tb.size_bytes = kMsg3Bytes;
      tb.ldpc_base_graph = 2;
      tb.n_cb = 1;
      PuschGrant grant{};
      const HarqTx tx = rt_call([&] {
        entity.open(rnti, 1, 1, 4);
        return entity.start_ul(0, target_, ul_slot, tb);
      });
      grant.rank = PuschGrant::Rank::Msg3;
      grant.entity = &entity;
      grant.granted_in = target_;
      grant.n_cb = 1;
      grant.pdu.rnti = rnti;
      grant.pdu.new_data = tx.new_data;
      grant.pdu.tb_size_bytes = kMsg3Bytes;
      grant.pdu.ldpc_base_graph = 2;
      grant.pdu.freq = {
          .type = phy::kFreqAllocRange, .start_vrb = rb->start, .n_vrb = 2, .vrb_bitmap = {}};
      grant.pdu.n_symbols = 14;
      rt_call([&] {
        dl_->add_pdsch(target_, *rbs, time.alloc);
        ul_->add_pusch(ul_slot, grant);
        pdcch_->add(target_, *place, kRaRnti, *dci, request.dl_tti.pdcch);
      });
      phy::PdschPdu& pdu = add_pdsch_pdu(request, kRaRnti, *rbs, time.alloc, 2);
      pdu.tb_size_bytes = 9;
      request.tx_data.tbs.push_back({.pdu_index = pdu.pdu_index, .tb = tb_block(0, 9).release()});
      models_[rnti] =
          std::make_unique<UeModel>(choice_.cell, nullptr, rnti, choice_.air, random_, findings);
      models_[rnti]->offer_tb(count_of(ul_slot), new_tb(entity, true, 0));
      rars_[count_of(target_)].push_back(
          {.tc_rnti = rnti, .ul_slot = count_of(ul_slot), .rb = *rb});
      access.state = Access::State::Msg3;
      access.started = count_of(target_);
    }
    if (request.dl_tti.pdsch.full()) return;
  }
  for (size_t ue = 0; ue < choice_.n_ue; ++ue) {
    if (ues_[ue].present && ues_[ue].waits_for_msg4 && !request.dl_tti.pdsch.full()) {
      schedule_msg4(request, harq_->ue(UeIndex{static_cast<uint16_t>(ue)}));
    }
  }
}

// AddUe comes before the CcchResponse, so Msg4 with an RRCSetup is in the HARQ of the UE; an
// RRCReject stays in that of the random access.
void RandomMac::on_msg3(size_t access) {
  ++seen_.msg3;
  size_t ue = 0;
  while (ue < choice_.n_ue && ues_[ue].present) ++ue;
  if (ue == choice_.n_ue || random_.chance(0.3)) {
    accesses_[access].state = Access::State::Msg4;
    return;
  }
  HarqEntity& entity = harq_->ra(access);
  const Rnti rnti = entity.rnti();
  rt_call([&] { entity.close_bound(); });
  accesses_[access].state = Access::State::Free;
  add_ue(ue, rnti);
  ues_[ue].waits_for_msg4 = true;
  models_.at(rnti)->compare_all_from(std::numeric_limits<int64_t>::max());
}

bool RandomMac::schedule_msg4(phy::DlSlotRequest& request, HarqEntity& entity) {
  if (entity.dl_free() == 0 && entity.dl_repeat() == 0) return false;
  if ((entity.dl_free() & 1U) == 0 && entity.dl_repeat() == 0) return false;  // on the way
  const PdschTime time = pdsch_time(*layout_, target_);
  const uint8_t level = random_.chance(0.5) ? 4 : 8;
  const auto place =
      rt_call([&] { return pdcch_->find_common(target_, SearchSpace::Common, level); });
  if (!place) return false;
  const auto ack = rt_call([&] { return pucch_->find_common_ack(target_, place->first_cce); });
  const auto rbs = draw_rbs(target_, time.alloc, phy::kVrbCss, true);
  if (!ack || !rbs) return false;
  HarqTx tx{};
  if (entity.dl_repeat() != 0) {
    tx = rt_call([&] { return entity.repeat_dl(0, target_); });
  } else {
    HarqTb tb{};
    tb.size_bytes = 90;
    tx = rt_call([&] { return entity.start_dl(0, target_, tb); });
    BufferPtr block = tb_block(new_tb(entity, false, 0), tb.size_bytes);
    rt_call([&] { entity.set_dl_block(0, std::move(block)); });
    models_.at(entity.rnti())->start_dl_tb(0);
  }
  const MaybeDci dci = pack_1_0(css_, {.pdsch = {.rb = rbs->vrb,
                                                 .time_alloc = time.field_1_0,
                                                 .vrb_interleaved = rbs->interleaved,
                                                 .mcs = 0},
                                       .ndi = tx.ndi,
                                       .rv = tx.rv,
                                       .harq_id = 0,
                                       .dai = 0,
                                       .tpc = 1,
                                       .pucch_resource = ack->pucch_resource,
                                       .harq_timing = ack->harq_timing});
  GSTACK_ASSERT(dci);
  rt_call([&] {
    pucch_->add_common_ack(entity, *ack, 0);
    dl_->add_pdsch(target_, *rbs, time.alloc);
    pdcch_->add(target_, *place, entity.rnti(), *dci, request.dl_tti.pdcch);
  });
  phy::PdschPdu& pdu = add_pdsch_pdu(request, entity.rnti(), *rbs, time.alloc, 2);
  pdu.new_data = tx.new_data;
  pdu.rv = tx.rv;
  pdu.tb_size_bytes = entity.dl_tb(0).size_bytes;
  request.tx_data.tbs.push_back({.pdu_index = pdu.pdu_index, .tb = entity.share_dl_block(0)});
  return true;
}

void RandomMac::on_msg4(HarqEntity& entity, bool delivered) {
  seen_.msg4_delivered += delivered ? 1U : 0U;
  const HarqOwner owner = entity.owner();
  if (owner.kind == HarqOwner::Kind::RandomAccess) {
    end_access(owner.index);
  } else if (!delivered) {
    remove_ue(owner.index);
  } else {
    Ue& ue = ues_[owner.index];
    ue.waits_for_msg4 = false;
    UeModel& at_model = *models_.at(entity.rnti());
    at_model.apply(ue.configs[ue.active]);
    at_model.set_periodic(&ue.configs[ue.active], count_of(target_));
    at_model.compare_all_from(count_of(target_) + kPlanned);
  }
}

// --- The tick ----------------------------------------------------------------------------------

void RandomMac::check_ul(const phy::UlTtiRequest& request) {
  auditor.check(request);
  uint32_t n_cb = 0;
  uint32_t last_rank = 0;
  for (const phy::PuschPdu& pdu : request.pusch) {
    const auto grants = ul_->pusch_in(request.slot);
    const auto grant = std::find_if(grants.begin(), grants.end(), [&](const PuschGrant& candidate) {
      return candidate.pdu.rnti == pdu.rnti && candidate.is_valid();
    });
    if (grant == grants.end()) {
      findings.add("a PuschPdu without a grant");
      continue;
    }
    granted_in_[pdu.handle] = count_of(grant->granted_in);
    n_cb += grant->n_cb;
    // 2.4: Msg3, with UCI, repetitions, new data
    const uint32_t rank = grant->rank == PuschGrant::Rank::Msg3         ? 0
                          : pdu.uci.harq_bits + pdu.uci.csi1_bits > 0   ? 1
                          : grant->rank == PuschGrant::Rank::Repetition ? 2
                                                                        : 3;
    if (rank < last_rank) findings.add("PUSCHs in the wrong order");
    last_rank = rank;
  }
  seen_.max_cb_in_slot = std::max(seen_.max_cb_in_slot, n_cb);
  if (n_cb > choice_.max_cb) findings.add("more code blocks than ul_max_cb_per_slot");
  // The table of 2.3 for 7D1S2U and a lead of 2 slots
  if (!request.pusch.empty() && slot_distance(request.pusch_due, request.slot) != 5) {
    findings.add("pusch_due is not slot + 5");
  }
  releases_[count_of(request.slot)].assign(request.harq_release.begin(),
                                           request.harq_release.end());
}

// Two UEs must never have the same RE and cyclic shift, even if one of them has missed DCIs or the
// gNB asks for something else: what the ReAuditor sees are only the requests of the gNB.
void RandomMac::check_air(int64_t slot) {
  struct Use {
    uint32_t cyclic_shifts = 0;
    Rnti rnti = 0;  // the last one
  };
  std::vector<Use> uses(size_t{choice_.cell.phy.carrier_n_rb} * kSymbolsPerSlot);
  const auto put = [&](Rnti rnti, uint32_t rb, uint32_t symbol, uint32_t cyclic_shifts) {
    Use& use = uses.at(size_t{rb} * kSymbolsPerSlot + symbol);
    if ((use.cyclic_shifts & cyclic_shifts) != 0) {
      findings.add("slot " + std::to_string(slot) + ": RNTI " + std::to_string(use.rnti) + " and " +
                   std::to_string(rnti) + " both send in RB " + std::to_string(rb) + ", symbol " +
                   std::to_string(symbol));
    }
    use = {.cyclic_shifts = use.cyclic_shifts | cyclic_shifts, .rnti = rnti};
  };
  for (const auto& [rnti, model] : models_) {
    const auto sent = model->sent(slot);
    if (!sent) continue;
    ++seen_.sent;
    if (sent->is_pusch) {
      for (uint32_t i = 0; i < sent->rb.n_rb * kSymbolsPerSlot; ++i) {
        put(rnti, sent->rb.start + i / kSymbolsPerSlot, i % kSymbolsPerSlot, 0xFFF);
      }
      continue;
    }
    const phy::PucchPdu& pucch = sent->pucch;
    for (uint32_t i = 0; i < pucch.n_symbols; ++i) {
      const uint32_t first = i == 0 ? pucch.start_prb : pucch.second_hop_prb;
      for (uint32_t rb = first; rb < first + pucch.n_rb; ++rb) {
        put(rnti, rb, pucch.start_symbol + i, sent->cyclic_shifts);
      }
    }
  }
}

void RandomMac::run(int64_t n_slots) {
  const phy::TddPattern& tdd = choice_.cell.phy.tdd;
  for (int64_t i = 0; i < n_slots; ++i) {
    phy::SlotIndication tick{};
    GSTACK_ASSERT(l1_.wait(tick) == IPhyPort::Wake::Tick);
    target_ = tick.target;
    take_results();
    const int64_t past = count_of(l1_.on_air()) - 1;
    if (past % tdd.period_slots >= tdd.period_slots - tdd.ul_slots) {
      check_air(past);
      for (const auto& [rnti, model] : models_) model->finish_slot(past);
    }
    draw_events();
    rt_call([&] {
      dl_->advance(target_);
      pucch_->advance(target_);
    });
    const uint32_t slot = target_.slot % tdd.period_slots;
    if (slot <= tdd.dl_slots) {
      auto request = std::make_unique<phy::DlSlotRequest>();
      request->dl_tti.slot = request->ul_dci.slot = request->tx_data.slot = target_;
      schedule_dl(*request);
      schedule_ul(*request);
      auditor.check(*request);
      GSTACK_ASSERT(l1_.send_dl(*request));
    }
    if (slot >= tdd.dl_slots) {
      phy::UlTtiRequest request{};
      rt_call([&] { pucch_->build(target_, request); });
      if (target_.slot == layout_->prach.slot) {
        request.prach.push_back({.format = phy::kPrachFormatA2,
                                 .start_symbol = 9,
                                 .n_occasions_time = 1,
                                 .fd_occasion = 0});
      }
      check_ul(request);
      GSTACK_ASSERT(l1_.send_ul(request));
    }
    l1_.yield();
    seen_.max_records = std::max(seen_.max_records, static_cast<uint32_t>(harq_->open_records()));
    if (i % 1000 == 0) {
      forget_before(reported_lost_, count_of(target_) - 1000);
      std::erase_if(granted_in_,
                    [&](const auto& item) { return item.second < count_of(target_) - 1000; });
    }
  }
}

}  // namespace gstack::ran::test
