// RRCReconfiguration, and the commands to ran-slot and ran-up that go with it (6.8.3, 9.5).

#include <algorithm>
#include <map>
#include <utility>

#include "common/log/log.h"
#include "ran/rrc/codec/downlink.h"
#include "ran/rrc/ue/common.h"
#include "ran/rrc/ue/keys.h"
#include "ran/rrc/ue/l2_config.h"
#include "ran/rrc/ue/rrc.h"
#include "ran/rrc/ue/voice_drx.h"

namespace gstack::ran::rrc {
namespace {

using Occasion = Reconfiguration::Occasion;

constexpr NgapCause kNoResources = radio_cause(RadioNetworkCause::RadioResourcesNotAvailable);

std::vector<DrbConfig> configs_of(const std::vector<Drb>& drbs) {
  std::vector<DrbConfig> configs;
  configs.reserve(drbs.size());
  for (const Drb& drb : drbs) configs.push_back(drb.config);
  return configs;
}

bool same_flows(const SdapConfig& a, const SdapConfig& b) {
  return a.default_drb == b.default_drb && a.ul_header == b.ul_header &&
         a.dl_header == b.dl_header && a.qfi_mask == b.qfi_mask;
}

// Those of `removed` whose place one of `added` takes (6.8.6)
std::vector<Drb> replaced_by(const std::vector<Drb>& removed, const std::vector<Drb>& added) {
  std::vector<Drb> replaced;
  for (const Drb& drb : removed) {
    if (std::any_of(added.begin(), added.end(), [&](const Drb& other) {
          return other.config.session == drb.config.session &&
                 same_flows(other.config.sdap, drb.config.sdap);
        })) {
      replaced.push_back(drb);
    }
  }
  return replaced;
}

UlPerTarget per_target(const Drb& drb) {
  const FlowQos& qos = drb.qos;
  return {.scalar = qos.per_scalar,
          .exponent = qos.per_exponent,
          .averaging_ms = qos.gbr && qos.notification_control ? qos.averaging_ms : uint16_t{0}};
}

bool same_tunnel(const GtpTunnel& a, const GtpTunnel& b) {
  return a.teid == b.teid && a.peer.len == b.peer.len && a.peer.bytes == b.peer.bytes;
}

// What ModifyDrb may change
bool same_at_up(const Drb& a, const Drb& b) {
  const UlPerTarget per_a = per_target(a), per_b = per_target(b);
  return same_flows(a.config.sdap, b.config.sdap) &&
         a.config.pdcp.discard_ms == b.config.pdcp.discard_ms &&
         a.config.pdcp.t_reordering_ms == b.config.pdcp.t_reordering_ms &&
         per_a.scalar == per_b.scalar && per_a.exponent == per_b.exponent &&
         per_a.averaging_ms == per_b.averaging_ms;
}

// Of all DRBs with integrity protection together (6.7)
uint32_t integrity_kbps_dl(const Bearers& bearers) {
  uint32_t least = 0;
  for (const Session& session : bearers.sessions) {
    if (!session.integrity || session.max_integrity_kbps_dl == 0) continue;
    least =
        least == 0 ? session.max_integrity_kbps_dl : std::min(least, session.max_integrity_kbps_dl);
  }
  return least;
}

void fill(UpCommand::DrbConfig& command, const Drb& drb) {  // without the keys
  command.epoch = drb.epoch;
  command.pdcp = drb.config.pdcp;
  command.sdap = drb.config.sdap;
  command.ul_per = per_target(drb);
}

// The AMF has no way to hear that these did not work.
bool must_succeed(const Task& task) {
  return !std::holds_alternative<ContextSetup>(task) &&
         !std::holds_alternative<SessionSetupRequest>(task) &&
         !std::holds_alternative<SessionChange>(task);
}

}  // namespace

// --- The message ------------------------------------------------------------------------------

UeL2Config Rrc::config_for(const Ue& ue, const Bearers& next,
                           std::optional<uint16_t> srb2_epoch) const {
  // 6.3, step 20: the tables change with the first DRB.
  return make_config(ue.l2, next.drbs.empty() ? std::nullopt : ue.capabilities, next, srb2_epoch,
                     ue.ue_ambr);
}

// From what the UE has, or may have, to `next`
Result<Bytes> Rrc::encode(const Ue& ue, Occasion occasion, const Bearers& next,
                          const UeL2Config& next_l2, const std::vector<Bytes>& nas,
                          const std::optional<KeyRefresh>& refresh) const {
  UeL2Config held_l2 = ue.l2;
  std::vector<DrbConfig> held = configs_of(ue.bearers.drbs);
  for (const Drb& drb : ue.leftovers) {
    held_l2.channels.push_back(channel_of(drb));
    held.push_back(drb.config);
  }
  const std::vector<DrbConfig> wanted = configs_of(next.drbs);
  return encode_reconfiguration(cell_, {.occasion = occasion,
                                        .transaction = ue.transaction,
                                        .current = {.l2 = &held_l2, .drbs = held},
                                        .next = {.l2 = &next_l2, .drbs = wanted},
                                        .security = ue.algorithms,
                                        .refresh = refresh,
                                        .nas = nas});
}

Rrc::Outcome Rrc::reconfigure(Ue& ue, Procedure procedure, Plan plan) {
  const Occasion occasion = ue.restore_due ? Occasion::AfterReestablishment
                            : ue.ul_lost   ? Occasion::UlResourcesLost
                                           : Occasion::Regular;
  Bearers& next = plan.bearers;
  const uint16_t epoch = static_cast<uint16_t>(ue.epoch + 1);
  for (Drb& drb : next.drbs) {
    if (ue.bearers.find_drb(drb.config.id) == nullptr) drb.epoch = epoch;
  }
  const std::vector<Drb> added = without(next.drbs, ue.bearers);
  const bool new_srb2 = !ue.srb2 && !next.drbs.empty();
  const std::optional<uint16_t> srb2_epoch = new_srb2  ? std::optional(epoch)
                                             : ue.srb2 ? std::optional(ue.srbs[1].epoch)
                                                       : std::nullopt;
  UeL2Config l2 = config_for(ue, next, srb2_epoch);
  l2.sched.drx = wants_drx(ue, next) ? voice_drx(l2) : DrxConfig{};

  next_transaction(ue);
  // Only what ran-slot and ran-up do with the flows (6.8.3), or no session of a UE that has none.
  const bool is_silent = [&] {
    if (ue.srb2 && next.drbs.empty()) return true;
    if (occasion != Occasion::Regular || !ue.leftovers.empty()) return false;
    const Result<Bytes> message = encode(ue, occasion, next, l2, {}, std::nullopt);
    const Result<Bytes> nothing = encode(ue, occasion, ue.bearers, ue.l2, {}, std::nullopt);
    return message && nothing && message.value() == nothing.value();
  }();
  if (is_silent) {
    std::vector<Task> transfers;
    for (Bytes& nas : plan.nas) transfers.emplace_back(NasTransfer{std::move(nas)});
    ue.procedure = std::move(procedure);
    apply_directly(ue, next);
    ue.tasks.insert(ue.tasks.begin(), std::make_move_iterator(transfers.begin()),
                    std::make_move_iterator(transfers.end()));
    return Outcome::Done;
  }
  plan.nas.insert(plan.nas.begin(), ue.undelivered.begin(), ue.undelivered.end());
  const Result<Bytes> message = encode(ue, occasion, next, l2, plan.nas, std::nullopt);
  if (!message || message.value().size() > kMaxSrbMessage) {
    GSTACK_LOG(rrc, error, "ue={} RRCReconfiguration: {}", index_of(ue.key),
               message ? std::string_view("too long") : std::string_view(message.error().message));
    ue.procedure = std::move(procedure);
    if (must_succeed(ue.procedure->task) || ue.release_in_doubt) {
      give_up(ue, kNoResources);
    } else {
      report(ue, *ue.procedure, kNoResources);
      ue.procedure.reset();
      ue.total.stop();
    }
    return Outcome::Done;
  }

  // 9.5: ran-slot knows the new bearers before ran-up, and both before the UE.
  if (!added.empty() || new_srb2) ue.epoch = epoch;
  const std::vector<Drb> replaced = replaced_by(without(ue.bearers.drbs, next), added);
  UeL2Config slot_config = l2;
  for (const Drb& drb : replaced) slot_config.channels.push_back(channel_of(drb));  // still in use
  push_config(ue, slot_config);
  modify_at_up(ue, ue.bearers, next, true);
  add_at_up(ue, next);
  for (const Drb& drb : added) {
    ue.dl_closed |= lcid_bit(drb_lcid(drb.config.id));
    ue.used_drb_ids |= bit_of(drb.config.id);
  }
  if (new_srb2) {
    ue.srbs[1] = {ports_.srb_pdcp.create({.ue = ue.key, .lcid = 2, .epoch = epoch}, *this), epoch};
    set_srb_security(ue, 2, true);
    ue.dl_closed |= kSrb2;
  }
  ue.ul_lost = ue.limits_due = false;
  ue.idle_limit.stop();
  procedure.change =
      Change{.occasion = occasion, .bearers = std::move(next), .l2 = l2, .key = std::nullopt};
  ue.procedure = std::move(procedure);
  if (!send(ue, 1, message)) {
    give_up(ue, kNoResources);
    return Outcome::Done;
  }
  ue.state = UeState::ReconfigPending;
  start_guard(ue);
  return Outcome::Started;
}

// Without a message. A UE that has been re-established has no configuration until it answers its
// first RRCReconfiguration (6.5), and ran-slot must not take it for one that has.
void Rrc::configure_directly(Ue& ue, const Bearers& next) {
  if (ue.restore_due) return;
  const std::optional<uint16_t> srb2_epoch =
      ue.srb2 ? std::optional(ue.srbs[1].epoch) : std::nullopt;
  ue.l2 = config_for(ue, next, srb2_epoch);
  push_config(ue, ue.l2);
  activate_config(ue);
}

void Rrc::apply_directly(Ue& ue, const Bearers& next) {
  configure_directly(ue, next);
  modify_at_up(ue, ue.bearers, next, false);
  restart_gbr_watches(ue, next);
  ue.bearers = next;
  ue.limits_due = false;
  end_procedure(ue);
}

// --- The answer -------------------------------------------------------------------------------

void Rrc::handle(Ue& ue, const ReconfigurationComplete& message) {
  const bool waiting = ue.state == UeState::ReconfigPending && !ue.given_up && ue.procedure &&
                       ue.procedure->change && message.transaction == ue.transaction;
  // The answer to a key refresh comes with the new key.
  const auto too_early = [&](const KeyChange& key) { return ue.srbs[0].epoch != key.epoch; };
  if (!waiting || (ue.procedure->change->key && too_early(*ue.procedure->change->key))) {
    return unexpected(ue, "RRCReconfigurationComplete");
  }
  if (ue.procedure->change->key) check_barriers(ue);
  if (ue.procedure->change->key) {
    finish_refresh(ue);
  } else {
    finish_change(ue);
  }
}

void Rrc::finish_change(Ue& ue) {
  Change change = std::move(*std::exchange(ue.procedure->change, std::nullopt));
  const Bearers& next = change.bearers;
  const std::vector<Drb> added = without(next.drbs, ue.bearers);
  const std::vector<Drb> removed = without(ue.bearers.drbs, next);
  end_guard(ue);
  activate_config(ue);
  resume_bearers(ue, next);
  if (!replaced_by(removed, added).empty()) {
    // They were in the configuration up to now, so that the DL of the old DRB went on (6.8.6).
    push_config(ue, change.l2);
    activate_config(ue);
  }
  modify_at_up(ue, ue.bearers, next, false);
  restart_gbr_watches(ue, next);
  if (!removed.empty()) remove_bearers(ue, removed, true);
  remove_sessions(ue, ue.bearers, next);

  ue.srb2 = ue.srb2 || !next.drbs.empty();
  ue.bearers = std::move(change.bearers);
  ue.l2 = change.l2;
  ue.leftovers.clear();
  ue.undelivered.clear();
  ue.release_in_doubt = false;
  ue.restore_due = false;
  ue.state = settled_state(ue);
  end_procedure(ue);
  after_change(ue);
}

// --- ran-slot and ran-up ----------------------------------------------------------------------

void Rrc::resume_bearers(Ue& ue, const Bearers& next) {
  std::map<uint16_t, uint64_t> masks;  // by epoch, of which a command has one
  if ((ue.dl_closed & kSrb2) != 0) masks[ue.srbs[1].epoch] |= kSrb2;
  for (const Drb& drb : next.drbs) {
    const uint64_t bit = lcid_bit(drb_lcid(drb.config.id));
    if ((ue.dl_closed & bit) != 0) masks[drb.epoch] |= bit;
  }
  for (const auto& [epoch, mask] : masks) {
    L2Command command = l2_command(L2Command::Type::ResumeBearers, ue.key);
    command.bearers = {
        .lcid_mask = mask, .resume_mask = 0, .epoch = epoch, .rnti = 0, .on_arrival = false};
    write(command);
  }
  ue.dl_closed = 0;
}

void Rrc::add_at_up(Ue& ue, const Bearers& next) {
  for (const Session& session : next.sessions) {
    if (ue.bearers.find_session(session.id) != nullptr) continue;
    UpCommand command = up_command(UpCommand::Type::AddSession, ue.key, session.id);
    command.tunnel = {.ul = session.ul, .dl_teid = session.dl_teid};
    write(command);
    ue.at_up = true;
  }
  for (const Drb& drb : without(next.drbs, ue.bearers)) {
    UpCommand command =
        up_command(UpCommand::Type::AddDrb, ue.key, drb.config.session, drb.config.id);
    fill(command.drb_config, drb);
    // Copied once, to where write() clears it
    command.drb_config.sec =
        BearerSecurity::of_drb(ue.k_gnb, ue.algorithms, drb.config.cipher, drb.config.integrity)
            .config();
    write(command);
  }
}

void Rrc::modify_at_up(Ue& ue, const Bearers& from, const Bearers& to, bool keep_flows) {
  for (const Session& session : to.sessions) {
    const Session* const before = from.find_session(session.id);
    if (before == nullptr || same_tunnel(before->ul, session.ul)) continue;
    UpCommand command = up_command(UpCommand::Type::ModifySession, ue.key, session.id);
    command.tunnel = {.ul = session.ul, .dl_teid = session.dl_teid};
    write(command);
  }
  for (const Drb& drb : to.drbs) {
    const Drb* const before = from.find_drb(drb.config.id);
    if (before == nullptr || same_at_up(*before, drb)) continue;
    UpCommand command =
        up_command(UpCommand::Type::ModifyDrb, ue.key, drb.config.session, drb.config.id);
    fill(command.drb_config, drb);
    if (keep_flows) command.drb_config.sdap.qfi_mask |= before->config.sdap.qfi_mask;
    write(command);
  }
  const uint32_t limit = integrity_kbps_dl(to);
  if (limit != ue.integrity_kbps_dl && ue.at_up) {
    UpCommand command = up_command(UpCommand::Type::SetUeLimits, ue.key);
    command.integrity_max_kbps_dl = limit;
    write(command);
    ue.integrity_kbps_dl = limit;
  }
}

// One event of 9.5 for all of them
void Rrc::remove_bearers(Ue& ue, const std::vector<Drb>& drbs, bool at_slot) {
  const uint16_t epoch = ++ue.epoch;
  uint64_t mask = 0;
  for (const Drb& drb : drbs) {
    UpCommand command =
        up_command(UpCommand::Type::RemoveDrb, ue.key, drb.config.session, drb.config.id);
    command.epoch = epoch;
    write(command);
    mask |= lcid_bit(drb_lcid(drb.config.id));
    ue.reestablishing.erase(drb.config.id);
    ue.gbr.erase(drb.config.id);
    std::erase(ue.worn_drbs, drb.config.id);
  }
  if (!at_slot) return;
  L2Command command = l2_command(L2Command::Type::RemoveBearers, ue.key);
  command.bearers = {
      .lcid_mask = mask, .resume_mask = 0, .epoch = epoch, .rnti = 0, .on_arrival = false};
  write(command);
  ue.dl_closed &= ~mask;
}

void Rrc::remove_sessions(Ue& ue, const Bearers& from, const Bearers& to) {
  for (const Session& session : from.sessions) {
    if (to.find_session(session.id) != nullptr) continue;
    UpCommand command = up_command(UpCommand::Type::RemoveSession, ue.key, session.id);
    write(command);
  }
}

}  // namespace gstack::ran::rrc
