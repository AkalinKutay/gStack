// What ran-cp wants (ran-protocols.md 10.3). A command that does not fit what ran-up has is an
// error of ran-cp.

#include <algorithm>
#include <cstring>
#include <iterator>

#include "ran/up/ran_up.h"

namespace gstack::ran {
namespace {

using up::Drb;

bool same_flows(const SdapConfig& a, const SdapConfig& b) noexcept {
  return a.default_drb == b.default_drb && a.ul_header == b.ul_header &&
         a.dl_header == b.dl_header && a.qfi_mask == b.qfi_mask;
}

}  // namespace

bool RanUp::apply_commands() noexcept {
  const int64_t share_end_ns = share_end_ns_;  // of the work that has found a new epoch
  start_share();
  while (share_left() && (command_waits_ || ports_.up_cmd.try_pop_wiped(command_))) {
    command_waits_ = !apply(command_);
    if (command_waits_) {
      break;
    }
    ::explicit_bzero(&command_, sizeof(command_));  // it may hold keys
  }
  share_end_ns_ = share_end_ns;
  return !command_waits_ && ports_.up_cmd.size() == 0;
}

bool RanUp::apply(const UpCommand& command) noexcept {
  using Type = UpCommand::Type;
  switch (command.type) {
    case Type::AddSession:
      return add_session(command);
    case Type::ModifySession:
      return modify_session(command);
    case Type::RemoveSession:
      remove_session(known_ue(command.ue), command.session);
      break;
    case Type::AddDrb:
      return add_drb(command);
    case Type::ModifyDrb: {
      Drb& drb = known_drb(command);
      drb.reconfigure(command.drb_config);
      map_flows(drb);
      break;
    }
    case Type::RemoveDrb:
      known_drb(command);
      remove_drb(known_ue(command.ue), command.drb);
      break;
    case Type::ReestablishDrb:
      known_drb(command).reestablish(command.reestablish);
      break;
    case Type::SetUeLimits:
      known_ue(command.ue).integrity_dl.set_rate(command.integrity_max_kbps_dl, now_us_);
      break;
    case Type::RemoveUe:
      if (Ue* const ue = find_ue(command.ue)) {  // it may never have had a PDU session
        return remove_ue(*ue);
      }
      break;
  }
  return true;
}

RanUp::Ue& RanUp::known_ue(UeKey key) noexcept {
  Ue* const ue = find_ue(key);
  GSTACK_ASSERT(ue != nullptr && "a command for a UE without a PDU session");
  return *ue;
}

Drb& RanUp::known_drb(const UpCommand& command) noexcept {
  const Ue& ue = known_ue(command.ue);
  GSTACK_ASSERT(command.drb <= kMaxDrbId && ue.places[command.drb] != kNoPlace && "unknown DRB");
  Drb& drb = drbs_[ue.places[command.drb]];
  GSTACK_ASSERT(drb.identity().session == command.session && "the DRB is of another PDU session");
  return drb;
}

RanUp::Session* RanUp::find_session(Ue& ue, PduSessionId id) noexcept {
  Session* const session = std::find_if(ue.sessions.begin(), ue.sessions.end(),
                                        [id](const Session& s) { return s.id == id; });
  return session != ue.sessions.end() ? session : nullptr;
}

// --- PDU sessions --------------------------------------------------------------------------------

bool RanUp::add_session(const UpCommand& command) noexcept {
  GSTACK_ASSERT(static_cast<size_t>(command.ue.index) < kMaxUe);
  Ue& ue = ues_[static_cast<size_t>(command.ue.index)];
  if (ue.key == kNoUe) {
    ue.key = command.ue;
    ue.last_data_us = now_us_;
  }
  GSTACK_ASSERT(ue.key == command.ue && "the last UE with this index was not removed");
  GSTACK_ASSERT(find_session(ue, command.session) == nullptr && "the PDU session is there already");
  const auto is_same = [&](const ClosedSession& old) noexcept {
    return old.ue.index == command.ue.index && old.session == command.session;
  };
  const auto* const old = std::find_if(closed_sessions_.begin(), closed_sessions_.end(), is_same);
  if (old != closed_sessions_.end() && !settle(*old)) {  // N3 has one tunnel for them
    return false;
  }
  Session session{.id = command.session, .refused = false};
  if (!open_tunnel(command, session)) {
    return false;
  }
  ue.sessions.push_back(session);
  return true;
}

bool RanUp::modify_session(const UpCommand& command) noexcept {
  Session* const session = find_session(known_ue(command.ue), command.session);
  GSTACK_ASSERT(session != nullptr && "unknown PDU session");
  ports_.n3.remove_tunnel(command.ue, command.session);
  return open_tunnel(command, *session);
}

// Without a tunnel the session is of no use. ran-cp releases it as after an Error Indication; it
// may be too busy with setting it up to hear of it now, so every_second() says it again.
bool RanUp::open_tunnel(const UpCommand& command, Session& session) noexcept {
  const auto add = [&]() noexcept {
    return ports_.n3.add_tunnel(command.ue, command.session, command.tunnel.ul,
                                command.tunnel.dl_teid);
  };
  bool added = add();
  while (!added && !closed_sessions_.empty()) {  // N3 may be full of tunnels that are to go
    if (!settle(closed_sessions_[0])) {
      return false;
    }
    added = add();
  }
  session.refused = !added;
  if (!added) {
    counters_.refused_tunnels.add();
    ports_.events.on_error_indication(command.ue, command.session);
  }
  return true;
}

void RanUp::remove_session(Ue& ue, PduSessionId id) noexcept {
  Session* const session = find_session(ue, id);
  GSTACK_ASSERT(session != nullptr && "unknown PDU session");
  for_each_drb(ue, [id](const Drb& drb) {
    GSTACK_ASSERT(drb.identity().session != id && "RemoveSession before RemoveDrb");
  });
  // Each of these has a closed DRB of its own, so there is room.
  if (const ClosedSession closed{.ue = ue.key, .session = id}; is_sending(closed)) {
    closed_sessions_.push_back(closed);
  } else {
    ports_.n3.remove_tunnel(ue.key, id);
  }
  ue.sessions.erase_unordered(static_cast<size_t>(std::distance(ue.sessions.begin(), session)));
}

// --- DRBs ----------------------------------------------------------------------------------------

bool RanUp::add_drb(const UpCommand& command) noexcept {
  Ue& ue = known_ue(command.ue);
  GSTACK_ASSERT(find_session(ue, command.session) != nullptr && "unknown PDU session");
  GSTACK_ASSERT(command.drb >= 1 && command.drb <= kMaxDrbId &&
                ue.places[command.drb] == kNoPlace && "DRB identity");
  if (free_.empty()) {
    finish_removals();
  }
  if (free_.empty()) {
    if (!settle(closed_.next(0))) {
      return false;
    }
    finish_removals();
  }
  const size_t place = free_.next(0);
  Drb& drb = drbs_[place];
  const bool opened =
      drb.open(drb_ports_, place, {.ue = ue.key, .session = command.session, .drb = command.drb},
               command.drb_config);
  GSTACK_ASSERT(opened && "PDCP has fewer entities than UEs can have DRBs");
  free_.remove(place);
  open_.add(place);
  uplink_.open(place, ue.key, command.session);
  for_each_drb(ue, [&drb](const Drb& other) {
    if (other.identity().session == drb.identity().session &&
        same_flows(other.sdap(), drb.sdap())) {
      drb.set_replaces(other.identity().drb);
    }
  });
  ue.places[command.drb] = static_cast<uint16_t>(place);
  map_flows(drb);
  return true;
}

// SDAP sends a DL flow to the DRB that was named last for it. A DRB that is to replace another one
// gets its flows when that one is removed; until then only its UL is open (10.3, AddDrb).
void RanUp::map_flows(const Drb& drb) noexcept {
  const Drb::Identity& id = drb.identity();
  ports_.sdap.set_drb(id.ue, id.session, id.drb, drb.sdap());
  if (drb.replaces() != 0) {
    const Drb& old = drbs_[known_ue(id.ue).places[drb.replaces()]];
    ports_.sdap.set_drb(id.ue, id.session, old.identity().drb, old.sdap());
  }
}

void RanUp::remove_drb(Ue& ue, DrbId id) noexcept {
  const size_t place = ue.places[id];
  Drb& drb = drbs_[place];
  const PduSessionId session = drb.identity().session;
  drb.close();
  ports_.sdap.remove_drb(ue.key, session, id);
  ue.last_data_us = std::max(ue.last_data_us, drb.last_data_us());
  ue.places[id] = kNoPlace;

  while (held_.waiting().contains(place)) {
    held_.pop(place);
  }
  for (up::DrbSet* const set : {&open_, &to_tick_, &to_pump_, &bursting_}) {
    set->remove(place);
  }
  closed_.add(place);

  for_each_drb(ue, [&](Drb& other) {
    if (other.replaces() == id) {
      other.set_replaces(0);
      map_flows(other);
    }
  });
}

bool RanUp::remove_ue(Ue& ue) noexcept {
  for (DrbId id = 1; id <= kMaxDrbId; ++id) {
    if (ue.places[id] != kNoPlace) {
      if (!share_left()) {  // PDCP may have 256 SDUs to deliver for each of them
        return false;
      }
      remove_drb(ue, id);
    }
  }
  while (!ue.sessions.empty()) {
    remove_session(ue, ue.sessions[0].id);
  }
  ue = Ue{};
  return true;
}

void RanUp::finish_removals() noexcept {
  for (up::DrbSet left = closed_; !left.empty();) {
    const size_t place = left.next(0);
    left.remove(place);
    if (!uplink_.waiting().contains(place)) {
      closed_.remove(place);
      free_.add(place);
    }
  }
  for (size_t i = closed_sessions_.size(); i-- > 0;) {
    const ClosedSession session = closed_sessions_[i];
    if (!is_sending(session)) {
      ports_.n3.remove_tunnel(session.ue, session.session);
      closed_sessions_.erase_unordered(i);
    }
  }
}

bool RanUp::is_sending(const ClosedSession& session) const noexcept {
  for (up::DrbSet left = closed_; !left.empty();) {
    const size_t place = left.next(0);
    left.remove(place);
    const Drb::Identity& id = drbs_[place].identity();
    if (id.ue == session.ue && id.session == session.session && uplink_.waiting().contains(place)) {
      return true;
    }
  }
  return false;
}

bool RanUp::settle(ClosedSession session) noexcept {
  for (up::DrbSet left = closed_; !left.empty();) {
    const size_t place = left.next(0);
    left.remove(place);
    const Drb::Identity& id = drbs_[place].identity();
    if (id.ue == session.ue && id.session == session.session && !settle(place)) {
      return false;
    }
  }
  finish_removals();
  return true;
}

bool RanUp::settle(size_t place) noexcept {
  while (uplink_.waiting().contains(place)) {
    if (!share_left()) {
      return false;
    }
    uplink_.send_batch_of(place);
  }
  return true;
}

}  // namespace gstack::ran
