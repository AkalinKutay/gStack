#include "tests/ran/up/sim.h"

#include <algorithm>
#include <utility>

namespace gstack::ran::test {
namespace {

using fakes::newer_epoch;

constexpr uint32_t kUlFlow = 0x8000'0000;

size_t size_of(uint32_t number) {
  return number % 97 == 5 ? 8990 : number % 5 == 0 ? 1400 : 8 + number % 120;
}

}  // namespace

Kind kind_of(DrbId drb) {
  switch (drb % 3) {
    case 0:
      return {.rlc_am = false, .integrity = true, .status_report = false};
    case 1:
      return {.rlc_am = true, .integrity = true, .status_report = true};
    default:
      return {.rlc_am = true, .integrity = false, .status_report = false};
  }
}

SecurityConfig sim_keys(UeKey ue, uint16_t epoch, bool integrity) {
  return security(integrity, uint32_t{ue.generation} * 7919 + static_cast<uint32_t>(ue.index) * 31 +
                                 epoch * 104'729U);
}

UpCommand sim_drb(UeKey ue, PduSessionId session, DrbId drb, Qfi qfi, bool default_drb,
                  uint16_t epoch) {
  const Kind kind = kind_of(drb);
  UpCommand add = add_drb(ue, session, drb, epoch, kind.integrity);
  UpCommand::DrbConfig& config = add.drb_config;
  config.pdcp.rlc_am = kind.rlc_am;
  config.pdcp.sn_bits = kind.rlc_am ? 18 : 12;
  config.pdcp.t_reordering_ms = kind.rlc_am ? 80 : 40;
  config.pdcp.status_report_required = kind.status_report;
  config.pdcp.sdap_dl_header = config.sdap.dl_header = drb % 3 == 2;
  config.sdap.default_drb = default_drb;
  config.sdap.qfi_mask = uint64_t{1} << qfi;
  config.sec = sim_keys(ue, epoch, kind.integrity);
  return add;
}

Bytes numbered(uint32_t flow, uint32_t number) {
  Bytes sdu = be32(flow) + be32(number);
  sdu.resize(size_of(number), static_cast<uint8_t>(flow + number));
  return sdu;
}

std::pair<uint32_t, uint32_t> read_number(std::span<const uint8_t> sdu) {
  GSTACK_ASSERT(sdu.size() >= 8);
  const auto word = [&](size_t at) {
    return uint32_t{sdu[at]} << 24 | uint32_t{sdu[at + 1]} << 16 | uint32_t{sdu[at + 2]} << 8 |
           sdu[at + 3];
  };
  const uint32_t flow = word(0), number = word(4);
  GSTACK_ASSERT(sdu.size() == size_of(number) && "the size of an SDU has changed");
  GSTACK_ASSERT(
      std::all_of(sdu.begin() + 8, sdu.end(),
                  [&](uint8_t octet) { return octet == static_cast<uint8_t>(flow + number); }) &&
      "the content of an SDU has changed");
  return {flow, number};
}

uint32_t dl_flow(UeKey ue, Qfi qfi) {
  return uint32_t{ue.generation} << 14 | static_cast<uint32_t>(ue.index) << 6 | qfi;
}

uint64_t message_id(const RlcRxSdu& sdu) {
  return (reinterpret_cast<uintptr_t>(sdu.sdu.block) << 14) + sdu.sdu.offset;
}
uint64_t message_id(const RlcStatus& status) {
  return uint64_t{static_cast<uint8_t>(status.type)} << 32 | status.value;
}

// --- ran-cp
// ----------------------------------------------------------------------------------------

SimCp::SimCp(fakes::Rings& rings, SimRings& sim, FdNotifier& ran_up, uint32_t seed, size_t ues,
             const SimEvents& events, Witness* witness)
    : rings_(rings),
      sim_(sim),
      ran_up_(ran_up),
      random_(seed),
      events_(events),
      witness_(witness),
      ues_(ues),
      generations_(ues) {}

void SimCp::write(UpCommand command) {
  command.seq = ++seq_;
  if (witness_ != nullptr) {
    witness_->commanded(command);
  }
  GSTACK_ASSERT(rings_.up_cmd.try_push(command) && "up_cmd is full");
  ran_up_.notify();
}
void SimCp::write(const SlotCommand& command) {
  GSTACK_ASSERT(sim_.slot_cmd.try_push(command) && "slot_cmd is full");
}
void SimCp::flow(const Ue& ue, const Drb& drb, bool on) {
  GSTACK_ASSERT(
      sim_.flow_cmd.try_push({.ue = ue.key, .session = drb.session, .qfi = drb.qfi, .on = on}));
}

void SimCp::step(bool more) {
  read_events();
  for (size_t i = 0; i < ues_.size(); ++i) {
    if (!(ues_[i].key == kNoUe)) {
      progress(ues_[i]);
    }
    // Room for the commands of a UE with all its DRBs
    if (more && rings_.up_cmd.free_slots() > 64 && sim_.slot_cmd.free_slots() > 64 &&
        below(8) == 0) {
      begin(i);
    }
  }
}

bool SimCp::idle() const {
  return std::all_of(ues_.begin(), ues_.end(), [](const Ue& ue) {
    return !ue.refresh && ue.resume_in == 0 &&
           std::all_of(ue.drbs.begin(), ue.drbs.end(), [](const auto& drb) {
             return drb.second.complete_in == 0 && drb.second.waiting.empty();
           });
  });
}

void SimCp::read_events() {
  for (UpEvent event{}; rings_.up_evt.try_pop(event);) {
    using Type = UpEvent::Type;
    GSTACK_ASSERT(event.type != Type::IntegrityFailure && "ran-up has used a wrong key");
    GSTACK_ASSERT(event.type != Type::GtpErrorIndication && event.type != Type::N3PathFailure);
    if (event.type != Type::Applied) {
      continue;
    }
    if (witness_ != nullptr) {
      witness_->applied(event);
    }
    ++count["applied"];
    Ue& ue = ues_.at(static_cast<size_t>(event.ue.index));
    if (ue.key == event.ue && ue.drbs.contains(event.drb)) {
      std::erase_if(ue.drbs.at(event.drb).waiting,
                    [&](uint16_t epoch) { return !newer_epoch(epoch, event.epoch); });
    }
  }
  // The UE has changed over at the barrier of a refresh, unless that has become void.
  for (SlotEvent event{}; sim_.slot_evt.try_pop(event);) {
    Ue& ue = ues_.at(static_cast<size_t>(event.ue.index));
    if (ue.key == event.ue && ue.refresh == event.epoch) {
      ue.refresh.reset();
    }
  }
}

void SimCp::progress(Ue& ue) {
  if (ue.resume_in != 0 && --ue.resume_in == 0) {
    write(SlotCommand{.type = SlotCommand::Type::Resume,
                      .ue = ue.key,
                      .drb = 0,
                      .qfi = 0,
                      .epoch = ue.epoch,
                      .on_arrival = false,
                      .pdcp = {}});
  }
  std::vector<DrbId> to_remove;
  for (auto& [id, drb] : ue.drbs) {
    if (drb.complete_in == 0 || --drb.complete_in != 0) {
      continue;
    }
    if (drb.removing) {
      to_remove.push_back(id);
      continue;
    }
    write(SlotCommand{.type = SlotCommand::Type::Resume,
                      .ue = ue.key,
                      .drb = id,
                      .qfi = 0,
                      .epoch = ue.epoch,
                      .on_arrival = false,
                      .pdcp = {}});
    flow(ue, drb, true);
    if (drb.replaces) {
      to_remove.push_back(*std::exchange(drb.replaces, std::nullopt));
    }
  }
  for (const DrbId id : to_remove) {
    remove_drb(ue, id);
  }
}

void SimCp::begin(size_t index) {
  Ue& ue = ues_[index];
  if (ue.key == kNoUe) {
    if (below(8) < events_.add_ue) {
      add_ue(index);
    }
    return;
  }
  const bool may_wait = std::all_of(ue.drbs.begin(), ue.drbs.end(),
                                    [](const auto& drb) { return drb.second.waiting.size() < 2; });
  const bool changing = std::any_of(ue.drbs.begin(), ue.drbs.end(),
                                    [](const auto& drb) { return drb.second.complete_in != 0; });
  if (ue.refresh || ue.resume_in != 0 || changing) {
    // The link may fail in the middle of a key change.
    if (!changing && may_wait && below(8) < events_.reestablish) {
      change_keys(ue, false);
    }
    return;
  }
  uint32_t choice =
      below(events_.remove_ue + events_.add_drb + events_.remove_drb + events_.replace_drb +
            events_.reestablish + events_.refresh + events_.modify_session);
  const auto is = [&choice](uint32_t weight) {
    const bool chosen = choice < weight;
    choice -= chosen ? 0 : weight;
    return chosen;
  };
  const std::optional<DrbId> id = unused_id(ue);
  if (is(events_.remove_ue)) {
    remove_ue(ue);
  } else if (is(events_.add_drb)) {
    if (id && ue.drbs.size() < 6) {
      const auto session = static_cast<PduSessionId>(1 + below(2));
      const bool first = !ue.sessions.contains(session);
      if (first) {
        ue.sessions.insert(session);
        write(add_session(ue.key, session));
      }
      Qfi qfi = 1;
      while (std::any_of(ue.drbs.begin(), ue.drbs.end(),
                         [qfi](const auto& drb) { return drb.second.qfi == qfi; })) {
        ++qfi;
      }
      add_drb(ue, *id, session, qfi, first, std::nullopt);
    }
  } else if (is(events_.remove_drb)) {
    for (auto& [other, drb] : ue.drbs) {
      if (!drb.default_drb && below(2) == 0) {
        flow(ue, drb, false);
        drb.removing = true;
        drb.complete_in = 1 + static_cast<int>(below(10));
        break;
      }
    }
  } else if (is(events_.replace_drb)) {
    for (const auto& [old, drb] : ue.drbs) {
      const std::optional<DrbId> like = unused_id(ue, old);
      if (like && kind_of(old).rlc_am && below(2) == 0) {
        const Drb copy = drb;  // the map changes
        add_drb(ue, *like, copy.session, copy.qfi, copy.default_drb, old);
        ++count["replace DRB"];
        break;
      }
    }
  } else if (is(events_.reestablish)) {
    if (may_wait) {
      change_keys(ue, false);
    }
  } else if (is(events_.refresh)) {
    if (may_wait) {
      change_keys(ue, true);
    }
  } else if (!ue.sessions.empty()) {
    UpCommand modify = add_session(ue.key, *ue.sessions.begin(), seq_ + 1);
    modify.type = UpCommand::Type::ModifySession;
    write(modify);
    ++count["modify session"];
  }
}

void SimCp::add_ue(size_t index) {
  Ue& ue = ues_[index];
  ue = Ue{.key = {UeIndex{static_cast<uint16_t>(index)}, ++generations_[index]}};
  ue.epoch = static_cast<uint16_t>(below(3) == 0 ? 0xFFF0 + below(16) : below(100));
  ue.sessions = {1};
  write(add_session(ue.key, 1));
  add_drb(ue, 1, 1, 21, true, std::nullopt);
  ++count["add UE"];
}

void SimCp::remove_ue(Ue& ue) {
  for (const auto& [id, drb] : ue.drbs) {
    flow(ue, drb, false);
  }
  write(SlotCommand{.type = SlotCommand::Type::RemoveUe,
                    .ue = ue.key,
                    .drb = 0,
                    .qfi = 0,
                    .epoch = 0,
                    .on_arrival = false,
                    .pdcp = {}});
  write(command(UpCommand::Type::RemoveUe, ue.key));
  ue = Ue{};
  ++count["remove UE"];
}

std::optional<DrbId> SimCp::unused_id(const Ue& ue, std::optional<DrbId> like) {
  for (DrbId id = 1; id <= 29; ++id) {
    if (!ue.used.contains(id) && (!like || id % 3 == *like % 3)) {
      return id;
    }
  }
  return std::nullopt;
}

// 9.5, DRB ekleme: ran-slot, then ran-up, then the UE
void SimCp::add_drb(Ue& ue, DrbId id, PduSessionId session, Qfi qfi, bool default_drb,
                    std::optional<DrbId> replaces) {
  UpCommand add = sim_drb(ue.key, session, id, qfi, default_drb, ++ue.epoch);
  if (kind_of(id).rlc_am) {
    add.drb_config.pdcp.t_reordering_ms = events_.t_reordering_ms;
  }
  write(SlotCommand{.type = SlotCommand::Type::AddDrb,
                    .ue = ue.key,
                    .drb = id,
                    .qfi = qfi,
                    .epoch = ue.epoch,
                    .on_arrival = false,
                    .pdcp = add.drb_config.pdcp});
  write(add);
  ue.used.insert(id);
  ue.drbs[id] = {.session = session,
                 .qfi = qfi,
                 .default_drb = default_drb,
                 .replaces = replaces,
                 .complete_in = 1 + static_cast<int>(below(10)),
                 .removing = false,
                 .waiting = {}};
  ++count["add DRB"];
}

// 9.5, DRB silme: at the Complete, ran-up first
void SimCp::remove_drb(Ue& ue, DrbId id) {
  ++ue.epoch;
  UpCommand remove = command(UpCommand::Type::RemoveDrb, ue.key, ue.drbs.at(id).session, id);
  remove.epoch = ue.epoch;
  write(remove);
  write(SlotCommand{.type = SlotCommand::Type::RemoveDrb,
                    .ue = ue.key,
                    .drb = id,
                    .qfi = 0,
                    .epoch = ue.epoch,
                    .on_arrival = false,
                    .pdcp = {}});
  ue.drbs.erase(id);
  ++count["remove DRB"];
}

// 9.5, tables: ran-up first
void SimCp::change_keys(Ue& ue, bool on_arrival) {
  ++ue.epoch;
  for (auto& [id, drb] : ue.drbs) {
    UpCommand again = command(UpCommand::Type::ReestablishDrb, ue.key, drb.session, id);
    again.reestablish = {.epoch = ue.epoch,
                         .sec = sim_keys(ue.key, ue.epoch, kind_of(id).integrity)};
    write(again);
    drb.waiting.push_back(ue.epoch);
  }
  write(SlotCommand{.type = SlotCommand::Type::Quiesce,
                    .ue = ue.key,
                    .drb = 0,
                    .qfi = 0,
                    .epoch = ue.epoch,
                    .on_arrival = on_arrival,
                    .pdcp = {}});
  ue.used.clear();
  for (const auto& [id, drb] : ue.drbs) {
    ue.used.insert(id);
  }
  count["void refresh"] += !on_arrival && ue.refresh ? 1U : 0U;
  ue.refresh = on_arrival ? std::optional(ue.epoch) : std::nullopt;
  ue.resume_in = on_arrival ? 0 : 1 + static_cast<int>(below(20));
  ++count[on_arrival ? "refresh" : "reestablish"];
}

// --- ran-slot and the UEs
// ----------------------------------------------------------------------------

SimSlot::SimSlot(fakes::Rings& rings, SimRings& sim, FdNotifier& ran_up, uint32_t seed,
                 const Options& options, Witness* witness)
    : rings_(rings),
      sim_(sim),
      ran_up_(ran_up),
      random_(seed),
      options_(options),
      witness_(witness),
      ue_pdcp_(make_drb_pdcp_factory(
          PdcpSide::Ue, {.out = *ue_out_, .packets = *ue_packets_, .large_packets = *ue_large_},
          {.drbs = 256, .tx_sdus = 14'336, .tx_large_sdus = 1024})) {}

SimSlot::~SimSlot() {
  for (auto& [index, ue] : ues_) {
    for (auto& [id, bearer] : ue.bearers) {
      ue_pdcp_->close(bearer->pdcp);
    }
  }
  for (RlcSdu sdu{}; ue_out_->try_pop(sdu);) {
    BufferPtr::adopt(sdu.sdu);
  }
}

void SimSlot::Bearer::on_drb_sdu(const BearerId& /*bearer*/, uint32_t /*count*/,
                                 BufferPtr sdu) noexcept {
  if (!record->open) {
    return;  // PDCP empties its window, whatever is missing
  }
  const bool sdap_header = drb % 3 == 2;
  const auto [flow, number] = read_number(sdu.bytes().subspan(sdap_header ? 1 : 0));
  record->dl[flow].push_back(number);
}
void SimSlot::Bearer::on_drb_integrity_failure(const BearerId& /*bearer*/,
                                               uint32_t /*count*/) noexcept {
  GSTACK_ASSERT(false && "the UE cannot verify a PDU: ran-up has used a wrong key");
}
void SimSlot::Bearer::on_count_threshold(const BearerId& /*bearer*/, uint32_t /*count*/) noexcept {}

void SimSlot::take_commands() {
  for (SlotCommand command{}; sim_.slot_cmd.try_pop(command);) {
    apply(command);
  }
}

void SimSlot::apply(const SlotCommand& command) {
  using Type = SlotCommand::Type;
  Ue& ue = ues_[command.ue.index];
  if (command.type == Type::AddDrb) {
    GSTACK_ASSERT(ue.bearers.empty() || ue.key == command.ue);
    ue.key = command.ue;
    auto bearer = std::make_unique<Bearer>();
    records_.push_back(
        std::make_unique<Record>(Record{.ue = ue.key,
                                        .drb = command.drb,
                                        .qfi = command.qfi,
                                        .rlc_am = command.pdcp.rlc_am,
                                        .open = true,
                                        .dl = {},
                                        .ul_flow = kUlFlow | static_cast<uint32_t>(records_.size()),
                                        .ul_sent = 0}));
    bearer->record = records_.back().get();
    bearer->ue = ue.key;
    bearer->drb = command.drb;
    bearer->epoch = command.epoch;
    bearer->rlc_am = command.pdcp.rlc_am;
    bearer->pdcp = ue_pdcp_->open(
        {.ue = ue.key, .lcid = drb_lcid(command.drb), .epoch = command.epoch}, command.pdcp,
        sim_keys(ue.key, command.epoch, kind_of(command.drb).integrity), *bearer);
    GSTACK_ASSERT(bearer->pdcp.tx != nullptr);
    ue.bearers[command.drb] = std::move(bearer);
    return;
  }
  if (ue.bearers.empty()) {
    return;  // it never had one
  }
  GSTACK_ASSERT(ue.key == command.ue);
  switch (command.type) {
    case Type::AddDrb:
      break;
    case Type::Quiesce:
      if (command.on_arrival) {
        ue.refresh = command.epoch;
      } else {
        ue.refresh.reset();
        change_over(ue, command.epoch, false);
      }
      break;
    case Type::Resume:
      for (auto& [id, bearer] : ue.bearers) {
        if (command.drb == id || (command.drb == 0 && bearer->ue_ready)) {
          bearer->ue_ready = bearer->dl_open = true;
        }
      }
      break;
    case Type::RemoveDrb: {
      Bearer& bearer = *ue.bearers.at(command.drb);
      bearer.record->open = false;
      ue_pdcp_->close(bearer.pdcp);
      ue.bearers.erase(command.drb);
      break;
    }
    case Type::RemoveUe:
      for (auto& [id, bearer] : ue.bearers) {
        bearer->record->open = false;
        ue_pdcp_->close(bearer->pdcp);
      }
      ue = Ue{};
      break;
  }
}

// 9.5, step 4: all bearers of the UE leave their old RLC entity together.
void SimSlot::change_over(Ue& ue, uint16_t epoch, bool dl_open) {
  for (auto& [id, owned] : ue.bearers) {
    Bearer& bearer = *owned;
    if (!bearer.status_barrier_due) {
      report(bearer);
    }
    bearer.dl.clear();
    bearer.ul.clear();
    bearer.delivered.reset();
    bearer.reported_fill = 0;
    bearer.epoch = epoch;
    if (!bearer.rlc_am) {
      bearer.next_ul_sn = 0;
    }
    bearer.dl_open = dl_open && bearer.ue_ready;
    bearer.ul_barrier_due = bearer.status_barrier_due = true;
    write_barriers(bearer);

    const SecurityConfig keys = sim_keys(ue.key, epoch, kind_of(id).integrity);
    const BearerId at{.ue = ue.key, .lcid = drb_lcid(id), .epoch = epoch};
    bearer.pdcp.tx->reestablish(epoch, keys);
    bearer.pdcp.rx->reestablish(epoch, keys);
    bearer.pdcp.tx->on_status({.type = RlcStatus::Type::Barrier, .bearer = at, .value = 0});
    bearer.pdcp.rx->on_sdu({.bearer = at, .sdu = {}, .barrier = true});
  }
}

bool SimSlot::push(const RlcStatus& status) {
  if (!rings_.rlc_status.try_push(status)) {
    ++retried_;
    return false;
  }
  if (witness_ != nullptr) {
    witness_->written(status.bearer, false, status.type == RlcStatus::Type::Barrier,
                      message_id(status));
  }
  return wrote_ = true;
}

void SimSlot::write_barriers(Bearer& bearer) {
  const BearerId at{.ue = bearer.ue, .lcid = drb_lcid(bearer.drb), .epoch = bearer.epoch};
  if (bearer.status_barrier_due &&
      push(RlcStatus{.type = RlcStatus::Type::Barrier, .bearer = at, .value = 0})) {
    bearer.status_barrier_due = false;
  }
  if (bearer.ul_barrier_due) {
    const RlcRxSdu barrier{.bearer = at, .sdu = {}, .barrier = true};
    if (rings_.ul_sdu.try_push(barrier)) {
      bearer.ul_barrier_due = false;
      wrote_ = true;
      if (witness_ != nullptr) {
        witness_->written(at, true, true, message_id(barrier));
      }
    } else {
      ++retried_;
    }
  }
}

SimSlot::Bearer* SimSlot::find(const BearerId& id) {
  const auto ue = ues_.find(id.ue.index);
  if (ue == ues_.end() || !(ue->second.key == id.ue)) {
    return nullptr;
  }
  const auto bearer = ue->second.bearers.find(static_cast<DrbId>(id.lcid - drb_lcid(0)));
  return bearer != ue->second.bearers.end() ? bearer->second.get() : nullptr;
}

void SimSlot::step(uint64_t now_us, bool data) {
  take_commands();
  for (auto& [index, ue] : ues_) {
    for (auto& [id, bearer] : ue.bearers) {
      write_barriers(*bearer);
      report(*bearer);
    }
    // Msg3 with the new C-RNTI
    if (ue.refresh && below(10) == 0) {
      const uint16_t epoch = *std::exchange(ue.refresh, std::nullopt);
      change_over(ue, epoch, true);
      GSTACK_ASSERT(sim_.slot_evt.try_push({.ue = ue.key, .epoch = epoch}));
    }
  }
  take_dl_sdus();
  for (auto& [index, ue] : ues_) {
    for (auto& [id, bearer] : ue.bearers) {
      send_dl(*bearer);
      run_ue(*bearer, now_us, data);
    }
  }
  for (RlcSdu sdu{}; ue_out_->try_pop(sdu);) {
    BufferPtr pdu = BufferPtr::adopt(sdu.sdu);
    Bearer* const bearer = find(sdu.bearer);
    if (bearer != nullptr && bearer->epoch == sdu.bearer.epoch) {
      if ((pdu.bytes()[0] & 0x80) != 0 && sdu.pdcp_sn == bearer->next_ul_sn) {  // the first time
        bearer->next_ul_sn = (sdu.pdcp_sn + 1) % (bearer->rlc_am ? 1U << 18 : 1U << 12);
        --bearer->ul_queued;
      }
      bearer->ul.push_back({.sdu = std::move(pdu), .sn = sdu.pdcp_sn, .received = false});
    }
  }
  for (auto& [index, ue] : ues_) {
    for (auto& [id, bearer] : ue.bearers) {
      send_ul(*bearer);
    }
  }
  if (std::exchange(wrote_, false)) {
    ran_up_.notify();
  }
}

void SimSlot::take_dl_sdus() {
  for (RlcSdu sdu{}; rings_.dl_sdu.try_pop(sdu);) {
    BufferPtr pdu = BufferPtr::adopt(sdu.sdu);
    Bearer* bearer = find(sdu.bearer);
    if (bearer == nullptr || bearer->epoch != sdu.bearer.epoch) {
      take_commands();
      bearer = find(sdu.bearer);
    }
    if (bearer == nullptr) {
      continue;
    }
    GSTACK_ASSERT(!newer_epoch(sdu.bearer.epoch, bearer->epoch) &&
                  "ran-up is in an epoch that ran-slot has not begun");
    if (bearer->epoch == sdu.bearer.epoch) {
      GSTACK_ASSERT(!bearer->status_barrier_due && "ran-up has not seen the barrier yet");
      bearer->dl.push_back({.sdu = std::move(pdu), .sn = sdu.pdcp_sn, .received = false});
    }
  }
}

void SimSlot::send_dl(Bearer& bearer) {
  if (!bearer.dl_open) {
    return;
  }
  const size_t count = std::min(options_.dl_sdus, bearer.dl.size());
  for (size_t i = 0; i < count; ++i) {
    Bearer::Item& item = bearer.dl[i];
    if (item.received || below(3) == 0) {
      continue;
    }
    item.received = true;
    const std::span<const uint8_t> pdu = item.sdu.bytes();
    BufferPtr copy = (pdu.size() > 2200 ? ue_large_ : ue_packets_).buffer(pdu, 64);
    bearer.pdcp.rx->on_sdu(
        {.bearer = {.ue = bearer.ue, .lcid = drb_lcid(bearer.drb), .epoch = bearer.epoch},
         .sdu = copy.release(),
         .barrier = false});
  }
  while (!bearer.dl.empty() && bearer.dl.front().received) {
    bearer.delivered = bearer.dl.front().sn;
    bearer.dl.pop_front();
  }
}

void SimSlot::report(Bearer& bearer) {
  if (bearer.status_barrier_due) {
    return;
  }
  const BearerId at{.ue = bearer.ue, .lcid = drb_lcid(bearer.drb), .epoch = bearer.epoch};
  if (bearer.delivered &&
      push(RlcStatus{
          .type = RlcStatus::Type::Delivered, .bearer = at, .value = *bearer.delivered})) {
    bearer.delivered.reset();
  }
  uint32_t fill = 0;
  for (const Bearer::Item& item : bearer.dl) {
    fill += static_cast<uint32_t>(item.sdu.bytes().size());
  }
  if (fill != bearer.reported_fill &&
      push(RlcStatus{.type = RlcStatus::Type::TxFill, .bearer = at, .value = fill})) {
    bearer.reported_fill = fill;
  }
}

void SimSlot::run_ue(Bearer& bearer, uint64_t now_us, bool data) {
  if (!bearer.ue_ready) {
    return;
  }
  if (data && bearer.ul.size() + bearer.ul_queued < 200) {
    for (uint32_t i = below(static_cast<uint32_t>(options_.ul_new) + 1); i > 0; --i) {
      // TS 37.324 V17.0.0 figure 6.2.2.3-1
      const Bytes sdu = Bytes{static_cast<uint8_t>(0x80 | bearer.record->qfi)} +
                        numbered(bearer.record->ul_flow, bearer.record->ul_sent++);
      BufferPtr buffer = (sdu.size() > 2160 ? ue_large_ : ue_packets_).buffer(sdu, 64);
      bearer.pdcp.tx->on_sdu(std::move(buffer), static_cast<uint32_t>(now_us));
      ++bearer.ul_queued;
    }
  }
  bearer.pdcp.rx->tick(now_us);
  while (bearer.pdcp.tx->pump(16'384) != 0 && ue_out_->free_slots() > 4096) {
  }
}

bool SimSlot::push_ul(const Bearer& bearer, std::span<const uint8_t> pdu) {
  // A transport block holds the SDUs of several bearers and UEs here, side by side.
  if (!block_ || block_used_ + pdu.size() > 16'384 || below(32) == 0) {
    block_ = (*tb_).try_acquire();
    block_used_ = 0;
    if (!block_) {
      ++retried_;
      return false;
    }
  }
  const auto size = static_cast<uint32_t>(pdu.size());
  const BufferView view(block_, block_used_, size);
  std::copy(pdu.begin(), pdu.end(), view.bytes().begin());
  RlcRxSdu message{.bearer = {.ue = bearer.ue, .lcid = drb_lcid(bearer.drb), .epoch = bearer.epoch},
                   .sdu = view.share(),
                   .barrier = false};
  block_used_ += size;
  if (!rings_.ul_sdu.try_push(message)) {
    BufferPtr::adopt(message.sdu);
    ++retried_;
    return false;
  }
  if (witness_ != nullptr) {
    witness_->written(message.bearer, true, false, message_id(message));
  }
  return wrote_ = true;
}

void SimSlot::send_ul(Bearer& bearer) {
  uint32_t fill = 0;
  if (!bearer.ul_barrier_due) {
    const size_t count = std::min(options_.ul_sdus, bearer.ul.size());
    for (size_t i = 0; i < count; ++i) {
      Bearer::Item& item = bearer.ul[i];
      if (!item.received && below(3) != 0) {
        // Not acknowledged if the ring is full (3.3). UM loses it, but fewer in a row than the
        // window of PDCP, which no slot of a radio could do either.
        const bool pushed = push_ul(bearer, item.sdu.bytes());
        bearer.ul_lost = pushed ? 0 : bearer.ul_lost + 1;
        item.received = pushed || (!bearer.rlc_am && bearer.ul_lost < 200);
      }
    }
  }
  std::optional<uint32_t> delivered;
  while (!bearer.ul.empty() && bearer.ul.front().received) {
    delivered = bearer.ul.front().sn;
    bearer.ul.pop_front();
  }
  for (const Bearer::Item& item : bearer.ul) {
    fill += static_cast<uint32_t>(item.sdu.bytes().size());
  }
  const BearerId at{.ue = bearer.ue, .lcid = drb_lcid(bearer.drb), .epoch = bearer.epoch};
  if (delivered) {
    bearer.pdcp.tx->on_status(
        {.type = RlcStatus::Type::Delivered, .bearer = at, .value = *delivered});
  }
  bearer.pdcp.tx->on_status({.type = RlcStatus::Type::TxFill, .bearer = at, .value = fill});
}

bool SimSlot::idle() const {
  return std::all_of(ues_.begin(), ues_.end(), [](const auto& ue) {
    return !ue.second.refresh &&
           std::all_of(ue.second.bearers.begin(), ue.second.bearers.end(), [](const auto& bearer) {
             const Bearer& b = *bearer.second;
             return b.dl.empty() && b.ul.empty() && !b.delivered && !b.ul_barrier_due &&
                    !b.status_barrier_due;
           });
  });
}

// --- UPF
// ---------------------------------------------------------------------------------------------

void SimUpf::take_commands() {
  for (FlowCommand command{}; sim_.flow_cmd.try_pop(command);) {
    const uint32_t id = dl_flow(command.ue, command.qfi);
    const auto [it, first] = flows_.try_emplace(id, Flow{.ue = command.ue,
                                                         .session = command.session,
                                                         .qfi = command.qfi,
                                                         .on = true,
                                                         .next = 0});
    it->second.on = command.on;
    it->second.session = command.session;  // the QFI may come back in another one
  }
}

void SimUpf::receive(std::span<const uint8_t> sdu) {
  const auto [flow, number] = read_number(sdu);
  GSTACK_ASSERT((flow & kUlFlow) != 0 && "not a packet of a UE");
  ul[flow].push_back(number);
}

}  // namespace gstack::ran::test
