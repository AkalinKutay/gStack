// New AS keys: key refresh (6.8.6) and RRC re-establishment (6.5), both by the handshake of 9.5.

#include <algorithm>
#include <utility>

#include "common/log/log.h"
#include "ran/rrc/codec/downlink.h"
#include "ran/rrc/ue/common.h"
#include "ran/rrc/ue/keys.h"
#include "ran/rrc/ue/rrc.h"

namespace gstack::ran::rrc {
namespace {

constexpr NgapCause kNoResources = radio_cause(RadioNetworkCause::RadioResourcesNotAvailable);
constexpr NgapCause kRefused = radio_cause(RadioNetworkCause::FailureInRadioInterfaceProcedure);
// The path from the one K_gNB to the next is horizontal, so its NCC stays the one of the first.
constexpr uint8_t kNcc = 0;

uint64_t all_lcids(const Ue& ue) {
  uint64_t mask = kSrb1 | (ue.srb2 ? kSrb2 : 0);
  for (const Drb& drb : ue.bearers.drbs) mask |= lcid_bit(drb_lcid(drb.config.id));
  return mask;
}

// The UE has not carried out the last RRCReconfiguration (5.3.5.8.2).
bool is_refusal(const ReestablishmentRequest& request) {
  return request.cause == ReestablishmentRequest::Cause::ReconfigurationFailure;
}

const KeyChange* key_change_of(const Ue& ue) {
  return ue.procedure && ue.procedure->change && ue.procedure->change->key
             ? &*ue.procedure->change->key
             : nullptr;
}

}  // namespace

// --- Shared steps -----------------------------------------------------------------------------

// 9.5: ran-up keeps two keys of a DRB that wait for their barrier.
bool Rrc::may_reestablish_drbs(const Ue& ue) const {
  return std::none_of(ue.reestablishing.begin(), ue.reestablishing.end(),
                      [](const auto& drb) { return drb.second.full(); });
}

void Rrc::reestablish_drbs(Ue& ue, uint16_t epoch, const crypto::Key256& k_gnb) {
  for (const Drb& drb : ue.bearers.drbs) {
    UpCommand command =
        up_command(UpCommand::Type::ReestablishDrb, ue.key, drb.config.session, drb.config.id);
    command.reestablish.epoch = epoch;
    command.reestablish.sec =
        BearerSecurity::of_drb(k_gnb, ue.algorithms, drb.config.cipher, drb.config.integrity)
            .config();
    write(command);
    ue.reestablishing[drb.config.id].push_back(epoch);
  }
}

void Rrc::on_applied(Ue& ue, DrbId drb, uint16_t epoch) {
  const auto it = ue.reestablishing.find(drb);
  if (it == ue.reestablishing.end()) return;
  StaticVector<uint16_t, 2> rest;
  for (const uint16_t waiting : it->second) {
    if (newer_epoch(waiting, epoch)) rest.push_back(waiting);
  }
  it->second = rest;
  if (rest.empty()) ue.reestablishing.erase(it);
  try_reestablishment(ue);
  run(ue);
}

void Rrc::quiesce(Ue& ue, uint16_t epoch, Rnti c_rnti, bool on_arrival) {
  L2Command command = l2_command(L2Command::Type::QuiesceBearers, ue.key);
  command.bearers = {.lcid_mask = all_lcids(ue),
                     .resume_mask = on_arrival ? 0 : kSrb1,
                     .epoch = epoch,
                     .rnti = c_rnti,
                     .on_arrival = on_arrival};
  write(command);
}

// ran-slot gives them up at the next barrier that it writes; the one of a refresh that became void
// never comes (types.h).
void Rrc::retire_rnti(Ue& ue, Rnti rnti, uint16_t epoch) {
  if (is_refresh_rnti(rnti) &&
      std::find(ue.retired_rntis.begin(), ue.retired_rntis.end(), rnti) == ue.retired_rntis.end()) {
    ue.retired_rntis.push_back(rnti);
  }
  ue.retired_epoch = epoch;
}

// The new K_gNB is the active one: all identities but the present ones are free again (6.8.6).
void Rrc::take_new_key(Ue& ue, const crypto::Key256& k_gnb, uint16_t epoch) {
  ue.k_gnb = k_gnb;
  ue.used_drb_ids = 0;
  for (Drb& drb : ue.bearers.drbs) {
    drb.epoch = epoch;
    ue.used_drb_ids |= bit_of(drb.config.id);
  }
  for (const Drb& drb : ue.leftovers) ue.used_drb_ids |= bit_of(drb.config.id);
  for (Srb& srb : ue.srbs) {
    if (srb.pdcp) srb.epoch = epoch;
  }
  ue.refresh_due = false;
}

// --- Key refresh ------------------------------------------------------------------------------

Rrc::Outcome Rrc::refresh(Ue& ue, Task task) {
  // From the AMF: the K_gNB that the UE derives from its new K_AMF (TS 33.501 V17.16.0 6.9.4.4)
  const auto* const from_amf = std::get_if<ContextChange>(&task);
  if (ue.refresh_attempts == kRefreshAttempts) {
    ue.procedure = Procedure{.task = std::move(task), .results = {}, .released = {}, .change = {}};
    give_up(ue, kRefused);
    return Outcome::Done;
  }
  GSTACK_ASSERT(!refresh_rntis_.empty() && "32 UEs hold 64 of them at most (2.6)");
  KeyChange key{.k_gnb = next_k_gnb(from_amf != nullptr ? *from_amf->k_gnb : ue.k_gnb, cell_),
                .old_c_rnti = ue.c_rnti,
                .c_rnti = refresh_rntis_.front(),
                .epoch = static_cast<uint16_t>(ue.epoch + 1)};
  next_transaction(ue);
  const Result<Bytes> message =
      encode(ue, Reconfiguration::Occasion::KeyRefresh, ue.bearers, ue.l2, {},
             KeyRefresh{.c_rnti = key.c_rnti,
                        .t304_ms = kT304Ms,
                        .key_set_change = from_amf != nullptr,
                        .next_hop_chaining_count = kNcc});
  ue.procedure = Procedure{.task = std::move(task), .results = {}, .released = {}, .change = {}};
  if (!message) {
    GSTACK_LOG(rrc, error, "ue={} key refresh: {}", index_of(ue.key),
               std::string_view(message.error().message));
    give_up(ue, kNoResources);
    return Outcome::Done;
  }
  if (ue.refresh_attempts++ == 0) ue.refresh_total.start(kProcedureLimitMs);
  GSTACK_LOG(rrc, info, "ue={} key refresh, epoch={} attempt={}", index_of(ue.key), key.epoch,
             ue.refresh_attempts);
  refresh_rntis_.pop_front();
  ue.epoch = key.epoch;
  // 9.5, step 1: ran-up, ran-slot, then the message with the old key
  reestablish_drbs(ue, key.epoch, key.k_gnb);
  quiesce(ue, key.epoch, key.c_rnti, true);
  retire_rnti(ue, ue.c_rnti, key.epoch);
  const BearerSecurity security = BearerSecurity::of_srb(key.k_gnb, ue.algorithms, true);
  for (Srb& srb : ue.srbs) srb.pdcp->reestablish(key.epoch, security.config(), true);
  ue.procedure->change = Change{.occasion = Reconfiguration::Occasion::KeyRefresh,
                                .bearers = ue.bearers,
                                .l2 = ue.l2,
                                .key = std::move(key)};
  if (!send(ue, 1, message)) {
    give_up(ue, kNoResources);
    return Outcome::Done;
  }
  ue.state = UeState::ReconfigPending;
  // The UE may fail to reach the new C-RNTI and ask for a re-establishment (9.5).
  ue.refresh_limit.start(uint32_t{kT304Ms} + cell_.timers.t311_ms + kSpareMs);
  return Outcome::Started;
}

// ran-slot has changed over. PDCP has seen the barrier before.
void Rrc::on_barrier(Ue& ue, Lcid lcid, uint16_t epoch) {
  ue.srbs[lcid - 1U].barrier = epoch;
  const KeyChange* const key = key_change_of(ue);
  if (key != nullptr && key->epoch == epoch) {
    ue.srbs[lcid - 1U].epoch = epoch;
    if (lcid == 1) ue.c_rnti = key->c_rnti;
  }
  if (lcid != 1) return;
  if (epoch == ue.retired_epoch) {
    refresh_rntis_.insert(refresh_rntis_.end(), ue.retired_rntis.begin(), ue.retired_rntis.end());
    ue.retired_rntis.clear();
  }
  if (key != nullptr && key->epoch == epoch && ue.state == UeState::Releasing) {
    // The RRCRelease has waited for this moment (release()).
    send_release(ue);
    ue.release_limit.start(kReleaseMs);
  }
}

// 9.5, step 7: at the first message of an epoch the barriers of all SRBs are there. If the one of
// SRB2 came later, what goes out on it until then would get lost.
void Rrc::check_barriers(const Ue& ue) const {
  GSTACK_ASSERT(ue.srbs[0].barrier == ue.srbs[0].epoch &&
                (!ue.srb2 || ue.srbs[1].barrier == ue.srbs[0].epoch) &&
                "a message of the new epoch before the barriers of all SRBs (9.5)");
}

void Rrc::finish_refresh(Ue& ue) {
  const KeyChange key = std::move(*ue.procedure->change->key);
  ue.procedure->change.reset();
  ue.refresh_limit.stop();
  end_refresh_attempts(ue);
  end_guard(ue);
  take_new_key(ue, key.k_gnb, key.epoch);
  ue.state = settled_state(ue);
  end_procedure(ue);
  after_change(ue);
}

void Rrc::end_refresh_attempts(Ue& ue) {
  ue.refresh_total.stop();
  ue.refresh_attempts = 0;
}

// The UE has not got through to the new C-RNTI and is back at its old configuration (5.3.5.8.3).
void Rrc::void_refresh(Ue& ue) {
  Procedure procedure = std::move(*std::exchange(ue.procedure, std::nullopt));
  retire_rnti(ue, procedure.change->key->c_rnti, ue.retired_epoch);
  ue.refresh_limit.stop();
  // The re-establishment changes the key as well, so a local refresh has nothing left to do. The
  // key of the AMF is still to come into use (6.8.6).
  if (std::holds_alternative<ContextChange>(procedure.task)) {
    ue.tasks.push_front(std::move(procedure.task));
  }
}

// --- Re-establishment -------------------------------------------------------------------------

// A UE without SRB2 and a DRB does not ask for it (5.3.7.1), so if it does it has carried out what
// is still waiting for its answer.
bool Rrc::can_reestablish(const Ue& ue, const ReestablishmentRequest& request) const {
  if (!ue.secured || ue.given_up || ue.state == UeState::Releasing) return false;
  // The UE has refused to repeat what it may have done the first time.
  if (ue.release_in_doubt && is_refusal(request)) return false;
  size_t drbs = ue.bearers.drbs.size() + ue.leftovers.size();
  if (ue.procedure && ue.procedure->change) {
    drbs += without(ue.procedure->change->bearers.drbs, ue.bearers).size();
  }
  const bool has_drb = !ue.bearers.drbs.empty() || (ue.procedure && ue.procedure->change &&
                                                    !ue.procedure->change->bearers.drbs.empty());
  return has_drb && drbs <= kMaxDrb;  // all of them in one message
}

void Rrc::on_reestablishment_request(Rnti tc_rnti, const ReestablishmentRequest& request) {
  Ue* found = nullptr;
  for_each_ue([&](Ue& ue) {
    if (!ue.secured) return;
    const auto is_valid = [&](Rnti c_rnti, const crypto::Key256& k_gnb) {
      return c_rnti == request.c_rnti && request.phys_cell_id == cell_.phy.phys_cell_id &&
             short_mac_i(k_gnb, ue.algorithms.nia, cell_, c_rnti) == request.short_mac_i;
    };
    const KeyChange* const key = key_change_of(ue);
    if (is_valid(key != nullptr ? key->old_c_rnti : ue.c_rnti, ue.k_gnb) ||
        (key != nullptr && is_valid(key->c_rnti, key->k_gnb)) ||
        (ue.source && is_valid(ue.source->c_rnti, ue.source->k_gnb))) {
      found = &ue;
    }
  });
  if (found == nullptr || !can_reestablish(*found, request)) {
    count("rrc_reestablishment_refused", found == nullptr ? "context" : "state");
    // The UE starts from the beginning, and its old context has no use any more. A request that
    // nothing proves leaves the context alone.
    if (found != nullptr)
      give_up(*found, radio_cause(RadioNetworkCause::RadioConnectionWithUeLost));
    return on_setup_request(tc_rnti,
                            {.has_s_tmsi_part = false, .identity = 0, .cause = std::nullopt}, true);
  }
  PendingReestablishment& pending = found->reestablishment.emplace();
  pending.tc_rnti = tc_rnti;
  pending.request = request;
  pending.limit.start(cell_.ra_contention_resolution_ms);
  try_reestablishment(*found);
}

void Rrc::try_reestablishment(Ue& ue) {
  if (!ue.reestablishment || !may_reestablish_drbs(ue) || !can_configure(ue, 1)) return;
  const PendingReestablishment pending = *std::exchange(ue.reestablishment, std::nullopt);
  GSTACK_LOG(rrc, info, "ue={} state={} re-establishment, cause={}", index_of(ue.key), ue.state,
             pending.request.cause);
  if (const KeyChange* const key = key_change_of(ue)) {
    if (pending.request.c_rnti == key->c_rnti) {
      finish_refresh(ue);  // only the answer got lost
    } else {
      void_refresh(ue);
    }
  } else if (ue.procedure && !ue.srb2) {
    finish_change(ue);  // see can_reestablish()
  } else if (ue.procedure) {
    roll_back(ue, is_refusal(pending.request));
  }

  if (!ue.source || pending.request.c_rnti != ue.source->c_rnti) {
    ue.source.emplace(ReestablishmentSource{
        .c_rnti = pending.request.c_rnti, .k_gnb = ue.k_gnb, .transaction = next_transaction(ue)});
  }

  // 9.5: ran-up, ran-slot, then the message, which does not wait for the barrier
  const uint16_t epoch = ++ue.epoch;
  const crypto::Key256 k_gnb = next_k_gnb(ue.source->k_gnb, cell_);
  reestablish_drbs(ue, epoch, k_gnb);
  quiesce(ue, epoch, pending.tc_rnti, false);
  retire_rnti(ue, ue.c_rnti, epoch);
  ue.c_rnti = pending.tc_rnti;
  take_new_key(ue, k_gnb, epoch);
  keep_undelivered(ue);
  ue.dl_closed = all_lcids(ue) & ~kSrb1;
  ue.lost = ue.ul_lost = ue.restore_due = false;
  ue.lost_limit.stop();
  {
    // The message is protected but not ciphered (5.3.7.5); all after it is both.
    const BearerSecurity first = BearerSecurity::of_srb(ue.k_gnb, ue.algorithms, false);
    const BearerSecurity security = BearerSecurity::of_srb(ue.k_gnb, ue.algorithms, true);
    ue.srbs[0].pdcp->reestablish(epoch, first.config(), false);
    ue.srbs[1].pdcp->reestablish(epoch, security.config(), false);
    // Octet for octet what a UE that asks again did not get: its key and COUNT are the same, too.
    ue.transaction = ue.source->transaction;
    if (!send(ue, 1, encode_reestablishment(ue.transaction, kNcc))) {
      return give_up(ue, kNoResources);
    }
    ue.srbs[0].pdcp->set_tx_security(security.config());
    ue.srbs[0].pdcp->set_rx_security(security.config());
  }
  ue.state = UeState::ReestablishWait;
  start_guard(ue);
}

// PDCP drops what the UE has not acknowledged (4.5). It goes into the first RRCReconfiguration, in
// front of all other NAS: the UE takes a message with an older NAS COUNT for a repeated one
// (TS 24.501 V17.18.1 4.4.3.2).
void Rrc::keep_undelivered(Ue& ue) {
  constexpr size_t kMostOctets = 4000;  // so that there is room for the configuration
  size_t octets = 0;
  for (const Bytes& nas : ue.undelivered) octets += nas.size();
  for (SentMessage& message : std::exchange(ue.sent, {})) {
    if (message.nas.empty()) continue;
    octets += message.nas.size();
    if (octets <= kMostOctets) {
      ue.undelivered.push_back(std::move(message.nas));
    } else {
      ports_.ngap.nas_not_delivered(ue.key, message.nas, kRefused);
    }
  }
}

// The UE has not answered an RRCReconfiguration, and nobody knows whether it has carried it out.
// refused: it has not (5.3.5.8.2). The DRBs that it may have got are given up; the request starts
// again with new ones in the first message after the re-establishment.
void Rrc::roll_back(Ue& ue, bool refused) {
  Procedure procedure = std::move(*std::exchange(ue.procedure, std::nullopt));
  const Change& change = *procedure.change;
  end_guard(ue);
  const std::vector<Drb> added = without(change.bearers.drbs, ue.bearers);
  if (!added.empty()) {
    push_config(ue, ue.l2);
    remove_bearers(ue, added, true);
    ue.leftovers.insert(ue.leftovers.end(), added.begin(), added.end());
  }
  remove_sessions(ue, change.bearers, ue.bearers);
  modify_at_up(ue, change.bearers, ue.bearers, false);
  if (!refused && !without(ue.bearers.drbs, change.bearers).empty()) ue.release_in_doubt = true;
  const bool can_fail = std::holds_alternative<SessionSetupRequest>(procedure.task) ||
                        std::holds_alternative<SessionChange>(procedure.task);
  if (refused && can_fail) {
    ue.total.stop();
    report(ue, procedure, kRefused);
  } else if (!std::holds_alternative<Restoration>(procedure.task) &&
             !std::holds_alternative<DrxChange>(procedure.task)) {
    ue.tasks.push_front(std::move(procedure.task));
  }
}

void Rrc::handle(Ue& ue, const ReestablishmentComplete& message) {
  if (ue.state != UeState::ReestablishWait || ue.given_up || ue.restore_due ||
      message.transaction != ue.transaction) {
    return unexpected(ue, "RRCReestablishmentComplete");
  }
  check_barriers(ue);
  ue.source.reset();
  ue.restore_due = true;
  start_guard(ue);  // for the first RRCReconfiguration, which may have to wait for ran-slot
}

}  // namespace gstack::ran::rrc
