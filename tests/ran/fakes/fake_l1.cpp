#include "tests/ran/fakes/fake_l1.h"

#include <algorithm>
#include <array>
#include <tuple>

namespace gstack::ran::fakes {
namespace {

using phy::DetState;
using phy::ErrorCode;
using phy::MessageId;
using phy::PhyIndication;

constexpr uint32_t kTbBytes = 16384;  // tb_ul (9.1)
constexpr size_t kKeptRequests = 64;
constexpr uint32_t kNsPerSlot = 500'000;
constexpr uint8_t kSelfDecodableRvs = 0b1001;
constexpr uint32_t kMibSfnBits = 0x7E'0000;  // a_1 ... a_6; a_0 is the CHOICE of BCCH-BCH-Message

uint64_t hash_of(std::span<const uint8_t> bytes) {  // FNV-1a
  uint64_t hash = 0xCBF29CE484222325;
  for (const uint8_t byte : bytes) {
    hash = (hash ^ byte) * 0x100000001B3;
  }
  return hash;
}

PhyIndication indication(PhyIndication::Type type, SlotPoint slot) {
  PhyIndication result{};
  result.type = type;
  result.slot = slot;
  return result;
}

PhyIndication error(MessageId message, ErrorCode code, SlotPoint slot) {
  PhyIndication result = indication(PhyIndication::Type::Error, slot);
  result.error = {};
  result.error.message = message;
  result.error.code = code;
  return result;
}

float margin_of(DetState state) { return state == DetState::Present ? 10.0F : -10.0F; }

template <class T>
void keep(std::deque<T>& requests, const T& request) {
  requests.push_back(request);
  if (requests.size() > kKeptRequests) {
    requests.pop_front();
  }
}

}  // namespace

FakeL1::FakeL1(FakeRan& ran, uint32_t tb_ul_blocks)
    : ran_(ran),
      tb_ul_memory_(BufferPool::required_bytes(kTbBytes, tb_ul_blocks)),
      tb_ul_(
          std::move(BufferPool::create("tb_ul", kTbBytes, tb_ul_blocks, tb_ul_memory_).value())) {
  tb_ul_->bind_owner();
}

bool FakeL1::has_dl(SlotPoint slot) const noexcept {
  const phy::TddPattern& tdd = config_.tdd;
  const uint32_t index = slot_index(slot) % tdd.period_slots;
  return index < tdd.dl_slots || (index == tdd.dl_slots && tdd.dl_symbols > 0);
}

bool FakeL1::has_ul(SlotPoint slot) const noexcept {
  const phy::TddPattern& tdd = config_.tdd;
  const uint32_t from_end = tdd.period_slots - 1 - slot_index(slot) % tdd.period_slots;
  return from_end < tdd.ul_slots || (from_end == tdd.ul_slots && tdd.ul_symbols > 0);
}

bool FakeL1::has_ssb(
    SlotPoint slot) const noexcept {  // SSB 0 is in the first slot of its half frame
  const uint32_t half_frame_slots = kSlotsPerFrame / 2;
  return slot_index(slot) % (config_.ssb.period_ms * 2U) ==
         config_.ssb.half_frame * half_frame_slots;
}

size_t FakeL1::tb_ul_held() const {
  const auto holds = [](const auto& item) { return static_cast<bool>(item.tb); };
  return static_cast<size_t>(std::count_if(harq_.begin(), harq_.end(),
                                           [&](const auto& item) { return holds(item.second); }) +
                             std::count_if(decoding_.begin(), decoding_.end(), holds));
}

bool FakeL1::idle() const noexcept {
  return !response_ && !command_ && (state_ == State::Idle || state_ == State::Configured);
}

// --- Requests ---------------------------------------------------------------------------------

bool FakeL1::send_control(const phy::PhyControlRequest& request) noexcept {
  const rt::RtExemption exempt;
  ran_.record("L1.send_control");
  if (full.next()) {
    return false;
  }
  GSTACK_ASSERT(!response_ && state_ != State::Stopping && "the last request is not answered yet");
  control_requests.push_back(request);
  using Type = phy::PhyControlRequest::Type;
  const MessageId message = request.type == Type::Config  ? MessageId::Config
                            : request.type == Type::Start ? MessageId::Start
                                                          : MessageId::Stop;
  ErrorCode code = ErrorCode::Ok;
  if (!control_faults_.empty()) {
    std::tie(code, config_field_) = control_faults_.front();
    control_faults_.pop_front();
  }
  if (code != ErrorCode::Ok) {
    answer(message, code);
    return true;
  }
  switch (request.type) {
    case Type::Config:
      GSTACK_ASSERT((state_ == State::Idle || state_ == State::Configured) &&
                    "Config while running");
      GSTACK_ASSERT(request.config.tdd.period_slots > 0 && request.config.ssb.period_ms > 0 &&
                    "the ConfigRequest is not filled");
      config_ = request.config;
      state_ = State::Configured;
      break;
    case Type::Start:
      GSTACK_ASSERT(state_ == State::Configured && "Start without Config or while running");
      state_ = State::Running;
      if (!std::exchange(started_, true)) {
        now_ = first_slot - 1;
      }
      break;
    case Type::Stop:
      GSTACK_ASSERT(state_ == State::Running && "Stop of a cell that is not running");
      state_ = State::Stopping;
      ticks_left_ = stop_ticks;
      return true;  // answered in finish_stop()
  }
  answer(message, ErrorCode::Ok);
  return true;
}

void FakeL1::answer(MessageId message, ErrorCode code) {
  response_ = phy::ControlResponse{.message = message, .code = code};
}

void FakeL1::check_dl(const phy::DlSlotRequest& request) const {
  GSTACK_ASSERT(state_ == State::Running && "DlSlotRequest while the cell is not running");
  GSTACK_ASSERT(in_tick_ && !dl_sent_ && "more than one DlSlotRequest in a tick");
  GSTACK_ASSERT(request.dl_tti.slot == target_ && request.ul_dci.slot == target_ &&
                request.tx_data.slot == target_ &&
                "DlSlotRequest for another slot than the target");
  GSTACK_ASSERT(has_dl(target_) && "DlSlotRequest for a slot without DL symbols");
  GSTACK_ASSERT(request.dl_tti.ssb.empty() != has_ssb(target_) && "SsbPdu missing or misplaced");
  if (!request.dl_tti.ssb.empty()) {
    const phy::SsbPdu& ssb = request.dl_tti.ssb[0];
    GSTACK_ASSERT(ssb.mib < (1U << 24) && (ssb.mib & kMibSfnBits) == 0 &&
                  "the SFN field of the MIB belongs to L1");
  }
  const auto& tbs = request.tx_data.tbs;
  GSTACK_ASSERT(tbs.size() == request.dl_tti.pdsch.size() && "not one TB for every PdschPdu");
  for (const phy::PdschPdu& pdu : request.dl_tti.pdsch) {
    GSTACK_ASSERT(1 == std::count_if(tbs.begin(), tbs.end(),
                                     [&](const phy::TxTb& tb) {
                                       return tb.pdu_index == pdu.pdu_index &&
                                              tb.tb.len == pdu.tb_size_bytes;
                                     }) &&
                  "no TB of the right size for a PdschPdu");
    check_pdsch(pdu);
  }
}

// What L1 answers with InvalidPdu (phy.md 2.3, 4.1, 6.3)
void FakeL1::check_pdsch(const phy::PdschPdu& pdu) const {
  GSTACK_ASSERT(pdu.tbs_lbrm_bytes > 0 && "InvalidPdu: tbs_lbrm_bytes is 0");
  const bool dedicated = pdu.vrb_context == phy::kVrbDedicated;
  const bool bitmap = pdu.freq.type == phy::kFreqAllocBitmap;
  GSTACK_ASSERT(
      (bitmap ? dedicated && !pdu.vrb_interleaved : pdu.freq.type == phy::kFreqAllocRange) &&
      "InvalidPdu: type of the allocation");
  // From the first RB of the BWP. Interleaving moves the RBs, but not out of it.
  const uint32_t vrb0 = dedicated ? 0 : pdu.coreset_start_prb;
  std::vector<uint32_t> rbs;
  if (bitmap) {
    for (uint32_t vrb = 0; vrb < 8 * pdu.freq.vrb_bitmap.size(); ++vrb) {
      if ((pdu.freq.vrb_bitmap[vrb / 8] >> (7 - vrb % 8) & 1) != 0) {
        rbs.push_back(vrb0 + vrb);
      }
    }
  } else {
    for (uint32_t i = 0; i < pdu.freq.n_vrb; ++i) {
      rbs.push_back(vrb0 + pdu.freq.start_vrb + i);
    }
  }
  GSTACK_ASSERT(!rbs.empty() && "InvalidPdu: an allocation without an RB");
  GSTACK_ASSERT(rbs.back() < pdu.bwp_size && "InvalidPdu: the allocation leaves the BWP");
  if (has_ssb(target_) && !pdu.vrb_interleaved) {
    // The SSB has 20 RBs and touches one more if it does not start with an RB.
    const uint32_t first = config_.ssb.offset_to_point_a / 2U;
    const uint32_t n_rb = config_.ssb.k_ssb > 0 ? 21 : 20;
    GSTACK_ASSERT(std::none_of(rbs.begin(), rbs.end(),
                               [&](uint32_t rb) {
                                 const uint32_t crb = pdu.bwp_start_crb + rb;
                                 return crb >= first && crb < first + n_rb;
                               }) &&
                  "InvalidPdu: a PDSCH on RBs of the SSB");
  }
}

bool FakeL1::send_dl(const phy::DlSlotRequest& request) noexcept {
  const rt::RtExemption exempt;
  ran_.record("L1.send_dl");
  if (full.next()) {
    return false;
  }
  check_dl(request);
  dl_sent_ = true;
  DlSent sent{.request = request, .tbs = {}, .hashes = {}};
  for (const phy::TxTb& tb : request.tx_data.tbs) {
    sent.tbs.push_back(BufferPtr::adopt(tb.tb));
    sent.hashes.push_back(hash_of(sent.tbs.back().bytes()));
  }
  dl_.emplace(now_ + config_.dl_lead_slots + 1, std::move(sent));
  keep(dl_requests, request);
  return true;
}

void FakeL1::check_ul(const phy::UlTtiRequest& request) const {
  GSTACK_ASSERT(state_ == State::Running && "UlTtiRequest while the cell is not running");
  GSTACK_ASSERT(in_tick_ && !ul_sent_ && "more than one UlTtiRequest in a tick");
  GSTACK_ASSERT(request.slot == target_ && "UlTtiRequest for another slot than the target");
  GSTACK_ASSERT(has_ul(target_) && "UlTtiRequest for a slot without UL symbols");
  GSTACK_ASSERT((request.pusch.empty() || slot_distance(request.pusch_due, request.slot) >= 2) &&
                "pusch_due before slot + 2");
  std::set<uint16_t> senders;
  for (const phy::PuschPdu& pdu : request.pusch) {
    GSTACK_ASSERT(senders.insert(pdu.rnti).second && "two PUSCHs of a UE in one slot");
    GSTACK_ASSERT(pdu.tb_size_bytes > 0 && pdu.tb_size_bytes + 3 <= kTbBytes && "TB size");
    GSTACK_ASSERT(pdu.rv < 4 && pdu.harq_id < 16 && "rv or harq_id");
  }
  for (const phy::PucchPdu& pdu : request.pucch) {
    GSTACK_ASSERT(senders.insert(pdu.rnti).second && "a UE sends one PUCCH or one PUSCH in a slot");
  }
  for (const phy::HarqRelease& entry : request.harq_release) {
    GSTACK_ASSERT(entry.harq_mask != 0 && "HarqRelease without a process");
  }
}

void FakeL1::expect(uint32_t handle, bool crc, bool uci) {
  GSTACK_ASSERT(open_.emplace(handle, std::pair{crc, uci}).second &&
                "the handle belongs to a PDU without a result yet");
}

bool FakeL1::send_ul(const phy::UlTtiRequest& request) noexcept {
  const rt::RtExemption exempt;
  ran_.record("L1.send_ul");
  if (full.next()) {
    return false;
  }
  check_ul(request);
  ul_sent_ = true;
  for (const phy::PuschPdu& pdu : request.pusch) {
    expect(pdu.handle, true, pdu.uci.harq_bits + pdu.uci.csi1_bits + pdu.uci.csi2_bits > 0);
  }
  for (const phy::PucchPdu& pdu : request.pucch) {
    expect(pdu.handle, false, true);
  }
  ul_.emplace(now_ + config_.dl_lead_slots + 1, request);
  keep(ul_requests, request);
  return true;
}

// --- The air ----------------------------------------------------------------------------------

FakeL1::Wake FakeL1::wait(phy::SlotIndication& tick) noexcept {
  const rt::RtExemption exempt;
  ran_.record("L1.wait");
  GSTACK_ASSERT(ind_ul_.empty() && ind_dl_.empty() && ind_tx_.empty() && ind_rx_.empty() &&
                after_control_.empty() && "wait() before poll() has returned false");
  if (in_tick_) {
    GSTACK_ASSERT(yielded_ && "no yield() at the end of the tick");
    if (state_ == State::Running) {
      GSTACK_ASSERT((dl_sent_ || !has_dl(target_)) &&
                    "no DlSlotRequest for a slot with DL symbols");
      GSTACK_ASSERT((ul_sent_ || !has_ul(target_)) && "no UlTtiRequest for a slot with UL symbols");
    }
    in_tick_ = false;
  }
  if (state_ == State::Stopping && ticks_left_-- == 0) {
    finish_stop();
  }
  if (response_) {
    if (response_->code == ErrorCode::InvalidConfig) {
      PhyIndication field = error(response_->message, ErrorCode::InvalidConfig, on_air());
      field.error.pdu_type = phy::PduType::ConfigField;
      field.error.pdu = config_field_;
      ind_dl_.push_back(field);
    }
    PhyIndication control = indication(PhyIndication::Type::Control, on_air());
    control.control = *response_;
    ind_dl_.push_back(control);
    response_.reset();
    return Wake::Control;
  }
  if (state_ == State::Running || state_ == State::Stopping) {
    start_tick(tick);
    return Wake::Tick;
  }
  GSTACK_ASSERT(command_ && "wait() would never return: the cell is stopped and nothing is due");
  command_ = false;
  return Wake::Command;
}

void FakeL1::start_tick(phy::SlotIndication& tick) {
  ++now_;
  const int64_t target = now_ + config_.dl_lead_slots + 1;
  target_ = slot_point(target);
  in_tick_ = true;
  yielded_ = dl_sent_ = ul_sent_ = false;
  command_ = false;  // the tick empties l2_cmd too
  tick.target = target_;
  tick.air_start_sample = static_cast<uint64_t>(
      slot_start_sample(target, config_.sample_rate_hz / 2000));  // 2000 slots per second
  tick.mono_ns = static_cast<uint64_t>(now_) * kNsPerSlot;
  if (state_ == State::Running) {
    transmit(on_air());
  }
  const auto request = ul_.find(now_ - 1);
  if (request != ul_.end()) {
    const SlotPoint slot = request->second.slot;
    const bool late = ul_late && ul_late(slot);
    if (late) {
      ind_rx_.push_back(error(MessageId::UlTti, ErrorCode::LateRequest, slot));
    }
    receive(request->second, late ? Reception::Late : Reception::InTime);
    ul_.erase(request);
  }
  deliver_due();
}

void FakeL1::transmit(SlotPoint slot) {
  const auto it = dl_.find(now_);
  if (it == dl_.end()) {
    return;  // no DL symbols, or a slot before the first target
  }
  const DlSent& sent = it->second;
  DlSlot view{.request = sent.request, .tbs = {}};
  for (size_t i = 0; i < sent.tbs.size(); ++i) {
    view.tbs.emplace_back(sent.tbs[i].bytes());
    GSTACK_ASSERT(hash_of(view.tbs[i]) == sent.hashes[i] && "a TB changed after it was sent");
  }
  switch (on_dl ? on_dl(view) : DlOutcome::Sent) {
    case DlOutcome::LateRequest:
      ind_dl_.push_back(error(MessageId::DlTti, ErrorCode::LateRequest, slot));
      break;
    case DlOutcome::SlotMissed:
      ind_tx_.push_back(error(MessageId::DlTti, ErrorCode::SlotMissed, slot));
      break;
    case DlOutcome::SlotMissedUnreported:
    case DlOutcome::Sent:
      break;
  }
  dl_.erase(it);
}

// Runs when the last sample of the slot is there. harq_release comes before the PDUs.
void FakeL1::receive(const phy::UlTtiRequest& request, Reception reception) {
  const bool on_air = reception != Reception::Stopped;
  for (const phy::HarqRelease& entry : request.harq_release) {
    release(entry.rnti, entry.harq_mask);
  }
  for (const phy::PrachPdu& pdu : request.prach) {
    if (reception == Reception::InTime && on_prach) {
      for (const phy::RachEntry& entry : on_prach(pdu, request.slot)) {
        PhyIndication rach = indication(PhyIndication::Type::Rach, request.slot);
        rach.rach = entry;
        results_.push_back({.due = now_ + 1, .indication = rach});
      }
    }
  }
  for (const phy::PucchPdu& pdu : request.pucch) {
    UciOutcome outcome = on_air && on_pucch ? on_pucch(pdu, request.slot) : UciOutcome{};
    if (reception != Reception::InTime) {
      outcome.harq.state = outcome.sr.state = DetState::NotProcessed;
      outcome.csi1.state = outcome.csi2.state = DetState::NotProcessed;
      outcome.ticks = 2;
    }
    const auto source = pdu.format == 0   ? phy::UciEntry::Source::PucchF0
                        : pdu.format == 1 ? phy::UciEntry::Source::PucchF1
                                          : phy::UciEntry::Source::PucchF2;
    receive_uci(pdu.handle, pdu.rnti, source,
                {pdu.harq_bits, pdu.sr_bits, pdu.csi1_bits, pdu.csi2_bits}, outcome, request.slot);
  }
  for (const phy::PuschPdu& pdu : request.pusch) {
    receive_pusch(pdu, request.slot, reception);
  }
}

void FakeL1::receive_uci(uint32_t handle, uint16_t rnti, phy::UciEntry::Source source,
                         const std::array<uint16_t, 4>& bits, const UciOutcome& outcome,
                         SlotPoint slot) {
  GSTACK_ASSERT(outcome.ticks >= 2 && "test: no result is ready before slot + 2");
  PhyIndication result = indication(PhyIndication::Type::Uci, slot);
  phy::UciEntry entry{};
  entry.handle = handle;
  entry.rnti = rnti;
  entry.source = source;
  entry.sinr_db = outcome.sinr_db;
  entry.timing_offset_ns = outcome.timing_offset_ns;
  const std::array<const UciPart*, 4> from{&outcome.harq, &outcome.sr, &outcome.csi1,
                                           &outcome.csi2};
  const std::array<phy::UciPart*, 4> to{&entry.harq, &entry.sr, &entry.csi1, &entry.csi2};
  uint16_t offset = 0;
  for (size_t part = 0; part < from.size(); ++part) {
    const UciPart& in = *from[part];
    *to[part] = {.bit_offset = offset,
                 .n_bits = bits[part],
                 .crc = in.state == DetState::Present ? in.crc : phy::CrcStatus::NotPresent,
                 .detection = {.state = in.state, .margin_db = margin_of(in.state)}};
    if (in.state == DetState::Present && bits[part] > 0) {
      GSTACK_ASSERT(in.bits.size() == bits[part] && "test: another number of UCI bits is due");
      for (size_t i = 0; i < in.bits.size(); ++i) {
        const size_t at = offset + i;
        entry.payload[at / 8] |= static_cast<uint8_t>((in.bits[i] ? 0x80U : 0U) >> (at % 8));
      }
    }
    offset = static_cast<uint16_t>(offset + bits[part]);
  }
  result.uci = entry;
  results_.push_back({.due = now_ - 1 + outcome.ticks, .indication = result});
}

void FakeL1::receive_pusch(const phy::PuschPdu& pdu, SlotPoint slot, Reception reception) {
  PuschOutcome outcome =
      on_pusch && reception != Reception::Stopped ? on_pusch(pdu, slot) : PuschOutcome{};
  GSTACK_ASSERT(outcome.ticks >= 2 && "test: no result is ready before slot + 2");
  if (reception != Reception::InTime) {
    outcome.state = DetState::NotProcessed;
    outcome.ticks = 2;
  }
  if (outcome.state != DetState::Present) {
    outcome.uci.harq.state = outcome.uci.csi1.state = outcome.uci.csi2.state = outcome.state;
  }
  if (pdu.uci.harq_bits + pdu.uci.csi1_bits + pdu.uci.csi2_bits > 0) {
    receive_uci(pdu.handle, pdu.rnti, phy::UciEntry::Source::Pusch,
                {pdu.uci.harq_bits, 0, pdu.uci.csi1_bits, pdu.uci.csi2_bits}, outcome.uci, slot);
  }

  const Process process{pdu.rnti, pdu.harq_id};
  auto record = harq_.find(process);
  GSTACK_ASSERT((pdu.new_data || record == harq_.end() || !record->second.decoding) &&
                "InvalidPdu: retransmission while the process is being decoded");
  if (pdu.new_data && record != harq_.end()) {
    detach(process);
    harq_.erase(record);
    record = harq_.end();
  }

  Decoding result;
  result.due = now_ - 1 + outcome.ticks;
  result.slot = slot;
  result.crc = {.handle = pdu.handle,
                .rnti = pdu.rnti,
                .harq_id = pdu.harq_id,
                .tb_ok = false,
                .pusch = {.state = outcome.state, .margin_db = margin_of(outcome.state)},
                .deadline_hit = false,
                .n_cb = 1,
                .cb_ok_mask = 0,
                .ldpc_iterations = 0,
                .sinr_db = outcome.sinr_db,
                .rsrp_dbfs = -30,
                .rssi_dbfs = -30,
                .cfo_hz = 0,
                .timing_offset_ns = outcome.timing_offset_ns};
  if (outcome.state == DetState::Present) {
    if (record == harq_.end()) {
      record = harq_.emplace(process, Record{}).first;
      record->second.tb_size_bytes = pdu.tb_size_bytes;
      record->second.ldpc_base_graph = pdu.ldpc_base_graph;
    }
    Record& harq = record->second;
    GSTACK_ASSERT(harq.tb_size_bytes == pdu.tb_size_bytes &&
                  harq.ldpc_base_graph == pdu.ldpc_base_graph &&
                  "InvalidPdu: the TB size or base graph changed in a retransmission");
    GSTACK_ASSERT(!harq.decoded && "retransmission of a TB that was decoded");
    harq.rvs |= static_cast<uint8_t>(1U << pdu.rv);
    harq.decoding = true;
    if (!harq.tb && !outcome.pool_exhausted) {
      harq.tb = tb_ul_->try_acquire();
    }
    result.process = process;
    result.pool_exhausted = !harq.tb;
    result.crc.deadline_hit = outcome.deadline_hit && !result.pool_exhausted;
    result.crc.tb_ok = outcome.good && !result.crc.deadline_hit && !result.pool_exhausted &&
                       (harq.rvs & kSelfDecodableRvs) != 0;
    if (result.crc.tb_ok) {
      result.crc.cb_ok_mask = 1;
      result.tb = std::move(harq.tb);
      result.tb.set_window(0, pdu.tb_size_bytes);
      const std::span<uint8_t> bytes = result.tb.bytes();
      GSTACK_ASSERT(outcome.tb.size() <= bytes.size() && "test: the data is larger than the TB");
      std::fill(std::copy(outcome.tb.begin(), outcome.tb.end(), bytes.begin()), bytes.end(),
                uint8_t{0});
    }
  }
  decoding_.push_back(std::move(result));
}

// HarqRelease, and the end of a record in general: a running decoder is detached and reports later
// (phy.md 6.1).
void FakeL1::release(Rnti rnti, uint16_t harq_mask) {
  for (uint8_t id = 0; id < 16; ++id) {
    if ((harq_mask >> id & 1) != 0) {
      detach({rnti, id});
      harq_.erase({rnti, id});
    }
  }
}

void FakeL1::detach(Process process) {
  for (Decoding& decoding : decoding_) {
    if (decoding.process == process) {
      decoding.process.reset();
      decoding.tb.reset();
      decoding.pool_exhausted = false;
      decoding.crc.tb_ok = decoding.crc.deadline_hit = false;
      decoding.crc.cb_ok_mask = 0;
      decoding.crc.pusch.state = DetState::NotProcessed;
      decoding.due = std::min(decoding.due, now_ + 1);
    }
  }
}

// --- Results ----------------------------------------------------------------------------------

void FakeL1::finish(Decoding& decoding, std::deque<PhyIndication>& to) {
  const auto entry = open_.find(decoding.crc.handle);
  GSTACK_ASSERT(entry != open_.end() && entry->second.first && "fake: a second Crc for a PDU");
  entry->second.first = false;
  if (!entry->second.second) {
    open_.erase(entry);
  }
  if (decoding.process) {
    Record& record = harq_.at(*decoding.process);
    record.decoding = false;
    record.decoded = decoding.crc.tb_ok;
  }
  // The Error comes first: once L2 has the Crc, it knows how the PUSCH went (phy.md 6.1).
  if (decoding.pool_exhausted) {
    PhyIndication exhausted = error(MessageId::UlTti, ErrorCode::PoolExhausted, decoding.slot);
    exhausted.error.pdu_type = phy::PduType::Pusch;
    exhausted.error.rnti = decoding.crc.rnti;
    exhausted.error.pdu = decoding.crc.handle;
    to.push_back(exhausted);
  }
  PhyIndication crc = indication(PhyIndication::Type::Crc, decoding.slot);
  crc.crc = decoding.crc;
  to.push_back(crc);
  if (decoding.crc.tb_ok) {
    PhyIndication data = indication(PhyIndication::Type::RxData, decoding.slot);
    data.rx_data = {.handle = decoding.crc.handle,
                    .rnti = decoding.crc.rnti,
                    .harq_id = decoding.crc.harq_id,
                    .tb = decoding.tb.release()};
    to.push_back(data);
  }
}

void FakeL1::emit_uci(const PhyIndication& result, std::deque<PhyIndication>& to) {
  const auto entry = open_.find(result.uci.handle);
  GSTACK_ASSERT(entry != open_.end() && entry->second.second && "fake: a second Uci for a PDU");
  entry->second.second = false;
  if (!entry->second.first) {
    open_.erase(entry);
  }
  to.push_back(result);
}

void FakeL1::deliver_due() {
  for (Result& result : results_) {
    if (result.due <= now_) {
      if (result.indication.type == PhyIndication::Type::Uci) {
        emit_uci(result.indication, ind_ul_);
      } else {
        ind_rx_.push_back(result.indication);
      }
    }
  }
  std::erase_if(results_, [&](const Result& result) { return result.due <= now_; });
  for (Decoding& decoding : decoding_) {
    if (decoding.due <= now_) {
      finish(decoding, ind_ul_);
    }
  }
  std::erase_if(decoding_, [&](const Decoding& decoding) { return decoding.due <= now_; });
}

// L2 finds the rest of the results only after it has taken the Control off its ring: the two rings
// are independent, and phy.md 6.4 asks for one more look at ind_ul and ind_rx. TBs whose decoder is
// done have the usual result and their RxData; the other decoders are cancelled.
void FakeL1::finish_stop() {
  const auto done = [&](const Decoding& decoding) { return decoding.due <= now_ + 1; };
  for (Decoding& decoding : decoding_) {
    if (done(decoding)) {
      finish(decoding, after_control_);
    }
  }
  std::erase_if(decoding_, done);
  dl_.clear();
  for (const auto& [slot, request] : ul_) {
    receive(request, Reception::Stopped);
  }
  ul_.clear();
  for (const Result& result : results_) {
    if (result.indication.type == PhyIndication::Type::Uci) {
      emit_uci(result.indication, after_control_);
    } else {
      after_control_.push_back(result.indication);
    }
  }
  results_.clear();
  release_all();
  for (Decoding& decoding : decoding_) {
    finish(decoding, after_control_);
  }
  decoding_.clear();
  GSTACK_ASSERT(open_.empty() && "fake: a PDU without a result");
  state_ = State::Configured;
  answer(MessageId::Stop, ErrorCode::Ok);
}

void FakeL1::release_all() {
  while (!harq_.empty()) {
    const Process process = harq_.begin()->first;
    release(process.first, static_cast<uint16_t>(1U << process.second));
  }
}

bool FakeL1::poll(PhyIndication& result) noexcept {
  const rt::RtExemption exempt;
  ran_.record("L1.poll");
  for (std::deque<PhyIndication>* ring : {&ind_ul_, &ind_dl_, &ind_tx_, &ind_rx_}) {
    if (!ring->empty()) {
      result = ring->front();
      ring->pop_front();
      if (result.type == PhyIndication::Type::Control) {
        ind_ul_.swap(after_control_);
      }
      return true;
    }
  }
  return false;
}

void FakeL1::yield() noexcept {
  const rt::RtExemption exempt;
  ran_.record("L1.yield");
  GSTACK_ASSERT(in_tick_ && !yielded_ && "yield() belongs to the end of a tick");
  yielded_ = true;
}

}  // namespace gstack::ran::fakes
