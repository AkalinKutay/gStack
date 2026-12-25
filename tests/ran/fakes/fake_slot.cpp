#include "tests/ran/fakes/fake_slot.h"

#include <algorithm>
#include <utility>

namespace gstack::ran::fakes {
namespace {

using Command = L2Command::Type;
using Event = L2Event::Type;

constexpr Lcid kMaxSrbLcid = 2, kMaxLcid = 32;

template <class F>
void for_each_lcid(uint64_t mask, F&& f) {
  for (Lcid lcid = 0; lcid < 64; ++lcid) {
    if ((mask >> lcid & 1) != 0) {
      f(lcid);
    }
  }
}

uint64_t mask_of(const std::map<Lcid, FakeSlot::Bearer>& bearers) {
  uint64_t mask = 0;
  for (const auto& [lcid, bearer] : bearers) {
    mask |= uint64_t{1} << lcid;
  }
  return mask;
}

}  // namespace

FakeSlot::~FakeSlot() {
  for (auto& [index, ue] : ues_) {
    for (auto& [lcid, bearer] : ue.bearers) {
      for (const RlcSdu& sdu : bearer.held) {
        BufferPtr::adopt(sdu.sdu);
      }
    }
  }
}

bool FakeSlot::knows(UeKey key) const noexcept {
  const auto it = ues_.find(key.index);
  return it != ues_.end() && it->second.key == key;
}

const FakeSlot::Ue& FakeSlot::ue(UeKey key) const {
  GSTACK_ASSERT(knows(key) && "ran-slot does not know this UE");
  return ues_.at(key.index);
}

FakeSlot::Ue& FakeSlot::known(UeKey key) {
  GSTACK_ASSERT(knows(key) && "ran-slot does not know this UE");
  return ues_.at(key.index);
}

void FakeSlot::run() {
  ran_.record("Slot.run");
  L2Command command{};
  while (rings_.l2_cmd.try_pop(command)) {
    GSTACK_ASSERT((!last_seq_ || command.seq > *last_seq_) && "seq does not increase");
    last_seq_ = command.seq;
    apply(command);
    commands.push_back(command);
  }
  RlcSdu sdu{};
  while (rings_.dl_srb.try_pop(sdu)) {
    take(sdu, dl_srb);
  }
  while (rings_.dl_sdu.try_pop(sdu)) {
    take(sdu, dl_sdu);
  }
}

void FakeSlot::apply(const L2Command& command) {
  switch (command.type) {
    case Command::StartCell:
    case Command::StopCell:
    case Command::SetAdmission:
    case Command::SetMib:
    case Command::SetSystemInfo:
    case Command::Page:
      GSTACK_ASSERT(command.ue == kNoUe && "a command for the cell carries kNoUe");
      apply_cell(command);
      break;
    case Command::CcchResponse:
      answer_ccch(command);
      break;
    case Command::AddUe:
      add_ue(command);
      break;
    case Command::ReconfigureUe:
      prepare(command);
      break;
    case Command::ActivateConfig:
      activate(known(command.ue));
      break;
    case Command::RemoveUe:
      remove_ue(command.ue);
      break;
    case Command::QuiesceBearers:
      quiesce(known(command.ue), command);
      break;
    case Command::ResumeBearers:
      resume(known(command.ue), command.bearers);
      break;
    case Command::RemoveBearers:
      remove_bearers(known(command.ue), command);
      break;
  }
}

// --- The cell ---------------------------------------------------------------------------------

void FakeSlot::apply_cell(const L2Command& command) {
  const auto answer = [&](phy::ErrorCode error) {
    L2Event event{};
    event.type = Event::CellState;
    event.ue = kNoUe;
    event.cell = {.running = running_, .error = error};
    send_event(event);
  };
  if (command.type == Command::StartCell) {
    GSTACK_ASSERT(!running_ && "the cell is running");
    GSTACK_ASSERT(mib && system_info.contains(0) && "StartCell without MIB and SIB1");
    const phy::ErrorCode error = std::exchange(start_error, {}).value_or(phy::ErrorCode::Ok);
    running_ = error == phy::ErrorCode::Ok;
    answer(error);
  } else if (command.type == Command::StopCell) {
    GSTACK_ASSERT(running_ && "the cell is not running");
    running_ = false;
    while (!tc_rntis_.empty()) {
      expire(*tc_rntis_.begin());
    }
    for (auto& [index, ue] : ues_) {
      ue.failed = L2Event::RlfCause::RlcMaxRetx;
    }
    answer(phy::ErrorCode::Ok);
  } else if (command.type == Command::SetAdmission) {
    GSTACK_ASSERT(
        (command.admission.backoff_index <= 13 || command.admission.backoff_index == 0xFF) &&
        "backoff_index");
    admission = command.admission;
  } else if (command.type == Command::SetMib) {
    GSTACK_ASSERT(command.mib < (1U << 24) && "the MIB has 24 bits");
    mib = command.mib;
  } else if (command.type == Command::SetSystemInfo) {
    const BufferPtr sdu = BufferPtr::adopt(command.system_info.sdu);
    GSTACK_ASSERT(sdu && "SetSystemInfo without a message");
    system_info[command.system_info.index] = copy_of(sdu.bytes());
  } else {
    const BufferPtr pcch = BufferPtr::adopt(command.page.pcch);
    GSTACK_ASSERT(pcch && command.page.sfn < kFrames && "Page without a message or frame");
    pages.push_back({.sfn = command.page.sfn, .pcch = copy_of(pcch.bytes())});
  }
}

// --- UEs --------------------------------------------------------------------------------------

// ran-cp has an index back when it has read its ConfigReleased.
void FakeSlot::check_config_count(const Ue& ue) {
  const uint32_t read = next_seq_ - static_cast<uint32_t>(rings_.l2_evt.size());
  std::erase_if(returned_, [&](const auto& event) { return event.first < read; });
  const auto unread = std::count_if(returned_.begin(), returned_.end(),
                                    [&](const auto& event) { return event.second == ue.key; });
  const int held = (ue.active != kNoUeConfig ? 1 : 0) + (ue.prepared != kNoUeConfig ? 1 : 0);
  GSTACK_ASSERT(static_cast<size_t>(unread + held) < kUeConfigs / kMaxUe &&
                "a fifth configuration of a UE before ConfigReleased (10.3)");
}

const UeL2Config& FakeSlot::take_config(uint16_t index) {
  GSTACK_ASSERT(index < kUeConfigs && "no index of the UeConfigPool");
  GSTACK_ASSERT(held_configs_.insert(index).second &&
                "ran-slot holds this configuration: ConfigReleased has not come yet");
  const UeL2Config& config = configs_.view(index);
  std::set<Lcid> lcids;
  for (const LogicalChannelConfig& channel : config.channels) {
    GSTACK_ASSERT(lcids.insert(channel.lcid).second && "an LCID is configured twice");
    GSTACK_ASSERT(channel.lcid >= 1 && channel.lcid <= kMaxLcid && "LCID");
    GSTACK_ASSERT(
        (channel.lcid <= kMaxSrbLcid ? channel.drb == 0 : drb_lcid(channel.drb) == channel.lcid) &&
        "the LCID does not belong to the DRB (6.8.6)");
  }
  GSTACK_ASSERT(lcids.contains(1) && "a UE without SRB1");
  return config;
}

void FakeSlot::return_config(UeKey ue, uint16_t index) {
  if (index == kNoUeConfig) {
    return;
  }
  held_configs_.erase(index);
  L2Event event{};
  event.type = Event::ConfigReleased;
  event.ue = ue;
  event.config = index;
  returned_.emplace_back(next_seq_, ue);
  send_event(event);
}

void FakeSlot::add_ue(const L2Command& command) {
  GSTACK_ASSERT(command.ue != kNoUe && static_cast<size_t>(command.ue.index) < kMaxUe && "UE key");
  GSTACK_ASSERT(!ues_.contains(command.ue.index) && "the UE index is in use");
  GSTACK_ASSERT((tc_rntis_.contains(command.ue_config.c_rnti) ||
                 expired_.contains(command.ue_config.c_rnti)) &&
                "AddUe for an unknown TC-RNTI");
  const UeL2Config& config = take_config(command.ue_config.config);
  GSTACK_ASSERT(config.channels.size() == 1 && "AddUe opens SRB1 only");
  Ue ue;
  ue.key = command.ue;
  ue.c_rnti = command.ue_config.c_rnti;
  ue.active = command.ue_config.config;
  ue.last_epoch = config.channels[0].epoch;
  ue.bearers[1] = {.epoch = config.channels[0].epoch,
                   .dl_open = true,
                   .held = {},
                   .last_sn = {},
                   .mode = config.channels[0].rlc.mode};
  ue.used.insert(1);
  ues_.emplace(command.ue.index, std::move(ue));
}

void FakeSlot::answer_ccch(const L2Command& command) {
  const BufferPtr message = BufferPtr::adopt(command.ccch.sdu);
  GSTACK_ASSERT(message && "CcchResponse without a message");
  const Rnti tc_rnti = command.ccch.tc_rnti;
  if (expired_.contains(tc_rnti)) {
    ++dropped;
    return;
  }
  GSTACK_ASSERT(tc_rntis_.erase(tc_rnti) == 1 && "CcchResponse for an unknown TC-RNTI");
  const bool reject = command.ue == kNoUe;
  GSTACK_ASSERT(command.ccch.release_rnti == reject && "only an RRCReject frees the TC-RNTI");
  GSTACK_ASSERT((reject || (knows(command.ue) && ue(command.ue).c_rnti == tc_rnti)) &&
                "AddUe comes before the CcchResponse of an RRCSetup");
  ccch.push_back({.ue = command.ue,
                  .tc_rnti = tc_rnti,
                  .reject = reject,
                  .message = copy_of(message.bytes())});
}

void FakeSlot::prepare(const L2Command& command) {
  Ue& ue = known(command.ue);
  check_config_count(ue);
  const UeL2Config& config = take_config(command.ue_config.config);
  return_config(ue.key, std::exchange(ue.prepared, command.ue_config.config));
  ue.told = false;
  const uint16_t last_epoch = ue.last_epoch;
  std::set<Lcid> kept;
  for (const LogicalChannelConfig& channel : config.channels) {
    kept.insert(channel.lcid);
    if (const auto bearer = ue.bearers.find(channel.lcid); bearer != ue.bearers.end()) {
      // TS 38.331 V17.18.0 6.3.2, rlc-Config
      GSTACK_ASSERT(bearer->second.mode == channel.rlc.mode &&
                    "the RLC mode of a bearer cannot change");
      continue;
    }
    GSTACK_ASSERT(newer_epoch(channel.epoch, last_epoch) && "a new bearer needs a new epoch");
    GSTACK_ASSERT((ue.last_epoch == last_epoch || ue.last_epoch == channel.epoch) &&
                  "the new bearers of one command share an epoch");
    GSTACK_ASSERT(ue.used.insert(channel.lcid).second &&
                  "an LCID is used again before the next key change (6.8.6)");
    ue.last_epoch = channel.epoch;
    ue.bearers[channel.lcid] = {.epoch = channel.epoch,
                                .dl_open = false,
                                .held = {},
                                .last_sn = {},
                                .mode = channel.rlc.mode};
    ran_.order.add(ue.key, channel.epoch, command.seq, true);
    if (channel.drb != 0) {
      ran_.modes.add(ue.key, channel.drb, channel.epoch, channel.rlc.mode == RlcConfig::Mode::Am);
    }
  }
  for (auto& [lcid, bearer] : ue.bearers) {
    bearer.dl_open = bearer.dl_open && kept.contains(lcid);
  }
}

void FakeSlot::activate(Ue& ue) {
  GSTACK_ASSERT(ue.prepared != kNoUeConfig && "ActivateConfig without a prepared configuration");
  GSTACK_ASSERT((!ue.bare || ue.told) &&
                "ActivateConfig for a re-established UE that has not got a configuration (6.5)");
  ue.bare = false;
  return_config(ue.key, std::exchange(ue.active, std::exchange(ue.prepared, kNoUeConfig)));
}

void FakeSlot::remove_ue(UeKey key) {
  Ue& ue = known(key);
  return_config(key, ue.active);
  return_config(key, ue.prepared);
  for (auto& [lcid, bearer] : ue.bearers) {
    for (const RlcSdu& sdu : bearer.held) {
      BufferPtr::adopt(sdu.sdu);
    }
  }
  ues_.erase(key.index);
}

// --- Bearers (9.5) ----------------------------------------------------------------------------

void FakeSlot::quiesce(Ue& ue, const L2Command& command) {
  const L2Command::Bearers& bearers = command.bearers;
  GSTACK_ASSERT(bearers.lcid_mask == mask_of(ue.bearers) &&
                "a re-establishment covers all bearers, also unused ones");
  GSTACK_ASSERT(newer_epoch(bearers.epoch, ue.last_epoch) && "a new epoch is needed");
  ue.last_epoch = bearers.epoch;
  if (mask_of(ue.bearers) >> (kMaxSrbLcid + 1) != 0) {
    ran_.order.add(ue.key, bearers.epoch, command.seq, false);
  }
  if (bearers.on_arrival) {
    GSTACK_ASSERT(!ue.refresh && "a key refresh waits already");
    GSTACK_ASSERT(bearers.rnti >= kFirstRefreshRnti && bearers.rnti <= kLastRefreshRnti &&
                  "the C-RNTI of a key refresh is not from the range of ran-cp");
    GSTACK_ASSERT(std::none_of(ues_.begin(), ues_.end(),
                               [&](const auto& item) {
                                 return item.second.c_rnti == bearers.rnti ||
                                        (item.second.refresh &&
                                         item.second.refresh->rnti == bearers.rnti);
                               }) &&
                  "the C-RNTI is in use");
    ue.refresh = bearers;
    return;
  }
  GSTACK_ASSERT((tc_rntis_.erase(bearers.rnti) == 1 || expired_.contains(bearers.rnti)) &&
                "re-establishment for an unknown TC-RNTI");
  ue.bare = true;
  change_over(ue, bearers);
}

// All bearers at once, before any other PDU of the UE. The barriers are the last messages before
// the new epoch.
void FakeSlot::change_over(Ue& ue, const L2Command::Bearers& bearers) {
  ue.refresh.reset();
  ue.arriving = bearers.on_arrival;
  ue.failed.reset();
  ue.c_rnti = bearers.rnti;
  ue.used.clear();
  for (auto& [lcid, bearer] : ue.bearers) {
    for (const RlcSdu& sdu : bearer.held) {
      BufferPtr::adopt(sdu.sdu);
    }
    // resume_mask is not read with on_arrival: the first PUSCH on the new C-RNTI opens the DL.
    const bool open = !bearers.on_arrival && (bearers.resume_mask >> lcid & 1) != 0;
    bearer = {
        .epoch = bearers.epoch, .dl_open = open, .held = {}, .last_sn = {}, .mode = bearer.mode};
    ue.used.insert(lcid);
    const BearerId id{.ue = ue.key, .lcid = lcid, .epoch = bearers.epoch};
    const RlcRxSdu barrier{.bearer = id, .sdu = {}, .barrier = true};
    if (lcid <= kMaxSrbLcid) {
      GSTACK_ASSERT(rings_.ul_srb.try_push(barrier) && "ul_srb is full");
    } else {
      GSTACK_ASSERT(rings_.rlc_status.try_push(
                        {.type = RlcStatus::Type::Barrier, .bearer = id, .value = 0}) &&
                    "rlc_status is full");
      GSTACK_ASSERT(rings_.ul_sdu.try_push(barrier) && "ul_sdu is full");
    }
  }
}

void FakeSlot::resume(Ue& ue, const L2Command::Bearers& bearers) {
  GSTACK_ASSERT(bearers.lcid_mask != 0 && "ResumeBearers without a bearer");
  for_each_lcid(bearers.lcid_mask, [&](Lcid lcid) {
    const auto it = ue.bearers.find(lcid);
    GSTACK_ASSERT(it != ue.bearers.end() && it->second.epoch == bearers.epoch &&
                  "ResumeBearers for an unknown bearer or another epoch");
    it->second.dl_open = true;
  });
  send_held(ue);
}

void FakeSlot::send_held(Ue& ue) {
  for (auto& [lcid, bearer] : ue.bearers) {
    if (bearer.dl_open && !ue.failed) {
      for (const RlcSdu& sdu : std::exchange(bearer.held, {})) {
        reach_ue(bearer, sdu, lcid <= kMaxSrbLcid ? dl_srb : dl_sdu);
      }
    }
  }
}

void FakeSlot::remove_bearers(Ue& ue, const L2Command& command) {
  const L2Command::Bearers& bearers = command.bearers;
  GSTACK_ASSERT(bearers.lcid_mask != 0 && "RemoveBearers without a bearer");
  GSTACK_ASSERT(newer_epoch(bearers.epoch, ue.last_epoch) && "a new epoch is needed");
  ue.last_epoch = bearers.epoch;
  ran_.order.add(ue.key, bearers.epoch, command.seq, false);
  for_each_lcid(bearers.lcid_mask, [&](Lcid lcid) {
    const auto it = ue.bearers.find(lcid);
    GSTACK_ASSERT(it != ue.bearers.end() && lcid > kMaxSrbLcid &&
                  "RemoveBearers for an SRB or an unknown bearer");
    for (const uint16_t index : {ue.active, ue.prepared}) {
      GSTACK_ASSERT(
          (index == kNoUeConfig ||
           std::none_of(configs_.view(index).channels.begin(), configs_.view(index).channels.end(),
                        [&](const auto& channel) { return channel.lcid == lcid; })) &&
          "RemoveBearers for a bearer that a configuration still has");
    }
    for (const RlcSdu& sdu : it->second.held) {
      BufferPtr::adopt(sdu.sdu);
    }
    ue.bearers.erase(it);
  });
}

// --- Data -------------------------------------------------------------------------------------

void FakeSlot::reach_ue(Bearer& bearer, const RlcSdu& sdu, std::vector<DlMessage>& to) {
  const BufferPtr data = BufferPtr::adopt(sdu.sdu);
  bearer.last_sn = sdu.pdcp_sn;
  to.push_back({.bearer = sdu.bearer, .pdcp_sn = sdu.pdcp_sn, .pdu = copy_of(data.bytes())});
}

void FakeSlot::take(const RlcSdu& sdu, std::vector<DlMessage>& to) {
  if (!knows(sdu.bearer.ue)) {
    BufferPtr::adopt(sdu.sdu);
    ++dropped;
    return;
  }
  Ue& ue = known(sdu.bearer.ue);
  const auto it = ue.bearers.find(sdu.bearer.lcid);
  if (it == ue.bearers.end() || it->second.epoch != sdu.bearer.epoch) {
    GSTACK_ASSERT(!newer_epoch(sdu.bearer.epoch, ue.last_epoch) &&
                  "SDU of an epoch that no command has announced (9.5)");
    BufferPtr::adopt(sdu.sdu);
    ++dropped;
    return;
  }
  ue.told = ue.told || sdu.bearer.lcid == 1;
  if (it->second.dl_open && !ue.failed) {
    reach_ue(it->second, sdu, to);
  } else {
    it->second.held.push_back(sdu);
  }
}

// --- What the UEs send ------------------------------------------------------------------------

void FakeSlot::send_event(L2Event event) {
  if (event.type == Event::RadioLinkFailure) {
    Ue& ue = known(event.ue);
    GSTACK_ASSERT(!ue.refresh && "test: no RadioLinkFailure while a key refresh waits (9.5)");
    GSTACK_ASSERT(!ue.failed && "test: the link has failed already");
    ue.failed = event.rlf.cause;
    event.rlf.epoch = ue.bearers.at(1).epoch;
  }
  event.seq = next_seq_++;
  event.slot = {.hsfn = 0, .sfn = 0, .slot = 0};
  GSTACK_ASSERT(rings_.l2_evt.try_push(event) && "l2_evt is full");
}

Rnti FakeSlot::send_ccch(std::span<const uint8_t> message) {
  GSTACK_ASSERT(running_ && admission && admission->ra_enabled && "test: random access is closed");
  const Rnti tc_rnti = next_tc_rnti_++;
  tc_rntis_.insert(tc_rnti);
  BufferPtr sdu = ran_.buffer(message);
  L2Event event{};
  event.type = Event::UlCcch;
  event.ue = kNoUe;
  event.ul_ccch = {.tc_rnti = tc_rnti, .sdu = sdu.release()};
  send_event(event);
  return tc_rnti;
}

// The UE was heard: by a Msg3 with its C-RNTI, or on the grant for its SR.
void FakeSlot::recover(Ue& ue) {
  ue.failed.reset();
  L2Event event{};
  event.type = Event::RadioLinkRecovered;
  event.ue = ue.key;
  send_event(event);
  send_held(ue);
}

void FakeSlot::expire(Rnti tc_rnti) {
  GSTACK_ASSERT(tc_rntis_.erase(tc_rnti) == 1 && "test: no UE waits with this TC-RNTI");
  expired_.insert(tc_rnti);
}

void FakeSlot::send_c_rnti(Rnti c_rnti) {
  GSTACK_ASSERT(running_ && admission && admission->ra_enabled && "test: random access is closed");
  for (auto& [index, ue] : ues_) {
    if (ue.refresh && ue.refresh->rnti == c_rnti) {
      const L2Command::Bearers bearers = *ue.refresh;
      change_over(ue, bearers);
      return;
    }
    if (ue.c_rnti == c_rnti) {
      if (ue.arriving || ue.failed == L2Event::RlfCause::RlcMaxRetx) {
        return;
      }
      if (ue.failed) {
        recover(ue);
      }
      L2Event event{};
      event.type = Event::UlResourcesLost;
      event.ue = ue.key;
      send_event(event);
      return;
    }
  }
  GSTACK_ASSERT(false && "test: no UE has this C-RNTI");
}

void FakeSlot::send_srb(UeKey key, Lcid lcid, std::span<const uint8_t> pdcp_pdu) {
  Ue& from = known(key);
  GSTACK_ASSERT((!from.failed || from.failed == L2Event::RlfCause::Dtx) &&
                "test: the UE has no SR resource or its SR gets no grant");
  if (from.failed) {
    recover(from);
  }
  if (std::exchange(from.arriving, false)) {
    for (auto& [id, bearer] : from.bearers) {
      bearer.dl_open = true;
    }
    send_held(from);
  }
  const Bearer& bearer = from.bearers.at(lcid);
  BufferPtr sdu = ran_.buffer(pdcp_pdu);
  GSTACK_ASSERT(rings_.ul_srb.try_push({.bearer = {.ue = key, .lcid = lcid, .epoch = bearer.epoch},
                                        .sdu = sdu.release(),
                                        .barrier = false}) &&
                "ul_srb is full");
}

void FakeSlot::acknowledge_srb(UeKey key, Lcid lcid) {
  const Bearer& bearer = ue(key).bearers.at(lcid);
  GSTACK_ASSERT(bearer.last_sn && "test: nothing was sent on this SRB");
  L2Event event{};
  event.type = Event::SrbDelivered;
  event.ue = key;
  event.srb_delivered = {.lcid = lcid, .epoch = bearer.epoch, .pdcp_sn_up_to = *bearer.last_sn};
  send_event(event);
}

}  // namespace gstack::ran::fakes
