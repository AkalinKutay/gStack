#include "tests/ran/fakes/fake_up.h"

#include <algorithm>
#include <bit>

namespace gstack::ran::fakes {
namespace {

using Command = UpCommand::Type;

constexpr DrbId kMaxDrbId = 29;  // LCID 32 (6.8.6)

bool same_flows(const SdapConfig& a, const SdapConfig& b) {
  return a.default_drb == b.default_drb && a.ul_header == b.ul_header &&
         a.dl_header == b.dl_header && a.qfi_mask == b.qfi_mask;
}

std::array<uint8_t, 32> keys_of(const SecurityConfig& config) {
  std::array<uint8_t, 32> keys{};
  std::copy(config.k_enc.begin(), config.k_enc.end(), keys.begin());
  std::copy(config.k_int.begin(), config.k_int.end(), keys.begin() + config.k_enc.size());
  return keys;
}

// Two DRBs of the session have the same flows: one of them replaces the other.
bool is_replacing(const FakeUp::Ue& ue, PduSessionId session) {
  for (const auto& [id, drb] : ue.drbs) {
    for (const auto& [other_id, other] : ue.drbs) {
      if (id < other_id && drb.session == session && other.session == session &&
          same_flows(drb.sdap, other.sdap)) {
        return true;
      }
    }
  }
  return false;
}

}  // namespace

bool FakeUp::knows(UeKey key) const noexcept {
  const auto it = ues_.find(key.index);
  return it != ues_.end() && it->second.key == key;
}

const FakeUp::Ue& FakeUp::ue(UeKey key) const {
  GSTACK_ASSERT(knows(key) && "ran-up does not know this UE");
  return ues_.at(key.index);
}

FakeUp::Ue& FakeUp::known(UeKey key) {
  GSTACK_ASSERT(knows(key) && "ran-up does not know this UE");
  return ues_.at(key.index);
}

void FakeUp::run() {
  ran_.record("Up.run");
  UpCommand command{};
  while (rings_.up_cmd.try_pop(command)) {
    GSTACK_ASSERT((!last_seq_ || command.seq > *last_seq_) && "seq does not increase");
    last_seq_ = command.seq;
    apply(command);
    commands.push_back(command);
  }
  RlcStatus status{};
  while (rings_.rlc_status.try_pop(status)) {
    if (status.type == RlcStatus::Type::Barrier) {
      barrier(status.bearer, &Drb::tx_epoch, &Drb::tx_security);
    }
  }
  RlcRxSdu sdu{};
  while (rings_.ul_sdu.try_pop(sdu)) {
    BufferPtr::adopt(sdu.sdu);
    if (sdu.barrier) {
      barrier(sdu.bearer, &Drb::rx_epoch, &Drb::rx_security);
    }
  }
}

void FakeUp::apply(const UpCommand& command) {
  GSTACK_ASSERT(command.ue != kNoUe && static_cast<size_t>(command.ue.index) < kMaxUe && "UE key");
  switch (command.type) {
    case Command::AddSession:
    case Command::ModifySession:
      add_tunnel(command);
      break;
    case Command::RemoveSession: {
      Ue& ue = known(command.ue);
      GSTACK_ASSERT(
          std::none_of(ue.drbs.begin(), ue.drbs.end(),
                       [&](const auto& drb) { return drb.second.session == command.session; }) &&
          "RemoveSession before RemoveDrb");
      GSTACK_ASSERT(ue.sessions.erase(command.session) == 1 && "unknown PDU session");
      break;
    }
    case Command::AddDrb:
      add_drb(known(command.ue), command);
      break;
    case Command::ModifyDrb: {
      Ue& ue = known(command.ue);
      GSTACK_ASSERT(ue.drbs.contains(command.drb) && "unknown DRB");
      Drb& drb = ue.drbs.at(command.drb);
      GSTACK_ASSERT(drb.session == command.session && "the DRB belongs to another PDU session");
      check_flows(ue, command);
      const PdcpConfig& pdcp = command.drb_config.pdcp;
      GSTACK_ASSERT(pdcp.sn_bits == drb.pdcp.sn_bits && pdcp.rlc_am == drb.pdcp.rlc_am &&
                    pdcp.rohc_max_cid == drb.pdcp.rohc_max_cid &&
                    pdcp.sdap_ul_header == drb.pdcp.sdap_ul_header &&
                    pdcp.sdap_dl_header == drb.pdcp.sdap_dl_header &&
                    "sn_bits, rlc_am, ROHC and the SDAP headers cannot change");
      drb.pdcp = pdcp;
      drb.sdap = command.drb_config.sdap;
      break;
    }
    case Command::RemoveDrb: {
      Ue& ue = known(command.ue);
      take_epoch(ue, command.type, command.epoch);
      ran_.order.add(ue.key, command.epoch, command.seq, true);
      GSTACK_ASSERT(ue.drbs.erase(command.drb) == 1 && "unknown DRB");
      break;
    }
    case Command::ReestablishDrb: {
      Ue& ue = known(command.ue);
      GSTACK_ASSERT(ue.drbs.contains(command.drb) && "unknown DRB");
      std::deque<UpCommand::Reestablish>& waiting = ue.drbs.at(command.drb).waiting;
      take_epoch(ue, command.type, command.reestablish.epoch);
      GSTACK_ASSERT((waiting.empty() || waiting.back().epoch != command.reestablish.epoch) &&
                    "re-established twice for one epoch");
      GSTACK_ASSERT(waiting.size() < 2 && "a third ReestablishDrb before Applied (9.5)");
      waiting.push_back(command.reestablish);
      ue.used[command.drb] = keys_of(command.reestablish.sec);
      ran_.order.add(ue.key, command.reestablish.epoch, command.seq, true);
      break;
    }
    case Command::SetUeLimits:
      known(command.ue).integrity_max_kbps_dl = command.integrity_max_kbps_dl;
      break;
    case Command::RemoveUe:
      // Also for a UE that never had a PDU session.
      GSTACK_ASSERT((!ues_.contains(command.ue.index) || knows(command.ue)) &&
                    "RemoveUe with an old generation");
      ues_.erase(command.ue.index);
      break;
  }
}

void FakeUp::add_tunnel(const UpCommand& command) {
  const auto [it, first] = ues_.try_emplace(command.ue.index);
  Ue& ue = it->second;
  if (first) {
    ue.key = command.ue;
  }
  GSTACK_ASSERT(ue.key == command.ue && "the last UE with this index was not removed");
  GSTACK_ASSERT(ue.sessions.contains(command.session) == (command.type == Command::ModifySession) &&
                "AddSession for a known PDU session or ModifySession for an unknown one");
  GSTACK_ASSERT((command.tunnel.ul.peer.len == 4 || command.tunnel.ul.peer.len == 16) &&
                "no address of the UPF");
  for (const auto& [index, other] : ues_) {
    for (const auto& [session, tunnel] : other.sessions) {
      GSTACK_ASSERT((tunnel.dl_teid != command.tunnel.dl_teid ||
                     (index == command.ue.index && session == command.session)) &&
                    "the DL TEID belongs to another session");
    }
  }
  ue.sessions[command.session] = command.tunnel;
}

// Every event has an epoch of its own, which it may give to several DRBs.
void FakeUp::take_epoch(Ue& ue, UpCommand::Type type, uint16_t epoch) {
  if (ue.last_event && ue.last_event->first == type && ue.last_event->second == epoch) {
    return;
  }
  GSTACK_ASSERT((!ue.last_event || newer_epoch(epoch, ue.last_event->second)) &&
                "a new epoch is needed");
  ue.last_event = {type, epoch};
}

// A session has one default DRB, and a flow is on one DRB (5). Only a DRB that replaces another one
// has all of its flows as well, from AddDrb to the RemoveDrb of the old one (6.8.6).
void FakeUp::check_flows(const Ue& ue, const UpCommand& command) {
  const SdapConfig& sdap = command.drb_config.sdap;
  const PdcpConfig& pdcp = command.drb_config.pdcp;
  GSTACK_ASSERT(pdcp.sdap_ul_header == sdap.ul_header && pdcp.sdap_dl_header == sdap.dl_header &&
                "PDCP and SDAP do not agree on the SDAP headers");
  GSTACK_ASSERT(sdap.qfi_mask != 0 && "a DRB without a flow");
  GSTACK_ASSERT((sdap.ul_header || (!sdap.default_drb && std::has_single_bit(sdap.qfi_mask))) &&
                "without the UL header a DRB has one flow and is not the default one");
  bool replaces = false;
  for (const auto& [id, drb] : ue.drbs) {
    if (id == command.drb || drb.session != command.session) {
      continue;
    }
    if (command.type == Command::AddDrb && same_flows(drb.sdap, sdap)) {
      GSTACK_ASSERT(!replaces && "a flow on three DRBs");
      replaces = true;
      continue;
    }
    GSTACK_ASSERT((drb.sdap.qfi_mask & sdap.qfi_mask) == 0 && "a flow on two DRBs");
    GSTACK_ASSERT(!(drb.sdap.default_drb && sdap.default_drb) && "a second default DRB");
  }
  GSTACK_ASSERT(!(replaces && is_replacing(ue, command.session)) &&
                "a second replacement in the session before RemoveDrb of the old DRB");
}

void FakeUp::add_drb(Ue& ue, const UpCommand& command) {
  const UpCommand::DrbConfig& config = command.drb_config;
  GSTACK_ASSERT(ue.sessions.contains(command.session) && "AddDrb for an unknown PDU session");
  GSTACK_ASSERT(command.drb >= 1 && command.drb <= kMaxDrbId && "DRB identity");
  const auto [last, is_new] = ue.used.try_emplace(command.drb);
  const auto keys = keys_of(config.sec);
  GSTACK_ASSERT((is_new || last->second != keys) &&
                "a DRB identity is used again under the same key (6.8.6)");
  last->second = keys;
  for (const auto& [id, drb] : ue.drbs) {
    GSTACK_ASSERT(keys_of(drb.waiting.empty() ? drb.tx_security : drb.waiting.back().sec) == keys &&
                  "the DRBs of a UE have the same keys (TS 33.501 A.8)");
  }
  GSTACK_ASSERT(ue.drbs.size() < kMaxDrb && "more than 16 DRBs");
  GSTACK_ASSERT((config.pdcp.sn_bits == 12 || config.pdcp.sn_bits == 18) && "sn_bits");
  // TS 33.501 V17.16.0 5.3.3
  GSTACK_ASSERT((!config.sec.integrity || config.sec.nia != NiaId::Nia0) &&
                "NIA0 is not for the user plane");
  check_flows(ue, command);
  take_epoch(ue, command.type, config.epoch);
  ran_.order.add(ue.key, config.epoch, command.seq, false);
  ran_.modes.add(ue.key, command.drb, config.epoch, config.pdcp.rlc_am);
  ue.drbs[command.drb] = {.session = command.session,
                          .tx_epoch = config.epoch,
                          .rx_epoch = config.epoch,
                          .waiting = {},
                          .pdcp = config.pdcp,
                          .sdap = config.sdap,
                          .tx_security = config.sec,
                          .rx_security = config.sec};
}

void FakeUp::barrier(const BearerId& bearer, uint16_t Drb::*epoch, SecurityConfig Drb::*security) {
  const auto drb_id = static_cast<DrbId>(bearer.lcid - drb_lcid(0));
  if (!knows(bearer.ue) || !ues_.at(bearer.ue.index).drbs.contains(drb_id)) {
    return;  // removed meanwhile
  }
  Drb& drb = ues_.at(bearer.ue.index).drbs.at(drb_id);
  const auto command =
      std::find_if(drb.waiting.begin(), drb.waiting.end(),
                   [&](const auto& waiting) { return waiting.epoch == bearer.epoch; });
  GSTACK_ASSERT(command != drb.waiting.end() && "barrier of an epoch without ReestablishDrb (9.5)");
  drb.*epoch = bearer.epoch;
  drb.*security = command->sec;
  // A command goes when both directions are past it, and takes the older ones with it.
  const uint16_t applied = newer_epoch(drb.tx_epoch, drb.rx_epoch) ? drb.rx_epoch : drb.tx_epoch;
  const size_t done = std::erase_if(
      drb.waiting, [&](const auto& waiting) { return !newer_epoch(waiting.epoch, applied); });
  if (done > 0) {
    UpEvent event{};
    event.type = UpEvent::Type::Applied;
    event.ue = bearer.ue;
    event.session = drb.session;
    event.drb = drb_id;
    event.epoch = applied;
    send_event(event);
  }
}

void FakeUp::send_event(UpEvent event) {
  GSTACK_ASSERT(
      (event.type == UpEvent::Type::N3PathFailure ? event.ue == kNoUe : knows(event.ue)) &&
      "test: ran-up does not know this UE");
  event.seq = next_seq_++;
  GSTACK_ASSERT(rings_.up_evt.try_push(event) && "up_evt is full");
}

void FakeUp::send_dl(UeKey key, DrbId drb, std::span<const uint8_t> pdcp_pdu) {
  const Drb& from = ue(key).drbs.at(drb);
  GSTACK_ASSERT(from.waiting.empty() && "test: ran-up does not send while it waits for a barrier");
  BufferPtr sdu = ran_.buffer(pdcp_pdu);
  const BearerId bearer{.ue = key, .lcid = drb_lcid(drb), .epoch = from.tx_epoch};
  GSTACK_ASSERT(rings_.dl_sdu.try_push(
                    {.bearer = bearer, .sdu = sdu.release(), .pdcp_sn = 0, .arrival_us = 0}) &&
                "dl_sdu is full");
}

}  // namespace gstack::ran::fakes
