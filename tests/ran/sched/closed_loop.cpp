#include "tests/ran/sched/closed_loop.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <limits>
#include <utility>

#include "common/rt/guard.h"
#include "ran/mac/pdu/lcid.h"
#include "ran/mac/tables/bsr.h"
#include "ran/mac/tables/mcs.h"
#include "tests/ran/grid/test_cell.h"

namespace gstack::ran::test {
namespace {

constexpr int64_t kLead = 3;  // dl_lead_slots + 1: the slot that a tick schedules
constexpr uint32_t kFullQueue = 300'000, kPacket = 1500;
constexpr uint32_t kPartHeader = 6;  // MAC and RLC
constexpr double kStepNs = 260.42;

double db(double ratio) { return 10 * std::log10(ratio); }
double to_ratio(double decibel) { return std::pow(10, decibel / 10); }

// SNR for an error rate of 0.1
double needed_snr_db(uint8_t qam_order, double code_rate) {
  const double gap = qam_order == 2 ? 1.0 : qam_order == 4 ? 2.0 : qam_order == 6 ? 3.0 : 4.0;
  const double bits = qam_order * code_rate;
  return db(std::exp2(bits) - 1) + gap + 0.6 * std::sin(17 * bits);
}
// Falls by a factor of 10 within less than 0.5 dB, like the codes of tests/vectors/decoders.
double error_rate(double snr_db, double needed_db) {
  return 1 / (1 + std::exp(6 * (snr_db - needed_db) + std::log(9.0)));
}
// The same for a DCI of 40 bits and more, by aggregation level
double dci_error_rate(double snr_db, uint8_t level) {
  const double needed = level <= 2 ? 1.0 : level == 4 ? -2.3 : -5.3;
  return 1 / (1 + std::exp(4 * (snr_db - needed) + std::log(99.0)));
}

double delta_tf(uint8_t qam_order, double code_rate) {
  return db(std::exp2(1.25 * qam_order * code_rate) - 1);
}

double rate_of(ModCod modcod) { return modcod.code_rate_x10240 / 10240.0; }

// DMRS symbols, TS 38.211 V17.11.0 Table 7.4.1.1.2-3: one in the special slot; in a whole slot as
// many more as dmrs-AdditionalPosition says, which is pos2 for DCI 1_0
uint32_t n_pdsch_dmrs(const TimeAlloc& alloc, uint8_t additional_pos) {
  return alloc.start_symbol + alloc.n_symbols < 8 ? 1 : 1U + additional_pos;
}

uint8_t buffer_index(uint64_t bytes) {
  uint8_t index = 0;
  while (index < 254 && long_bsr_bytes(index) < bytes) {
    ++index;
  }
  return index;
}

}  // namespace

// --- Set-up --------------------------------------------------------------------------------------

Flow signalling(Lcid srb) {
  Flow flow{};
  flow.channel.lcid = srb;
  flow.channel.priority = srb == 1 ? 1 : 3;
  return flow;
}
Flow voice(DrbId drb, uint32_t packet_bytes, bool dl, bool ul) {
  Flow flow{};
  flow.channel.lcid = drb_lcid(drb);
  flow.channel.drb = drb;
  flow.channel.priority = 5;
  flow.channel.lcg = 2;
  const uint64_t rate = uint64_t{packet_bytes} * 8 * 50;
  flow.channel.qos = {.five_qi = 1,
                      .priority_level = 20,
                      .gbr = true,
                      .notification_control = false,
                      .an_pdb_ms = 80,
                      .averaging_ms = 2000,
                      .per_scalar = 1,
                      .per_exponent = 2,
                      .gfbr_dl = rate,
                      .gfbr_ul = rate,
                      .mfbr_dl = 2 * rate,
                      .mfbr_ul = 2 * rate};
  flow.dl = dl ? Traffic::Periodic : Traffic::None;
  flow.ul = ul ? Traffic::Periodic : Traffic::None;
  flow.packet_bytes = packet_bytes;
  flow.period_slots = 40;
  return flow;
}
Flow best_effort(DrbId drb, Traffic dl, Traffic ul, uint8_t five_qi, uint8_t priority_level) {
  Flow flow{};
  flow.channel.lcid = drb_lcid(drb);
  flow.channel.drb = drb;
  flow.channel.priority = 12;
  flow.channel.lcg = 4;
  flow.channel.qos = {.five_qi = five_qi,
                      .priority_level = priority_level,
                      .gbr = false,
                      .notification_control = false,
                      .an_pdb_ms = 280,
                      .averaging_ms = 0,
                      .per_scalar = 1,
                      .per_exponent = 6,
                      .gfbr_dl = 0,
                      .gfbr_ul = 0,
                      .mfbr_dl = 0,
                      .mfbr_ul = 0};
  flow.dl = dl;
  flow.ul = ul;
  flow.packet_bytes = 400;
  flow.period_slots = 40;
  return flow;
}

ClosedLoop::ClosedLoop(const LoopSetup& setup)
    : setup_(setup),
      engine_(setup.seed),
      auditor_(make_test_cell(
          {.n_rb = setup.n_rb, .ssb_on_rb = false, .phys_cell_id = setup.phys_cell_id})),
      ues_(setup.ues.size()),
      seen_(setup.ues.size()) {
  CellConfig cell =
      make_test_cell({.n_rb = setup.n_rb, .ssb_on_rb = false, .phys_cell_id = setup.phys_cell_id});
  cell.p0_nominal_pusch_dbm = -96;
  cell.p0_nominal_pucch_dbm = -100;
  mac_ = {.ul_proactive_grant = setup.proactive,
          .ul_max_cb_per_slot = setup.max_cb,
          .rlf_dtx_count = 100,
          .pf_time_constant_ms = 100,
          .olla_step_db = 0.5F,
          .olla_target_bler = 0.1F};
  layout_ = std::make_unique<CellLayout>(make_cell_layout(cell).value());
  tbs_ = std::make_unique<TbsTable>();
  harq_ = std::make_unique<Harq>();
  dl_grid_ = std::make_unique<DlGrid>(*layout_);
  ul_grid_ = std::make_unique<UlGrid>(*layout_, mac_.ul_max_cb_per_slot);
  pdcch_ = std::make_unique<PdcchAllocator>(*layout_, *dl_grid_);
  pucch_ = std::make_unique<PucchAllocator>(*layout_, *ul_grid_, *harq_);
  scheduler_ = std::make_unique<Scheduler>(
      Scheduler::Parts{*layout_, mac_, *tbs_, *harq_, *dl_grid_, *ul_grid_, *pdcch_, *pucch_},
      policy_);
  if (setup.ghost_preambles != 0 || setup.connections) {
    constexpr uint32_t kBlockBytes = 4096;
    constexpr uint32_t kBlocks = 64;
    block_memory_.resize(BufferPool::required_bytes(kBlockBytes, kBlocks));
    blocks_ = BufferPool::create("closed_loop", kBlockBytes, kBlocks, block_memory_).value();
    blocks_->bind_owner();
    common_pdsch_ = std::make_unique<CommonPdsch>(*layout_, *tbs_, *dl_grid_, *pdcch_, *blocks_);
    ra_ = std::make_unique<RandomAccess>(*layout_, *tbs_, *common_pdsch_, *pdcch_, *ul_grid_,
                                         *pucch_, *harq_);
    ra_->set_admission({.ra_enabled = true, .backoff_index = 0xFF});
  }
  dl_grid_->advance(slot_point(kLead - 1));
  pucch_->advance(slot_point(kLead - 1));

  for (size_t i = 0; i < ues_.size(); ++i) {
    Ue& ue = ues_[i];
    ue.setup = setup.ues[i];
    ue.rnti = static_cast<Rnti>(kFirstRefreshRnti + 7 * i);
    ue.config = make_test_ue(cell, static_cast<uint8_t>(i));
    ue.config.pdsch.mcs_table = ue.setup.dl_qam256 ? McsTable::Qam256 : McsTable::Qam64;
    ue.config.pdsch.dmrs_additional_pos = ue.setup.dl_additional_pos;
    ue.config.pusch.mcs_table = ue.setup.ul_qam256 ? McsTable::Qam256 : McsTable::Qam64;
    ue.config.pusch.delta_mcs = ue.setup.delta_mcs;
    ue.config.pusch.dmrs_additional_pos = ue.setup.ul_one_dmrs ? 0 : 1;
    ue.config.sched.ambr_dl = ue.setup.ambr_dl;
    ue.config.sched.ambr_ul = ue.setup.ambr_ul;
    ue.config.sched.time_alignment_ms = 10240;
    for (const Flow& flow : ue.setup.flows) {
      ue.config.channels.push_back(flow.channel);
      ue.dl[flow.channel.lcid];
      ue.ul[flow.channel.lcid];
    }
    ue.sizes = dci_sizes(cell, ue.config).value();
    const auto index = UeIndex{static_cast<uint16_t>(i)};
    harq_->ue(index).open(ue.rnti, ue.setup.dl_processes, 16, ue.config.harq.max_tx);
    pdcch_->set_ue(index, ue.rnti, ue.config.pdcch);
    pucch_->set_ue(index, ue.config, nullptr);
    scheduler_->add_ue({index, 1}, ue.config, slot_point(0));
    scheduler_->set_config(index, ue.config, false);
  }
}
ClosedLoop::~ClosedLoop() = default;

void ClosedLoop::set_fallback(size_t ue, bool fallback_only) {
  scheduler_->set_config(UeIndex{static_cast<uint16_t>(ue)}, ues_[ue].config, fallback_only);
}

void ClosedLoop::set_traffic(size_t ue, Traffic dl, Traffic ul) {
  for (Flow& flow : ues_[ue].setup.flows) {
    if (flow.channel.drb != 0) {
      flow.dl = dl;
      flow.ul = ul;
    }
  }
}

void ClosedLoop::release_periodic(size_t ue) {
  pucch_->release_periodic(UeIndex{static_cast<uint16_t>(ue)});
}

void ClosedLoop::connect(size_t index, int64_t reply_slots) {
  const auto ue_index = UeIndex{static_cast<uint16_t>(index)};
  Ue& ue = ues_[index];
  scheduler_->remove_ue(ue_index);
  pucch_->remove_ue(ue_index);
  if (ue.by_random_access) {
    ra_->remove_ue(ue_index);
  } else {
    harq_->ue(ue_index).close();
  }
  ue.rnti = 0;
  ue.is_away = true;
  ue.dl_tbs = {};
  ue.dl_harq = {};
  ue.ul_harq = {};
  ue.answers.clear();
  ue.grants.clear();
  ue.dl.clear();
  ue.ul.clear();
  for (const LogicalChannelConfig& channel : ue.config.channels) {
    ue.dl[channel.lcid];
    ue.ul[channel.lcid];
  }
  ue.pusch_f = ue.pucch_g = 0;
  ue.wants_grant = false;
  run(10);  // what was on the way for its old C-RNTI
  connection_ = Connection{.ue = index, .reply_slots = reply_slots};
}

void ClosedLoop::take_msg3(const phy::CrcEntry& entry, const CrcResult& crc, int64_t tick) {
  std::vector<uint8_t> tb = {kUlLcidCcch, 1, 2, 3, 4, 5, 6, kLcidPadding};
  tb.resize(connection_->msg3_bytes, 0);
  const RxDataResult data = harq_->on_rx_data(
      {.handle = entry.handle, .rnti = entry.rnti, .harq_id = crc.harq_id, .tb = {}});
  const Msg3 msg3 = ra_->on_msg3(data, tb);
  if (msg3.kind != Msg3::Kind::Ccch || msg3.tc_rnti != entry.rnti) {
    complain(tick, connection_->ue, "Msg3 that nobody understands");
  }
  connection_->reply_at = tick + connection_->reply_slots;
}

// AddUe and the RRCSetup
void ClosedLoop::send_rrc_setup() {
  const size_t index = connection_->ue;
  const auto ue_index = UeIndex{static_cast<uint16_t>(index)};
  Ue& ue = ues_[index];
  connection_.reset();
  constexpr size_t kSetupBytes = 150;
  BufferPtr sdu = blocks_->try_acquire();
  sdu.set_window(0, kSetupBytes);
  std::fill_n(sdu.bytes().begin(), kSetupBytes, uint8_t{0x5A});
  ra_->add_ue(ue_index, ue.rnti, ue.config.harq);
  pdcch_->set_ue(ue_index, ue.rnti, ue.config.pdcch);
  pucch_->set_ue(ue_index, ue.config, nullptr);
  scheduler_->add_ue({ue_index, 1}, ue.config, slot_point(tick_ + kLead));
  ra_->answer_ccch({.tc_rnti = ue.rnti, .release_rnti = false, .sdu = sdu.release()});
  ue.by_random_access = true;
  ue.is_away = false;
}

void ClosedLoop::reestablish(size_t index) {
  const auto ue_index = UeIndex{static_cast<uint16_t>(index)};
  Ue& ue = ues_[index];
  ue.rnti = static_cast<Rnti>(ue.rnti + 1);
  harq_->ue(ue_index).reset(ue.rnti);
  harq_->ue(ue_index).set_processes(kDefaultDlProcesses, 16);
  pdcch_->set_ue(ue_index, ue.rnti, ue.config.pdcch);
  pucch_->remove_ue(ue_index);
  scheduler_->release_config(ue_index, slot_point(tick_ + kLead));
  ue.bare_until = std::numeric_limits<int64_t>::max();
  ue.dl_harq = {};
  ue.ul_harq = {};
  ue.answers.clear();
  ue.grants.clear();
  ue.pusch_f = ue.pucch_g = 0;
  ue.wants_grant = false;
}

void ClosedLoop::complete_reconfiguration(size_t index) {
  const auto ue_index = UeIndex{static_cast<uint16_t>(index)};
  Ue& ue = ues_[index];
  harq_->ue(ue_index).set_processes(ue.setup.dl_processes, 16);
  pucch_->set_ue(ue_index, ue.config, nullptr);
  scheduler_->set_config(ue_index, ue.config, false);
  ue.bare_until = tick_ + kLead;  // the first slot that is still to be scheduled
}

// The timer expires: all HARQ buffers are empty then, but the NDIs stay (TS 38.321 V17.15.0 5.2).
void ClosedLoop::flush(Ue& ue) {
  for (DlProcess& process : ue.dl_harq) {
    process.snr = 0;
  }
  for (UlProcess& process : ue.ul_harq) {
    process.emptied = true;
    process.full = false;
  }
  ue.grants.clear();
  ue.answers.clear();
}

void ClosedLoop::lose_timing(size_t index, bool ue_too) {
  const auto ue_index = UeIndex{static_cast<uint16_t>(index)};
  harq_->ue(ue_index).release_ul_and_repeat_dl();
  scheduler_->on_ul_released(ue_index);
  if (ue_too) {
    flush(ues_[index]);
  }
}

void ClosedLoop::return_by_random_access(size_t index, bool is_aligned) {
  const auto ue_index = UeIndex{static_cast<uint16_t>(index)};
  Ue& ue = ues_[index];
  // TS 38.321 V17.15.0 5.4.2.1: the grant of the RAR is for process 0.
  ue.ul_harq[0].full = true;
  ue.ul_harq[0].tb = {};
  ue.ul_harq[0].delivered = false;  // a repeated Msg3 has nothing that could do harm
  ue.awaits_grant_since = tick_;
  ue.answered_after = -1;
  ue.unhelpful_grants = 0;
  ue.is_aligned = is_aligned;
  if (!is_aligned) {
    flush(ue);
  }
  harq_->ue(ue_index).release_ul(0);  // RandomAccess::on_msg3()
  scheduler_->on_random_access(ue_index, {}, slot_point(tick_ + kLead));
}

void ClosedLoop::restart_counters() {
  for (UeSeen& seen : seen_) {
    seen = {};
  }
  counted_slots_ = 0;
  max_cb_ = 0;
  tick_ns.clear();
}

void ClosedLoop::complain(int64_t slot, size_t ue, const std::string& text) {
  if (findings_.size() < 50) {
    findings_.push_back("slot " + std::to_string(slot) + ", UE " + std::to_string(ue) + ": " +
                        text);
  }
}

void ClosedLoop::run(int64_t n_slots) {
  if (measure) {
    tick_ns.reserve(tick_ns.size() + static_cast<size_t>(n_slots));
  }
  for (int64_t end = tick_ + n_slots; tick_ < end; ++tick_, ++counted_slots_) {
    if (tick_ > 0) {
      air(tick_ - 1);
    }
    tick(tick_);
  }
}

// --- Traffic -------------------------------------------------------------------------------------

void ClosedLoop::add_dl_packet(size_t ue, Lcid lcid, uint32_t bytes) {
  Queue& queue = ues_[ue].dl.at(lcid);
  queue.packets.push_back({.arrival = tick_, .bytes = bytes, .left = bytes});
  queue.bytes += bytes;
}

void ClosedLoop::add_ul_packet(size_t index, Lcid lcid, uint32_t bytes) {
  Ue& ue = ues_[index];
  // Regular BSR, TS 38.321 V17.15.0 5.4.5: data of a higher priority than all that waits
  const auto priority_of = [&](Lcid wanted) {
    for (const LogicalChannelConfig& channel : ue.config.channels) {
      if (channel.lcid == wanted) {
        return channel.priority;
      }
    }
    return uint8_t{0xFF};
  };
  bool is_highest = true;
  for (const auto& [other, queue] : ue.ul) {
    is_highest &= queue.bytes == 0 || priority_of(lcid) < priority_of(other);
  }
  ue.wants_grant |= is_highest;
  Queue& queue = ue.ul.at(lcid);
  queue.packets.push_back({.arrival = tick_, .bytes = bytes, .left = bytes});
  queue.bytes += bytes;
}

void ClosedLoop::arrive(Ue& ue, int64_t slot) {
  const auto index = static_cast<size_t>(&ue - ues_.data());
  for (const Flow& flow : ue.setup.flows) {
    const Lcid lcid = flow.channel.lcid;
    const bool due =
        flow.period_slots != 0 &&
        (slot + 7 * static_cast<int64_t>(index)) % static_cast<int64_t>(flow.period_slots) == 0;
    if (flow.dl == Traffic::Periodic && due) {
      add_dl_packet(index, lcid, flow.packet_bytes);
    }
    if (flow.ul == Traffic::Periodic && due) {
      add_ul_packet(index, lcid, flow.packet_bytes);
    }
    while (flow.dl == Traffic::Full && ue.dl[lcid].bytes < kFullQueue) {
      add_dl_packet(index, lcid, kPacket);
    }
    while (flow.ul == Traffic::Full && ue.ul[lcid].bytes < kFullQueue) {
      add_ul_packet(index, lcid, kPacket);
    }
  }
  constexpr int64_t kRetxBsrSlots = 160;  // 80 ms (2.8)
  const bool waits = std::any_of(ue.ul.begin(), ue.ul.end(),
                                 [](const auto& entry) { return entry.second.bytes != 0; });
  if (waits && slot - ue.last_report >= kRetxBsrSlots) {
    ue.wants_grant = true;
    ue.last_report = slot;
  }
}

// A MAC PDU in the order of the priorities; used: bytes that CEs take
ClosedLoop::Tb ClosedLoop::fill(std::map<Lcid, Queue>& queues, const UeL2Config& config,
                                uint32_t size, uint32_t used) {
  std::vector<const LogicalChannelConfig*> order;
  for (const LogicalChannelConfig& channel : config.channels) {
    order.push_back(&channel);
  }
  std::sort(order.begin(), order.end(),
            [](const auto* a, const auto* b) { return a->priority < b->priority; });
  Tb tb;
  tb.size = size;
  for (const LogicalChannelConfig* channel : order) {
    Queue& queue = queues[channel->lcid];
    while (!queue.packets.empty() && used + kPartHeader < size) {
      Packet& packet = queue.packets.front();
      const uint32_t bytes = std::min(packet.left, size - used - kPartHeader);
      Part part{.lcid = channel->lcid, .bytes = bytes};
      packet.left -= bytes;
      queue.bytes -= bytes;
      used += bytes + kPartHeader;
      if (packet.left == 0) {
        part.completes = packet.arrival;
        queue.packets.pop_front();
      }
      tb.parts.push_back(part);
    }
  }
  return tb;
}

void ClosedLoop::deliver(LinkSeen& seen, const Tb& tb, int64_t slot) {
  for (const Part& part : tb.parts) {
    seen.bytes += part.bytes;
    seen.flow_bytes[part.lcid] += part.bytes;
    if (part.completes >= 0) {
      std::vector<double>& delays = seen.delay_ms[part.lcid];
      if (delays.size() < 100'000) {
        delays.push_back(0.5 * static_cast<double>(slot + 1 - part.completes));
      }
    }
  }
}

// --- On the air ----------------------------------------------------------------------------------

void ClosedLoop::air(int64_t slot) {
  std::normal_distribution<> normal;
  for (size_t i = 0; i < ues_.size(); ++i) {
    Ue& ue = ues_[i];
    constexpr double kPace = 1.0 / 200;  // coherence time 100 ms
    ue.fade += -kPace * ue.fade + ue.setup.fading_db * std::sqrt(2 * kPace) * normal(engine_);
    ue.offset_ns += ue.setup.drift_ns_per_s * 0.5e-3;
    if (const auto change = ue.timing_changes.find(slot); change != ue.timing_changes.end()) {
      ue.offset_ns -= (change->second - 31) * kStepNs;
      ue.timing_changes.erase(change);
    }
    if (ue.configured_at != 0 && slot == ue.configured_at) {
      add_ul_packet(i, 1, 100);  // RRCSetupComplete
    }
    seen_[i].worst_offset_ns = std::max(seen_[i].worst_offset_ns, std::abs(ue.offset_ns));
  }
  if (const auto request = dl_requests_.find(slot); request != dl_requests_.end()) {
    if (chance(setup_.lost_dl_slots)) {
      lost_.emplace_back(slot + 1, slot);
    } else {
      for (size_t i = 0; i < ues_.size(); ++i) {
        receive_dl(i, *request->second, slot);
      }
    }
    dl_requests_.erase(request);
  }
  if (const auto request = ul_requests_.find(slot); request != ul_requests_.end()) {
    send_ul(*request->second, slot);
    ul_requests_.erase(request);
  }
}

void ClosedLoop::receive_dl(size_t index, const phy::DlSlotRequest& request, int64_t slot) {
  Ue& ue = ues_[index];
  for (const auto* list : {&request.dl_tti.pdcch, &request.ul_dci.pdcch}) {
    for (const phy::PdcchPdu& pdcch : *list) {
      const bool common = pdcch.coreset_type == phy::kCoreset0;
      for (const phy::DciPdu& dci : pdcch.dci) {
        if (dci.rnti != ue.rnti) {
          continue;
        }
        ++seen_[index].levels[dci.aggregation_level == 2   ? 1U
                              : dci.aggregation_level == 4 ? 2U
                                                           : 3U];
        if (chance(dci_error_rate(dl_snr(ue), dci.aggregation_level)) || chance(ue.extra_loss)) {
          ++seen_[index].missed_dcis;
          continue;
        }
        const DciPayload payload{.n_bits = dci.payload_bits, .bits = dci.payload};
        if (common) {
          if (const auto dl = unpack_1_0(ue.sizes.css, payload)) {
            take_assignment(index, request, slot,
                            {.rb = dl->pdsch.rb,
                             .time_alloc = dl->pdsch.time_alloc,
                             .mcs = dl->pdsch.mcs,
                             .ndi = dl->ndi,
                             .rv = dl->rv,
                             .harq_id = dl->harq_id,
                             .dai = dl->dai,
                             .tpc = dl->tpc,
                             .pucch_resource = dl->pucch_resource,
                             .harq_timing = dl->harq_timing,
                             .antenna_ports = 0,
                             .n_scid = 0},
                            true, dci.cce_index);
          } else if (const auto ul = unpack_0_0(ue.sizes.css, payload)) {
            take_grant(index, slot,
                       {.rb = ul->rb,
                        .time_alloc = ul->time_alloc,
                        .mcs = ul->mcs,
                        .ndi = ul->ndi,
                        .rv = ul->rv,
                        .harq_id = ul->harq_id,
                        .dai = 0,
                        .tpc = ul->tpc,
                        .antenna_ports = 0,
                        .n_scid = 0},
                       true);
          } else {
            complain(slot, index, "DCI in the common search space that is no 0_0 or 1_0");
          }
        } else if (const auto dl = unpack_1_1(ue.sizes.dci_1_1, payload);
                   dl && list == &request.dl_tti.pdcch) {
          take_assignment(index, request, slot, *dl, false, dci.cce_index);
        } else if (const auto ul = unpack_0_1(ue.sizes.dci_0_1, payload);
                   ul && list == &request.ul_dci.pdcch) {
          take_grant(index, slot, *ul, false);
        } else {
          complain(slot, index, "DCI that is no 0_1 or 1_1");
        }
      }
    }
  }
}

void ClosedLoop::take_assignment(size_t index, const phy::DlSlotRequest& request, int64_t slot,
                                 const Dci11& dci, bool fallback, uint8_t first_cce) {
  Ue& ue = ues_[index];
  UeSeen& seen = seen_[index];
  const bool is_bare = slot < ue.bare_until;
  ue.pucch_g += kTpcDb[dci.tpc];
  const TimeAlloc alloc =
      fallback ? layout_->cell.pdsch_alloc[dci.time_alloc] : ue.config.pdsch.alloc[dci.time_alloc];
  const McsTable table = fallback ? McsTable::Qam64 : ue.config.pdsch.mcs_table;
  const uint8_t additional_pos = fallback ? 2 : ue.config.pdsch.dmrs_additional_pos;
  const ModCod modcod = mcs_modcod(table, dci.mcs);
  DlProcess& process = ue.dl_harq[dci.harq_id];
  const bool is_new = !process.known || dci.ndi != process.ndi;
  if (is_new) {
    process = {.ndi = dci.ndi, .decoded = false, .known = true, .snr = 0};
    process.sizeless = modcod.code_rate_x10240 == 0;
    process.is_msg4 = std::exchange(ue.awaits_msg4, false);
    sizeless_tbs_ += process.sizeless ? 1 : 0;
  }
  if (modcod.code_rate_x10240 != 0) {
    const uint32_t size =
        tbs(data_re_per_prb(alloc.n_symbols, n_pdsch_dmrs(alloc, additional_pos), 2), dci.rb.n_rb,
            modcod) /
        8;
    if (!is_new && !process.sizeless && size != process.size) {
      complain(slot, index, "TB of another size in a repetition");
    }
    process.sizeless = false;
    process.size = size;
    process.qam_order = modcod.qam_order;
    process.code_rate = rate_of(modcod);
  }

  const auto* const pdu =
      std::find_if(request.dl_tti.pdsch.begin(), request.dl_tti.pdsch.end(),
                   [&](const phy::PdschPdu& pdsch) { return pdsch.rnti == ue.rnti; });
  if (pdu == request.dl_tti.pdsch.end()) {
    complain(slot, index, "assignment without a PDSCH");
    return;
  }
  if ((!process.sizeless && pdu->tb_size_bytes != process.size) ||
      pdu->freq.start_vrb != dci.rb.start || pdu->freq.n_vrb != dci.rb.n_rb || pdu->rv != dci.rv ||
      pdu->mcs_index != dci.mcs || pdu->qam_order != modcod.qam_order ||
      pdu->start_symbol != alloc.start_symbol || pdu->n_symbols != alloc.n_symbols ||
      std::popcount(unsigned{pdu->dmrs_symbol_mask}) !=
          static_cast<int>(n_pdsch_dmrs(alloc, additional_pos))) {
    complain(slot, index, "PDSCH does not fit its DCI");
  }
  // TS 38.214 V17.16.0 5.1.3: the UE need not decode an initial transmission above a code rate of
  // 0.95, and to one that has missed the DCIs before every repetition is one.
  if (is_new && !process.sizeless) {
    const int first_crb = int{dci.rb.start} + (fallback ? layout_->cell.coreset0_start_rb : 0) +
                          layout_->cell.phy.offset_to_carrier;
    int n_res = dci.rb.n_rb * static_cast<int>(data_re_per_prb(
                                  alloc.n_symbols, n_pdsch_dmrs(alloc, additional_pos), 2));
    const unsigned in_pdsch = ((1U << alloc.n_symbols) - 1) << alloc.start_symbol;
    for (const phy::ReservedRe& reserved : pdu->reserved) {
      const int n_rb = std::min(first_crb + dci.rb.n_rb, reserved.start_crb + reserved.n_rb) -
                       std::max(first_crb, int{reserved.start_crb});
      n_res -= std::max(n_rb, 0) * std::popcount(reserved.symbol_mask & in_pdsch) *
               std::popcount(unsigned{reserved.re_mask});
    }
    if (8 * process.size + 24 > 0.95 * n_res * modcod.qam_order) {
      complain(slot, index, "an initial transmission with a code rate above 0.95");
    }
  }
  seen.rb_dl += dci.rb.n_rb;
  // TS 38.211 V17.11.0 7.3.1.1, 7.4.1.1.1
  const uint16_t pci = layout_->cell.phy.phys_cell_id;
  if (pdu->data_scrambling_id != (fallback ? pci : ue.config.pdsch.data_scrambling_id) ||
      pdu->dmrs_scrambling_id != (is_bare ? pci : ue.config.pdsch.dmrs_scrambling_id)) {
    complain(slot, index, "PDSCH with an identity that the UE does not use");
  }
  // Such a UE expects data in the REs of the CSI-RS, all others do not (7.3.1.5).
  const bool has_csi_rs = !layout_->csi_rs_in(slot_point(slot)).empty();
  if (is_bare ? !fallback || has_csi_rs : pdu->reserved.empty() == has_csi_rs) {
    complain(slot, index, "PDSCH where the UE does not know what the CSI-RS take");
  }

  const int64_t ack_slot = slot + dci.harq_timing + 1;
  if (ack_slot < ue.last_ack_slot) {
    complain(slot, index, "HARQ-ACK before that of an earlier PDSCH");
  }
  ue.last_ack_slot = ack_slot;
  if (const auto grant = ue.grants.find(ack_slot);
      grant != ue.grants.end() && grant->second.granted_in < slot) {
    complain(slot, index, "PDSCH after the grant for the slot of its HARQ-ACK (TS 38.213 9)");
  }

  if (is_bare && ue.answers.count(ack_slot) != 0) {
    complain(slot, index, "a second HARQ-ACK bit without a codebook (TS 38.213 9.2.1)");
  }
  if (is_bare && ue.grants.count(ack_slot) != 0) {
    complain(slot, index, "HARQ-ACK without a codebook in the slot of a PUSCH");
  }

  if (!process.decoded) {
    const bool first = process.snr == 0;
    process.snr += to_ratio(dl_snr(ue));
    process.decoded =
        !process.sizeless &&
        !chance(error_rate(db(process.snr), needed_snr_db(process.qam_order, process.code_rate)));
    seen.dl.first += first ? 1 : 0;
    seen.dl.first_lost += first && !process.decoded ? 1 : 0;
    seen.dl.repeats += first ? 0 : 1;
    if (process.decoded && process.is_msg4) {
      constexpr int64_t kSetupSlots = 20;
      ue.configured_at = slot + kSetupSlots;
    } else if (process.decoded) {
      const Tb& tb = ue.dl_tbs[dci.harq_id];
      deliver(seen.dl, tb, slot);
      if (tb.t_a) {
        ue.timing_changes[slot + 6] = *tb.t_a;
        ue.is_aligned = true;
        ++seen.t_a_commands;
      }
    }
  }
  ue.answers[ack_slot].push_back(
      {.dai = dci.dai,
       .harq_id = dci.harq_id,
       .ack = process.decoded,
       .is_common = is_bare || ack_slot < ue.configured_at,
       // TS 38.213 V17.14.0 9.2.1
       .common_resource =
           2U * first_cce / (layout_->cell.coreset0_n_rb / 6U) + 2U * dci.pucch_resource});
}

void ClosedLoop::take_grant(size_t index, int64_t slot, const Dci01& dci, bool fallback) {
  Ue& ue = ues_[index];
  const TimeAlloc alloc =
      fallback ? layout_->cell.pusch_alloc[dci.time_alloc] : ue.config.pusch.alloc[dci.time_alloc];
  const int64_t ul_slot = slot + alloc.k;
  if (ue.last_grant_slot == slot) {
    complain(slot, index, "two grants in a slot");
  }
  if (ul_slot <= ue.last_pusch_slot) {
    complain(slot, index, "grant for a slot before that of an earlier one (TS 38.214 6.1)");
  }
  if (alloc.k < 2) {
    complain(slot, index, "no time to prepare the PUSCH");
  }
  if (slot < ue.bare_until && (!fallback || ue.answers.count(ul_slot) != 0)) {
    complain(slot, index, "grant that a UE without a configuration cannot use");
  }
  ue.last_grant_slot = slot;
  ue.last_pusch_slot = ul_slot;
  ++seen_[index].pusch;
  if (ue.awaits_grant_since) {
    // TS 38.321 V17.15.0 5.4.2.1: new if the NDI is toggled, or if the buffer is empty
    const UlProcess& process = ue.ul_harq[dci.harq_id];
    if (!process.full || dci.ndi != process.ndi) {
      ue.answered_after = slot - *ue.awaits_grant_since;
      ue.awaits_grant_since.reset();
    } else {
      ++ue.unhelpful_grants;
    }
  }
  ue.grants[ul_slot] = {.dci = dci, .fallback = fallback, .granted_in = slot};
}

ClosedLoop::AckBits ClosedLoop::codebook(const std::vector<Answer>& answers,
                                         std::optional<uint8_t> ul_dai) {
  // TS 38.213 V17.14.0 9.1.3.1 with the counters of the DCIs that came
  AckBits result;
  size_t base = 0;
  int last = -1;
  for (const Answer& answer : answers) {
    if (answer.dai <= last) {
      base += 4;
    }
    last = answer.dai;
    result.bits.resize(base + answer.dai + 1, false);
    result.bits[base + answer.dai] = answer.ack;
  }
  if (ul_dai && (*ul_dai != 3 || !answers.empty())) {
    while (result.bits.size() % 4 != (*ul_dai + 1U) % 4) {
      result.bits.push_back(false);
    }
  }
  return result;
}

uint8_t ClosedLoop::cqi_of(const Ue& ue) const {
  uint8_t cqi = 0;
  for (uint8_t i = 1; i <= 15; ++i) {
    const ModCod modcod = cqi_modcod(ue.config.csi.cqi_table, i);
    if (needed_snr_db(modcod.qam_order, rate_of(modcod)) <= dl_snr(ue) + ue.setup.cqi_bias_db) {
      cqi = i;
    }
  }
  return cqi;
}

phy::UciEntry ClosedLoop::uci_entry(const Ue& ue, uint32_t handle, uint16_t harq_bits,
                                    uint16_t sr_bits, uint16_t csi_bits,
                                    const std::vector<bool>& acks, bool sr, bool sent) const {
  phy::UciEntry entry{};
  entry.handle = handle;
  entry.rnti = ue.rnti;
  uint16_t at = 0;
  const auto part = [&](phy::UciPart& out, uint16_t n_bits, auto bit) {
    out = {.bit_offset = at,
           .n_bits = n_bits,
           .crc = phy::CrcStatus::NotPresent,
           .detection = {sent ? phy::DetState::Present : phy::DetState::Dtx, sent ? 10.0F : -3.0F}};
    for (uint16_t i = 0; i < n_bits; ++i, ++at) {
      if (sent && bit(i)) {
        entry.payload[at / 8] = static_cast<uint8_t>(entry.payload[at / 8] | 0x80U >> at % 8);
      }
    }
  };
  part(entry.harq, harq_bits, [&](uint16_t i) { return acks[i]; });
  part(entry.sr, sr_bits, [&](uint16_t) { return sr; });
  const uint8_t cqi = cqi_of(ue);
  part(entry.csi1, csi_bits, [&](uint16_t i) { return (cqi >> (3 - i) & 1) != 0; });
  return entry;
}

void ClosedLoop::send_ul(const phy::UlTtiRequest& request, int64_t slot) {
  uint32_t n_cb = 0;
  for (const phy::PuschPdu& pdu : request.pusch) {
    // TS 38.212 V17.13.0 5.2.2 with the CRC of 6.2.1
    const uint32_t bits = 8 * pdu.tb_size_bytes + (pdu.tb_size_bytes > 478 ? 24 : 16);
    const uint32_t k_cb = pdu.ldpc_base_graph == 1 ? 8448 : 3840;
    n_cb += bits <= k_cb ? 1 : (bits + k_cb - 25) / (k_cb - 24);
  }
  max_cb_ = std::max(max_cb_, n_cb);
  for (const phy::PuschPdu& pdu : request.pusch) {
    if (std::none_of(ues_.begin(), ues_.end(), [&](const Ue& ue) { return ue.rnti == pdu.rnti; })) {
      // Msg3 that nobody sends, or too many, or the one of the UE that connects
      const bool is_msg3 =
          connection_ && connection_->preamble_sent && connection_->msg3_bytes == 0;
      if (is_msg3) {
        connection_->msg3_bytes = pdu.tb_size_bytes;
        Ue& ue = ues_[connection_->ue];
        ue.rnti = pdu.rnti;
        ue.ul_harq[0].full = true;
        ue.awaits_msg4 = true;
        ue.configured_at = std::numeric_limits<int64_t>::max();
      }
      Result result;
      result.ready = slot + slot_distance(request.pusch_due, request.slot);
      result.slot = slot;
      result.ue = kNobody;
      result.crc = phy::CrcEntry{};
      result.crc->handle = pdu.handle;
      result.crc->rnti = pdu.rnti;
      result.crc->harq_id = pdu.harq_id;
      result.crc->pusch = {
          setup_.ghosts_collide || is_msg3 ? phy::DetState::Present : phy::DetState::Dtx, 0};
      result.crc->tb_ok = is_msg3;
      results_.push_back(result);
    }
  }
  for (size_t i = 0; i < ues_.size(); ++i) {
    Ue& ue = ues_[i];
    if (ue.is_away) {
      continue;
    }
    bool has_pusch = false;
    for (const phy::PuschPdu& pdu : request.pusch) {
      if (pdu.rnti == ue.rnti) {
        send_pusch(i, pdu, request, slot);
        has_pusch = true;
      }
    }
    for (const phy::PucchPdu& pdu : request.pucch) {
      if (pdu.rnti == ue.rnti) {
        send_pucch(i, pdu, slot);
        if (has_pusch) {
          complain(slot, i, "PUSCH and PUCCH in one slot (TS 38.213 9)");
        }
      }
    }
    ue.answers.erase(ue.answers.begin(), ue.answers.upper_bound(slot));
    ue.grants.erase(ue.grants.begin(), ue.grants.upper_bound(slot));
  }
}

void ClosedLoop::send_pusch(size_t index, const phy::PuschPdu& pdu,
                            const phy::UlTtiRequest& request, int64_t slot) {
  Ue& ue = ues_[index];
  UeSeen& seen = seen_[index];
  std::normal_distribution<> normal;
  const int64_t deadline = slot + slot_distance(request.pusch_due, request.slot);
  Result result{.ready = setup_.pusch_at_deadline
                             ? deadline
                             : std::uniform_int_distribution<int64_t>(slot + 3, deadline)(engine_),
                .slot = slot,
                .crc = phy::CrcEntry{},
                .uci = std::nullopt,
                .tb = {},
                .ue = index,
                .first = false};
  phy::CrcEntry& crc = *result.crc;
  crc.handle = pdu.handle;
  crc.rnti = ue.rnti;
  crc.harq_id = pdu.harq_id;
  crc.pusch = {phy::DetState::Dtx, -3};

  std::vector<bool> acks;
  bool uci_sent = false;
  const bool processed = !chance(setup_.not_processed);
  auto grant = ue.is_aligned ? ue.grants.find(slot) : ue.grants.end();
  if (grant != ue.grants.end()) {
    // Without a code rate a UE that does not have the TB cannot know the size (TS 38.214 V17.16.0
    // 6.1.4.2). The gNB must not send such a grant if anything tells that the UE does not have it.
    const Dci01& dci = grant->second.dci;
    const UlProcess& process = ue.ul_harq[dci.harq_id];
    const McsTable table = grant->second.fallback ? McsTable::Qam64 : ue.config.pusch.mcs_table;
    if ((!process.full || dci.ndi != process.ndi) &&
        mcs_modcod(table, dci.mcs).code_rate_x10240 == 0) {
      if (!process.unseen && !process.emptied) {
        complain(slot, index, "grant for a new TB without a code rate");
      }
      grant = ue.grants.end();
    }
  }
  if (grant != ue.grants.end()) {
    const Dci01& dci = grant->second.dci;
    const bool fallback = grant->second.fallback;
    const McsTable table = fallback ? McsTable::Qam64 : ue.config.pusch.mcs_table;
    const ModCod modcod = mcs_modcod(table, dci.mcs);
    UlProcess& process = ue.ul_harq[dci.harq_id];
    const bool is_new = !process.full || dci.ndi != process.ndi;
    const uint32_t n_dmrs = fallback ? 3U : ue.setup.ul_one_dmrs ? 1U : 2U;
    if (modcod.code_rate_x10240 != 0) {
      const uint32_t size = tbs(data_re_per_prb(14, n_dmrs, 2), dci.rb.n_rb, modcod) / 8;
      if (!is_new && size != process.tb.size) {
        complain(slot, index, "UL TB of another size in a repetition");
      }
      process.tb.size = is_new ? size : process.tb.size;
    }
    // TS 38.321 V17.15.0 5.4.2.1: with the NDI that it knows the UE sends the TB in its buffer. If
    // the gNB has that already, RLC and PDCP may take it for a new one when enough SNs have passed.
    if (!is_new && process.delivered) {
      complain(slot, index, "UL TB that was delivered before");
    }
    if (is_new) {
      const uint32_t size = process.tb.size;
      constexpr int64_t kPhrSlots = 200;
      const bool phr = slot - ue.last_phr >= kPhrSlots;
      process.full = true;
      process.emptied = false;
      process.ndi = dci.ndi;
      process.tb = fill(ue.ul, ue.config, size, phr ? 13 : 10);
      UlControl control{};
      BsrReport bsr{};
      bsr.format = BsrReport::Format::Long;
      std::array<uint64_t, kMaxLcg> bytes{};
      for (const LogicalChannelConfig& channel : ue.config.channels) {
        bytes[channel.lcg] += ue.ul[channel.lcid].bytes;
      }
      for (size_t lcg = 0; lcg < kMaxLcg; ++lcg) {
        if (bytes[lcg] != 0) {
          bsr.lcg_mask = static_cast<uint8_t>(bsr.lcg_mask | 1U << lcg);
          bsr.sizes[bsr.n_sizes++] = buffer_index(bytes[lcg]);
        }
      }
      control.bsr = bsr;
      ue.wants_grant = false;
      ue.last_report = slot;
      if (phr) {
        const double tf = ue.setup.delta_mcs ? delta_tf(modcod.qam_order, rate_of(modcod)) : 0.0;
        const double left = ue.setup.ul_max_db - db(dci.rb.n_rb) -
                            (ue.setup.ul_open_db + ue.pusch_f + kTpcDb[dci.tpc] + tf);
        control.phr =
            PowerHeadroom{.ph_db = static_cast<int8_t>(std::clamp(std::floor(left), -33.0, 40.0)),
                          .p_cmax_dbm = 23,
                          .power_backoff = false};
        ue.last_phr = slot;
      }
      process.tb.control = control;
    }
    // TS 38.213 V17.14.0 7.1.1: at the highest power no more is added.
    const double tf = ue.setup.delta_mcs && modcod.code_rate_x10240 != 0
                          ? delta_tf(modcod.qam_order, rate_of(modcod))
                          : 0.0;
    const double limit = ue.setup.ul_max_db - db(dci.rb.n_rb);
    const bool at_limit = ue.setup.ul_open_db + ue.pusch_f + tf >= limit;
    if (kTpcDb[dci.tpc] < 0 || !at_limit) {
      ue.pusch_f += kTpcDb[dci.tpc];
    }
    const double snr = std::min(ue.setup.ul_open_db + ue.pusch_f + tf, limit) + ue.fade;

    if (pdu.harq_id != dci.harq_id || pdu.freq.start_vrb != dci.rb.start ||
        pdu.freq.n_vrb != dci.rb.n_rb || pdu.tb_size_bytes != process.tb.size ||
        pdu.mcs_index != dci.mcs || pdu.qam_order != modcod.qam_order || pdu.rv != dci.rv) {
      complain(slot, index, "PUSCH does not fit its DCI");
    }
    // TS 38.211 V17.11.0 6.3.1.1, 6.4.1.1.1.1
    const uint16_t pci = layout_->cell.phy.phys_cell_id;
    if (pdu.data_scrambling_id != (fallback ? pci : ue.config.pusch.data_scrambling_id) ||
        pdu.dmrs_scrambling_id !=
            (grant->second.granted_in < ue.bare_until ? pci : ue.config.pusch.dmrs_scrambling_id)) {
      complain(slot, index, "PUSCH with an identity that the UE does not use");
    }
    acks = codebook(ue.answers[slot], fallback ? std::nullopt : std::optional(dci.dai)).bits;
    uci_sent = true;
    crc.pusch = {phy::DetState::Present, 10};
    crc.sinr_db = static_cast<float>(snr + 0.3 * normal(engine_));
    crc.timing_offset_ns = static_cast<int32_t>(ue.offset_ns + 40 * normal(engine_));
    if (pdu.new_data) {
      process.snr = 0;
    }
    if (process.snr == 0) {  // the first PUSCH that L1 keeps, perhaps one without a code rate
      process.qam_order = modcod.qam_order;
      process.code_rate = modcod.code_rate_x10240 != 0
                              ? rate_of(modcod)
                              : 8.0 * process.tb.size /
                                    static_cast<double>(data_re_per_prb(14, n_dmrs, 2) *
                                                        dci.rb.n_rb * modcod.qam_order);
    }
    process.snr += processed ? to_ratio(snr) : 0;
    crc.tb_ok =
        processed &&
        !chance(error_rate(db(process.snr), needed_snr_db(process.qam_order, process.code_rate)));
    result.first = pdu.new_data;
    seen.rb_ul += dci.rb.n_rb;
    if (crc.tb_ok) {
      result.tb = process.tb;
    }
  }
  if (!processed) {
    crc.pusch.state = phy::DetState::NotProcessed;
  }
  if (on_crc) {
    on_crc(index, crc, result.pool_exhausted);
  }
  ue.ul_harq[pdu.harq_id].unseen = crc.pusch.state == phy::DetState::NotProcessed;
  if (grant != ue.grants.end()) {
    ue.ul_harq[pdu.harq_id].delivered = crc.tb_ok && crc.pusch.state == phy::DetState::Present;
  }
  if (crc.tb_ok) {
    ue.ul_harq[pdu.harq_id].snr = 0;  // L1 has no use for the record any more
  }
  results_.push_back(result);

  if (pdu.uci.harq_bits != 0 || pdu.uci.csi1_bits != 0) {
    bool fits = acks.size() == pdu.uci.harq_bits;
    if (!fits && uci_sent && grant->second.fallback) {
      acks.assign(pdu.uci.harq_bits, true);
      fits = true;
      ++false_acks_;
    }
    Result uci{.ready = slot + 2,
               .slot = slot,
               .crc = std::nullopt,
               .uci = std::nullopt,
               .tb = {},
               .ue = index,
               .first = false};
    acks.resize(pdu.uci.harq_bits);
    uci.uci = uci_entry(ue, pdu.handle, pdu.uci.harq_bits, 0, pdu.uci.csi1_bits, acks, false,
                        uci_sent && fits);
    uci.uci->source = phy::UciEntry::Source::Pusch;
    if (on_uci) {
      on_uci(index, *uci.uci);
    }
    results_.push_back(uci);
  }
}

void ClosedLoop::send_pucch(size_t index, const phy::PucchPdu& pdu, int64_t slot) {
  Ue& ue = ues_[index];
  std::normal_distribution<> normal;
  std::vector<bool> acks = codebook(ue.answers[slot], std::nullopt).bits;
  // TS 38.213 V17.14.0 9.2.1 and row 1 of Table 9.2.1-1: format 0 in symbols 12 and 13, cyclic
  // shifts {0, 4, 8}, no RB offset. The other resources of format 0 end before.
  const bool at_common = pdu.format == 0 && pdu.start_symbol == 12;
  if (!acks.empty() && ue.answers[slot].front().is_common) {
    const uint32_t r = ue.answers[slot].front().common_resource;
    const uint32_t last = layout_->cell.phy.carrier_n_rb - 1U;
    const uint32_t from_edge = r % 8 / 3;
    const uint32_t first_hop = r < 8 ? from_edge : last - from_edge;
    const uint32_t second_hop = r < 8 ? last - from_edge : from_edge;
    if (!at_common || pdu.n_symbols != 2 || !pdu.freq_hopping || pdu.start_prb != first_hop ||
        pdu.second_hop_prb != second_hop || pdu.initial_cyclic_shift != 4 * (r % 8 % 3)) {
      complain(slot, index, "PUCCH on another resource than the common one of the DCI");
    }
  } else if (at_common) {
    acks.clear();  // The UE has a PUCCH-Config now and sends where nobody listens.
  }
  const bool sends =
      ue.is_aligned &&
      (!acks.empty() ||
       (slot >= ue.configured_at && (pdu.csi1_bits != 0 || (pdu.sr_bits != 0 && ue.wants_grant))));
  const bool fits = acks.size() == pdu.harq_bits;
  acks.resize(pdu.harq_bits);
  Result result{.ready = slot + 2,
                .slot = slot,
                .crc = std::nullopt,
                .uci = uci_entry(ue, pdu.handle, pdu.harq_bits, pdu.sr_bits, pdu.csi1_bits, acks,
                                 ue.wants_grant, sends && fits),
                .tb = {},
                .ue = index,
                .first = false};
  result.uci->source =
      pdu.format == 2 ? phy::UciEntry::Source::PucchF2 : phy::UciEntry::Source::PucchF0;
  result.uci->sinr_db =
      static_cast<float>(11.4 + (ue.setup.ul_open_db - 15.4) + ue.pucch_g + 0.3 * normal(engine_));
  result.uci->timing_offset_ns = static_cast<int32_t>(ue.offset_ns + 60 * normal(engine_));
  if (chance(setup_.not_processed)) {
    for (phy::UciPart* part : {&result.uci->harq, &result.uci->sr, &result.uci->csi1}) {
      part->detection.state = phy::DetState::NotProcessed;
    }
  }
  if (on_uci) {
    on_uci(index, *result.uci);
  }
  results_.push_back(result);
}

// --- The MAC -------------------------------------------------------------------------------------

void ClosedLoop::take_results(int64_t tick) {
  for (auto it = lost_.begin(); it != lost_.end();) {
    if (it->first <= tick) {
      harq_->on_error({.message = phy::MessageId::DlTti,
                       .code = phy::ErrorCode::SlotMissed,
                       .pdu_type = phy::PduType::None,
                       .rnti = 0,
                       .pdu = 0},
                      slot_point(it->second));
      it = lost_.erase(it);
    } else {
      ++it;
    }
  }
  std::deque<Result> later;
  for (const Result& result : results_) {
    if (result.ready > tick) {
      later.push_back(result);
      continue;
    }
    const auto index = UeIndex{static_cast<uint16_t>(result.ue)};
    if (result.uci) {
      const UciResult uci = harq_->on_uci(*result.uci);
      if (ra_) {
        (void)ra_->on_uci(uci);
      }
      if (uci.entity != nullptr) {
        scheduler_->on_uci(uci, *result.uci);
      }
      continue;
    }
    if (result.pool_exhausted) {
      harq_->on_error({.message = phy::MessageId::UlTti,
                       .code = phy::ErrorCode::PoolExhausted,
                       .pdu_type = phy::PduType::Pusch,
                       .rnti = result.crc->rnti,
                       .pdu = result.crc->handle},
                      slot_point(result.slot));
    }
    const CrcResult crc = harq_->on_crc(*result.crc);
    if (ra_) {
      ra_->on_crc(crc);
    }
    if (crc.entity != nullptr && result.ue == kNobody && crc.tb_ok) {
      take_msg3(*result.crc, crc, tick);
    }
    if (crc.entity == nullptr || result.ue == kNobody) {
      continue;
    }
    if (crc.tb_ok && ues_[result.ue].by_random_access) {
      (void)ra_->on_pusch(index);
    }
    scheduler_->on_crc(crc, *result.crc);
    LinkSeen& seen = seen_[result.ue].ul;
    if (result.crc->pusch.state == phy::DetState::Present) {
      seen.first += result.first ? 1 : 0;
      seen.first_lost += result.first && !crc.tb_ok ? 1 : 0;
      seen.repeats += result.first ? 0 : 1;
    }
    if (crc.tb_ok) {
      (void)harq_->on_rx_data({.handle = result.crc->handle,
                               .rnti = result.crc->rnti,
                               .harq_id = crc.harq_id,
                               .tb = {}});
      scheduler_->on_ul_control(index, crc.harq_id, crc.slot, *result.tb.control);
      for (const Part& part : result.tb.parts) {
        scheduler_->on_ul_sdu(index, crc.harq_id, part.lcid, part.bytes);
      }
      deliver(seen, result.tb, tick);
    }
  }
  results_ = std::move(later);
}

void ClosedLoop::fill_dl_tbs(const DlTbs& tbs) {
  for (const DlTb& tb : tbs) {
    if (!tb.new_data) {
      continue;
    }
    Ue& ue = ues_[static_cast<size_t>(tb.ue)];
    Tb content = fill(ue.dl, ue.config, tb.bytes, tb.t_a ? 2 : 0);
    content.t_a = tb.t_a;
    for (const Part& part : content.parts) {
      scheduler_->on_dl_sdu(tb.ue, part.lcid, part.bytes);
    }
    ue.dl_tbs[tb.harq_id] = content;
  }
}

void ClosedLoop::tick(int64_t tick) {
  const SlotPoint target = slot_point(tick + kLead);
  for (Ue& ue : ues_) {
    arrive(ue, tick);
  }
  take_results(tick);
  if (connection_ && connection_->reply_at && *connection_->reply_at <= tick) {
    send_rrc_setup();
  }
  for (size_t i = 0; i < ues_.size(); ++i) {
    if (ues_[i].is_away) {
      continue;
    }
    if (ues_[i].by_random_access) {
      const auto index = UeIndex{static_cast<uint16_t>(i)};
      scheduler_->set_service(
          index, ra_->awaits_msg4_ack(index) ? Service::RequestsOnly : Service::Full);  // 2.6
    }
    for (LcSchedState& channel : scheduler_->channels(UeIndex{static_cast<uint16_t>(i)})) {
      const Queue& queue = ues_[i].dl.at(channel.lcid);
      channel.pending_bytes = static_cast<uint32_t>(queue.bytes);
      channel.head_wait_us = queue.packets.empty()
                                 ? 0
                                 : static_cast<uint32_t>(500 * (tick - queue.packets[0].arrival));
    }
  }

  const int64_t heard = tick - 2;  // the slot whose PRACH is evaluated
  if (ra_ && heard >= 0 && heard % 20 == layout_->prach.slot) {
    for (uint32_t i = 0; i < setup_.ghost_preambles; ++i) {
      ra_->on_rach({.start_symbol = layout_->prach.start_symbol,
                    .fd_occasion = 0,
                    .preamble_index = static_cast<uint8_t>(i),
                    .timing_advance = 3,
                    .snr_db = 0,
                    .power_dbfs = -60},
                   slot_point(heard));
    }
    if (connection_ && !connection_->preamble_sent) {
      connection_->preamble_sent = true;
      ra_->on_rach({.start_symbol = layout_->prach.start_symbol,
                    .fd_occasion = 0,
                    .preamble_index = 63,
                    .timing_advance = 3,
                    .snr_db = 10,
                    .power_dbfs = -50},
                   slot_point(heard));
    }
  }

  auto dl = std::make_unique<phy::DlSlotRequest>();
  auto ul = std::make_unique<phy::UlTtiRequest>();
  dl->dl_tti.slot = dl->ul_dci.slot = dl->tx_data.slot = target;
  const bool is_ul = layout_->is_ul[grid_place(target)];
  DlTbs tbs;
  const auto start = std::chrono::steady_clock::now();
  {
    const rt::RtScope scope;
    dl_grid_->advance(target);
    pucch_->advance(target);
    if (ra_) {
      (void)ra_->advance(target);
    }
    scheduler_->begin_slot(target);
    const RbMask& held = scheduler_->hold_ul_places();
    most_held_rbs_ = std::max<size_t>(most_held_rbs_, held.count());
    if (ra_) {
      ra_->schedule_dl(target, no_msg4_, ~0U, held, *dl);
    }
    scheduler_->schedule_dl(*dl, tbs);
    if (ra_) {
      ra_->schedule_msg3_repetition(target, held, *dl);
    }
    scheduler_->schedule_ul(dl->ul_dci);
    if (is_ul) {
      pucch_->build(target, *ul);
    }
  }
  if (measure) {
    const std::chrono::nanoseconds elapsed = std::chrono::steady_clock::now() - start;
    tick_ns.push_back(static_cast<uint32_t>(elapsed.count()));
  }
  for (const phy::TxTb& tb : dl->tx_data.tbs) {
    BufferPtr::adopt(tb.tb).reset();  // the RARs: nobody reads them
  }
  dl->tx_data.tbs.clear();
  fill_dl_tbs(tbs);
  if (layout_->has_ssb(target)) {
    dl->dl_tti.ssb.push_back({});
  }
  if (recorded) {
    recorded->dl.push_back(*dl);
    if (is_ul) {
      recorded->ul.push_back(*ul);
    }
  }
  // Two seconds in full, then every seventh slot, which goes through all places of the frame
  const bool audited = !measure && (tick < 4000 || tick % 7 == 0);
  if (is_ul) {
    if (audited) auditor_.check(*ul);
    ul_requests_[tick + kLead] = std::move(ul);
  } else {
    if (audited) auditor_.check(*dl);
    dl_requests_[tick + kLead] = std::move(dl);
  }
}

}  // namespace gstack::ran::test
