// What the AMF, ran-up and the gNB itself want for a UE: one after the other (6.6).

#include <algorithm>
#include <utility>

#include "common/log/log.h"
#include "ran/rrc/ue/common.h"
#include "ran/rrc/ue/keys.h"
#include "ran/rrc/ue/rrc.h"

namespace gstack::ran::rrc {
namespace {

constexpr NgapCause kUnspecified = radio_cause(RadioNetworkCause::Unspecified);
constexpr NgapCause kNoProcedure = radio_cause(RadioNetworkCause::FailureInRadioInterfaceProcedure);

// Fewer unused identities than this call for a new key: a video call wants two (6.8.6).
constexpr int kLowDrbIds = 4;

// Goes into the first RRCReconfiguration after a re-establishment.
bool changes_bearers(const Task& task) {
  return std::holds_alternative<SessionSetupRequest>(task) ||
         std::holds_alternative<SessionChange>(task) ||
         std::holds_alternative<SessionReleaseCommand>(task) ||
         std::holds_alternative<FlowRelease>(task) || std::holds_alternative<SessionDrop>(task) ||
         std::holds_alternative<DrbReplacement>(task);
}

void fail(SessionResult& result, NgapCause cause) {
  result.ok = false;
  result.cause = cause;
  result.flows.clear();
  result.failed.clear();
}

template <class Session>
std::vector<SessionResult> failed_results(const std::vector<Session>& sessions, NgapCause cause) {
  std::vector<SessionResult> results;
  for (const Session& session : sessions) {
    SessionResult result{};
    result.id = session.id;
    result.cause = cause;
    results.push_back(std::move(result));
  }
  return results;
}

}  // namespace

// --- The queue --------------------------------------------------------------------------------

void Rrc::enqueue(Ue& ue, Task task) {
  if (ue.state == UeState::Releasing) return;  // the AMF gets a Release Complete
  if (ue.given_up) {
    Procedure procedure{.task = std::move(task), .results = {}, .released = {}, .change = {}};
    return report(ue, procedure, kNoProcedure);
  }
  if (ue.tasks.size() >= kMaxTasks) {
    if (const auto* const nas = std::get_if<NasTransfer>(&task)) {
      return ports_.ngap.nas_not_delivered(ue.key, nas->nas, kUnspecified);
    }
    ue.tasks.push_back(std::move(task));
    return give_up(ue, kUnspecified);
  }
  ue.tasks.push_back(std::move(task));
  run(ue);
}

bool Rrc::is_ready(const Ue& ue) const {
  if (in_pdcp_ || ue.procedure || ue.lost || ue.given_up || ue.reestablishment) return false;
  switch (ue.state) {
    case UeState::Connected:
    case UeState::Secured:
    case UeState::Active:
      break;
    case UeState::ReestablishWait:
      if (!ue.restore_due) return false;
      break;
    default:
      return false;
  }
  return can_configure(ue, 2);
}

std::optional<Task> Rrc::next_task(Ue& ue) {
  const auto take_front = [&] {
    Task task = std::move(ue.tasks.front());
    ue.tasks.pop_front();
    return task;
  };
  if (ue.restore_due) {
    return !ue.tasks.empty() && changes_bearers(ue.tasks.front()) ? take_front()
                                                                  : Task(Restoration{});
  }
  if (!ue.tasks.empty()) {
    const bool nas = std::holds_alternative<NasTransfer>(ue.tasks.front());
    if (nas && ue.sent.size() >= kNasWindow) return std::nullopt;
    return take_front();
  }
  // A UE that has lost its last session gets no RRCReconfiguration any more: it would have to give
  // up its last DRB.
  const bool hollow = ue.srb2 && ue.bearers.drbs.empty();
  if (ue.ul_lost && !hollow) return Restoration{};
  if (ue.limits_due) return LimitUpdate{};
  if (!ue.worn_drbs.empty() && ue.bearers.drbs.size() < kMaxDrb) {
    return DrbReplacement{ue.worn_drbs.front()};
  }
  if (ue.refresh_due && !ue.bearers.drbs.empty() && !ue.bearers.has_gbr()) {
    return KeyRefreshTask{};
  }
  end_refresh_attempts(ue);  // nobody wants a new key any more
  if (!hollow && wants_drx(ue, ue.bearers) != ue.l2.sched.drx.enabled) return DrxChange{};
  return std::nullopt;
}

void Rrc::run(Ue& ue) {
  while (is_ready(ue)) {
    std::optional<Task> task = next_task(ue);
    if (!task) return;
    const Outcome outcome = std::visit([&](auto& kind) { return start(ue, kind); }, *task);
    if (outcome == Outcome::Wait || outcome == Outcome::Refresh) {
      if (!std::holds_alternative<Restoration>(*task)) ue.tasks.push_front(std::move(*task));
      if (outcome == Outcome::Wait) return;
      // A reconfiguration with sync is not for a UE whose SRB2 and DRBs are suspended (5.3.5.2).
      Restoration restoration;
      KeyRefreshTask refresh_task;
      const bool restores = ue.restore_due;
      const Outcome first = restores ? start(ue, restoration) : start(ue, refresh_task);
      if (first != Outcome::Started) return;
      ue.refreshed = ue.refreshed || !restores;
    } else if (changes_bearers(*task)) {
      ue.refreshed = false;
    }
  }
}

// --- Results ----------------------------------------------------------------------------------

void Rrc::report(Ue& ue, Procedure& procedure, const std::optional<NgapCause>& failure) {
  INgap& ngap = ports_.ngap;
  const NgapCause cause = failure.value_or(kUnspecified);
  const auto sessions_of = [&](const auto& sessions) {
    if (!failure) return std::move(procedure.results);
    if (procedure.results.empty()) return failed_results(sessions, cause);
    for (SessionResult& result : procedure.results) {
      if (result.ok) fail(result, cause);
    }
    return std::move(procedure.results);
  };
  std::visit(
      Overloaded{[&](const NasTransfer& task) {
                   if (failure) ngap.nas_not_delivered(ue.key, task.nas, cause);
                 },
                 [&](const ContextSetup& task) {
                   ngap.context_setup_result({.ue = ue.key,
                                              .ok = !failure,
                                              .cause = cause,
                                              .sessions = sessions_of(task.request.sessions)});
                 },
                 [&](const ContextChange&) {
                   ngap.context_modification_result({.ue = ue.key, .ok = !failure, .cause = cause});
                 },
                 [&](const SessionSetupRequest& task) {
                   ngap.session_setup_result(
                       {.ue = ue.key, .sessions = sessions_of(task.sessions)});
                   // This one is for the UE whatever becomes of the sessions (TS 38.413
                   // V17.15.0 8.2.1.2).
                   if (!failure || task.nas.empty()) return;
                   if (ue.given_up) {
                     ngap.nas_not_delivered(ue.key, task.nas, cause);
                   } else {
                     ue.tasks.emplace_front(NasTransfer{task.nas});
                   }
                 },
                 [&](SessionChange& task) {
                   if (task.part == SessionChange::Part::First && !failure) {
                     task.part = SessionChange::Part::Second;
                     ue.tasks.push_front(std::move(task));
                   } else if (task.part == SessionChange::Part::Second && failure && !ue.given_up) {
                     report_second_part(ue, task, std::move(procedure.results), cause);
                   } else {
                     ngap.session_modify_result(
                         {.ue = ue.key, .sessions = sessions_of(task.request.sessions)});
                   }
                 },
                 [&](const SessionReleaseCommand&) {
                   // It cannot fail. If the UE is lost, its release answers for the sessions, too.
                   if (failure) return;
                   SessionReleaseResult result{.ue = ue.key, .sessions = {}};
                   for (const SessionResult& session : procedure.results) {
                     result.sessions.push_back(session.id);
                   }
                   ngap.session_release_result(result);
                 },
                 [&](const FlowRelease& task) {
                   if (failure || procedure.released.empty()) return;
                   ngap.session_notify({.ue = ue.key,
                                        .id = task.session,
                                        .flows = {},
                                        .released = std::move(procedure.released),
                                        .session_released = std::nullopt});
                 },
                 [&](const SessionDrop& task) {
                   if (failure) return;
                   ngap.session_notify({.ue = ue.key,
                                        .id = task.session,
                                        .flows = {},
                                        .released = {},
                                        .session_released = task.cause});
                 },
                 [](const auto&) {}},  // nobody has asked for it
      procedure.task);
}

// The UE has done what was asked for, or there was nothing for it to do.
// Only the flows have failed. What the first part has done holds, and with it the session counts as
// modified and gets its NAS (TS 38.413 V17.15.0 8.2.3.2).
void Rrc::report_second_part(Ue& ue, const SessionChange& task, std::vector<SessionResult> results,
                             NgapCause cause) {
  std::vector<Task> nas;
  for (size_t i = 0; i < results.size(); ++i) {
    SessionResult& result = results[i];
    const SessionModify& request = task.request.sessions[i];
    if (!result.ok) continue;
    if (!request.ambr && !request.ul && !request.security && request.release.empty()) {
      fail(result, cause);
      continue;
    }
    for (const Qfi qfi : std::exchange(result.flows, {})) result.failed.push_back({qfi, cause});
    if (!request.nas.empty()) nas.emplace_back(NasTransfer{request.nas});
  }
  ue.tasks.insert(ue.tasks.begin(), std::make_move_iterator(nas.begin()),
                  std::make_move_iterator(nas.end()));
  ports_.ngap.session_modify_result({.ue = ue.key, .sessions = std::move(results)});
}

void Rrc::end_procedure(Ue& ue) {
  ue.total.stop();
  Procedure procedure = std::move(*ue.procedure);
  ue.procedure.reset();
  if (!ue.given_up) report(ue, procedure, std::nullopt);
}

// --- Sessions ---------------------------------------------------------------------------------

BearerRules Rrc::rules_of(const Ue& ue) {
  victims_.clear();
  return {.cell = cell_,
          .n3_address = options_.n3_address,
          .capabilities = ue.capabilities.value_or(UeCapabilities{}),
          .security = ue.algorithms,
          .header_compression = options_.header_compression,
          .new_teid = [this, key = ue.key](PduSessionId id) { return new_teid(key, id); },
          .admit = [this, &ue](
                       const Bearers& planned, PduSessionId session,
                       const QosFlowSetup& flow) { return admit_gbr(ue, planned, session, flow); }};
}

// ran-protocols.md 7.3: generation, UE, PDU session. A TEID of 0 has no owner.
uint32_t Rrc::new_teid(UeKey key, PduSessionId session) {
  uint16_t& generation = teid_generations_[index_of(key) * 256 + session];
  generation = static_cast<uint16_t>(generation % 0xFFF + 1);
  return uint32_t{generation} << 20 | static_cast<uint32_t>(index_of(key)) << 8 | session;
}

Rrc::Outcome Rrc::start(Ue& ue, SessionSetupRequest& task) {
  if (task.ue_ambr) ue.ue_ambr = task.ue_ambr;
  if (!ue.secured) {
    Procedure procedure{.task = std::move(task), .results = {}, .released = {}, .change = {}};
    report(ue, procedure, kNoProcedure);
    return Outcome::Done;
  }
  std::vector<Bytes> nas;
  if (!task.nas.empty()) nas.push_back(task.nas);
  return set_up_sessions(ue, task.sessions, std::move(nas), [&] { return Task(std::move(task)); });
}

Rrc::Outcome Rrc::set_up_sessions(Ue& ue, const std::vector<SessionSetup>& sessions,
                                  std::vector<Bytes> nas, const std::function<Task()>& take) {
  const BearerRules rules = rules_of(ue);
  BearerPlan plan(ue.bearers, ue.used_drb_ids, rules);
  std::vector<SessionResult> results = plan.set_up(sessions);
  if (plan.out_of_ids() && !ue.bearers.drbs.empty() && !ue.refreshed) return Outcome::Refresh;
  for (size_t i = 0; i < sessions.size(); ++i) {
    if (results[i].ok && !sessions[i].nas.empty()) nas.push_back(sessions[i].nas);
  }
  release_victims();
  return reconfigure(ue,
                     {.task = take(), .results = std::move(results), .released = {}, .change = {}},
                     {.bearers = plan.bearers(), .nas = std::move(nas)});
}

namespace {

// All that needs no room. A flow that shall be changed and released stays as it is (8.2.3.4).
std::vector<SessionModify> first_part_of(std::vector<SessionModify> sessions) {
  for (SessionModify& session : sessions) {
    const std::vector<QosFlowSetup> flows = std::exchange(session.add_or_modify, {});
    std::erase_if(session.release, [&](const QosFlowCause& released) {
      return std::any_of(flows.begin(), flows.end(),
                         [&](const QosFlowSetup& flow) { return flow.qfi == released.qfi; });
    });
  }
  return sessions;
}

}  // namespace

Rrc::Outcome Rrc::start(Ue& ue, SessionChange& task) {
  const std::vector<SessionModify>& sessions = task.request.sessions;
  const BearerRules rules = rules_of(ue);
  BearerPlan plan(ue.bearers, ue.used_drb_ids, rules);
  std::vector<SessionResult> results = plan.modify(sessions);
  // Up to the answer of the UE ran-slot and ran-up have the DRBs that go besides the new ones. If
  // that is more than a UE may have, those go first. This comes before the look at the identities:
  // a new key frees only those that the UE does not use, which are too few for some of these.
  if (ue.bearers.drbs.size() + without(plan.bearers().drbs, ue.bearers).size() > kMaxDrb) {
    BearerPlan first(ue.bearers, ue.used_drb_ids, rules);
    first.modify(first_part_of(sessions));
    task.part = SessionChange::Part::First;
    return reconfigure(ue, {.task = std::move(task), .results = {}, .released = {}, .change = {}},
                       {.bearers = first.bearers(), .nas = {}});
  }
  if (plan.out_of_ids() && !ue.refreshed) return Outcome::Refresh;
  // The link was lost during the first part, and now there is room for both.
  if (task.part == SessionChange::Part::First) task.part = SessionChange::Part::Whole;
  std::vector<Bytes> nas;
  for (size_t i = 0; i < results.size(); ++i) {  // TS 38.413 V17.15.0 8.2.3.2
    if (results[i].ok && !sessions[i].nas.empty()) nas.push_back(sessions[i].nas);
  }
  release_victims();
  return reconfigure(
      ue, {.task = std::move(task), .results = std::move(results), .released = {}, .change = {}},
      {.bearers = plan.bearers(), .nas = std::move(nas)});
}

Rrc::Outcome Rrc::start(Ue& ue, SessionReleaseCommand& task) {
  const BearerRules rules = rules_of(ue);
  BearerPlan plan(ue.bearers, ue.used_drb_ids, rules);
  std::vector<SessionResult> results;
  for (const SessionRelease& session : task.sessions) {
    if (!plan.release(session.id)) continue;  // unknown, or there twice (8.2.2.4)
    SessionResult result{};
    result.id = session.id;
    results.push_back(std::move(result));
  }
  std::vector<Bytes> nas;
  if (!task.nas.empty()) nas.push_back(task.nas);
  const bool last = !results.empty() && plan.bearers().drbs.empty();
  Procedure procedure{
      .task = std::move(task), .results = std::move(results), .released = {}, .change = {}};
  if (!last) {
    return reconfigure(ue, std::move(procedure),
                       {.bearers = plan.bearers(), .nas = std::move(nas)});
  }
  report(ue, procedure, std::nullopt);
  hollow_out(ue);
  if (!nas.empty() && ue.given_up) {
    ports_.ngap.nas_not_delivered(ue.key, nas.front(), kUnspecified);
  } else if (!nas.empty()) {
    ue.tasks.emplace_front(NasTransfer{std::move(nas.front())});
  }
  return Outcome::Done;
}

// The UE has suspended all but SRB1, and without a DRB there is no message that ends this.
void Rrc::end_without_drb(Ue& ue) {
  give_up(ue, radio_cause(RadioNetworkCause::ReleaseDueToNgranReason));
}

void Rrc::hollow_out(Ue& ue) {
  const std::vector<Drb> drbs = ue.bearers.drbs;
  const std::vector<Session> sessions = ue.bearers.sessions;
  ue.leftovers.insert(ue.leftovers.end(), drbs.begin(), drbs.end());
  ue.bearers = {};
  configure_directly(ue, ue.bearers);
  // ran-slot removes no bearer that the configuration in force has, so there they stay up to the
  // RemoveUe. Their DL is closed since the re-establishment.
  remove_bearers(ue, drbs, !ue.restore_due);
  for (const Session& session : sessions) {
    UpCommand command = up_command(UpCommand::Type::RemoveSession, ue.key, session.id);
    write(command);
  }
  ue.worn_drbs.clear();
  if (ue.restore_due) return end_without_drb(ue);
  ue.state = settled_state(ue);
  ue.idle_limit.start(config_.procedure_guard_ms);
}

// Also one that is still being set up: ran-up reports what is wrong with a tunnel only once (7.3).
void Rrc::drop_session(Ue& ue, PduSessionId session, NgapCause cause) {
  const auto is_same = [&](const Task& task) {
    const auto* const drop = std::get_if<SessionDrop>(&task);
    return drop != nullptr && drop->session == session;
  };
  const bool is_known = ue.bearers.find_session(session) != nullptr ||
                        (ue.procedure && ue.procedure->change &&
                         ue.procedure->change->bearers.find_session(session) != nullptr);
  // ran-up repeats itself every second, also while the link is lost.
  if (!is_known || ue.given_up || std::any_of(ue.tasks.begin(), ue.tasks.end(), is_same)) return;
  enqueue(ue, SessionDrop{session, cause});
}

Rrc::Outcome Rrc::start(Ue& ue, SessionDrop& task) {
  const BearerRules rules = rules_of(ue);
  BearerPlan plan(ue.bearers, ue.used_drb_ids, rules);
  if (!plan.release(task.session)) return Outcome::Done;
  Procedure procedure{.task = task, .results = {}, .released = {}, .change = {}};
  if (!plan.bearers().drbs.empty()) {
    return reconfigure(ue, std::move(procedure), {.bearers = plan.bearers(), .nas = {}});
  }
  report(ue, procedure, std::nullopt);
  hollow_out(ue);
  return Outcome::Done;
}

Rrc::Outcome Rrc::start(Ue& ue, FlowRelease& task) {
  const BearerRules rules = rules_of(ue);
  BearerPlan plan(ue.bearers, ue.used_drb_ids, rules);
  std::vector<QosFlowCause> released = plan.release_flows(task.session, task.flows);
  if (released.empty()) return Outcome::Done;
  return reconfigure(
      ue, {.task = std::move(task), .results = {}, .released = std::move(released), .change = {}},
      {.bearers = plan.bearers(), .nas = {}});
}

// ran-protocols.md 6.8.6: another identity is another BEARER of the cipher, so COUNT starts anew.
Rrc::Outcome Rrc::start(Ue& ue, DrbReplacement& task) {
  std::erase(ue.worn_drbs, task.drb);
  if (ue.bearers.find_drb(task.drb) == nullptr) return Outcome::Done;
  const BearerRules rules = rules_of(ue);
  BearerPlan plan(ue.bearers, ue.used_drb_ids, rules);
  if (!plan.replace(task.drb)) {
    if (plan.out_of_ids()) return Outcome::Refresh;
    ue.worn_drbs.push_back(task.drb);  // 16 DRBs: when one of them has gone
    return Outcome::Done;
  }
  return reconfigure(ue, {.task = task, .results = {}, .released = {}, .change = {}},
                     {.bearers = plan.bearers(), .nas = {}});
}

// --- The rest ---------------------------------------------------------------------------------

Rrc::Outcome Rrc::start(Ue& ue, Restoration& task) {
  if (ue.restore_due && ue.bearers.drbs.empty()) {
    end_without_drb(ue);
    return Outcome::Done;
  }
  return reconfigure(ue, {.task = task, .results = {}, .released = {}, .change = {}},
                     {.bearers = ue.bearers, .nas = {}});
}

Rrc::Outcome Rrc::start(Ue& ue, NasTransfer& task) {
  if (task.nas.size() > kMaxSrbMessage - 8) {  // more than the message has besides
    ports_.ngap.nas_not_delivered(ue.key, task.nas, kUnspecified);
    return Outcome::Done;
  }
  return send_nas(ue, task.nas) ? Outcome::Done : Outcome::Wait;
}

Rrc::Outcome Rrc::start(Ue& ue, LimitUpdate& task) {
  ue.limits_due = false;
  if (ue.bearers.drbs.empty()) return Outcome::Done;
  ue.procedure = Procedure{.task = task, .results = {}, .released = {}, .change = {}};
  apply_directly(ue, ue.bearers);
  return Outcome::Done;
}

Rrc::Outcome Rrc::start(Ue& ue, ContextChange& task) {
  if (task.request.ue_ambr) {
    ue.ue_ambr = task.request.ue_ambr;
    ue.limits_due = true;
  }
  std::optional<NgapCause> failure;
  if (task.request.security) {
    // Together with the new key (8.3.4.2). The message that changes the key cannot change the
    // algorithms, so the present ones have to be good enough.
    ue.security_capabilities = *task.request.security;
    const bool allowed = [&] {
      RrcConfig present = config_;
      present.cipher_order.clear();
      present.cipher_order.push_back(ue.algorithms.nea);
      present.integrity_order.clear();
      present.integrity_order.push_back(ue.algorithms.nia);
      return choose_algorithms(present, ue.security_capabilities).has_value();
    }();
    if (!allowed) failure = radio_cause(RadioNetworkCause::AlgorithmsNotSupported);
  }
  if (!failure && task.k_gnb) {
    // A reconfiguration with sync needs SRB2 and a DRB (TS 38.331 V17.18.0 5.3.5.2).
    if (!ue.secured || ue.bearers.drbs.empty()) {
      failure = kNoProcedure;
    } else {
      return may_reestablish_drbs(ue) ? refresh(ue, Task(std::move(task))) : Outcome::Wait;
    }
  }
  Procedure procedure{.task = std::move(task), .results = {}, .released = {}, .change = {}};
  report(ue, procedure, failure);
  return Outcome::Done;
}

Rrc::Outcome Rrc::start(Ue& ue, KeyRefreshTask& task) {
  return may_reestablish_drbs(ue) ? refresh(ue, task) : Outcome::Wait;
}

void Rrc::after_change(Ue& ue) {
  requeue_undelivered(ue);
  int unused = 0;
  for (DrbId id = 1; id <= kLastDrbId; ++id) unused += (ue.used_drb_ids & bit_of(id)) == 0 ? 1 : 0;
  if (unused < kLowDrbIds) ue.refresh_due = true;
}

// --- GBR flows (2.4.1) ------------------------------------------------------------------------

namespace {

struct Load {
  double dl = 0, ul = 0;
};

// Of a UE with all PRBs. Before its first LinkRate: MCS 0 (QPSK, 120/1024) in the 1400 DL and 400
// UL slots of a second.
Load share_of(const FlowQos& qos, const L2Event::Rate& rate, uint16_t n_rb) {
  const double bits = n_rb * 156 * 2 * 120 / 1024.0;
  const double dl = rate.dl_kbps != 0 ? 1000.0 * rate.dl_kbps : 1400 * bits;
  const double ul = rate.ul_kbps != 0 ? 1000.0 * rate.ul_kbps : 400 * bits;
  return {static_cast<double>(qos.gfbr_dl) / dl, static_cast<double>(qos.gfbr_ul) / ul};
}

}  // namespace

bool Rrc::admit_gbr(const Ue& ue, const Bearers& planned, PduSessionId session,
                    const QosFlowSetup& flow) {
  struct Candidate {
    Victim victim;
    uint8_t priority;
    Load load;
  };
  std::vector<Candidate> candidates;
  Load load = share_of(flow.qos, ue.rate, cell_.phy.carrier_n_rb);
  const auto add = [&](const Ue& other, const Bearers& bearers) {
    for (const Drb& drb : bearers.drbs) {
      for (const QosFlowSetup& present : drb.flows) {
        if (!present.qos.gbr) continue;
        const Victim place{other.key, drb.config.session, present.qfi};
        const bool itself = &other == &ue && place.session == session && place.qfi == flow.qfi;
        const bool goes = std::any_of(victims_.begin(), victims_.end(), [&](const Victim& victim) {
          return victim.ue == place.ue && victim.session == place.session &&
                 victim.qfi == place.qfi;
        });
        if (itself || goes) continue;
        const Load share = share_of(present.qos, other.rate, cell_.phy.carrier_n_rb);
        load.dl += share.dl;
        load.ul += share.ul;
        // Priority 1 is the highest (TS 38.413 9.3.1.19).
        if (present.arp.preemptable && present.arp.priority > flow.arp.priority) {
          candidates.push_back({place, present.arp.priority, share});
        }
      }
    }
  };
  for_each_ue([&](const Ue& other) {
    if (&other == &ue) return add(other, planned);
    add(other, other.procedure && other.procedure->change ? other.procedure->change->bearers
                                                          : other.bearers);
  });
  const double limit = static_cast<double>(config_.gbr_load_limit);
  const auto fits = [&] { return load.dl <= limit && load.ul <= limit; };
  if (fits()) return true;
  if (!flow.arp.can_preempt) return false;
  std::stable_sort(candidates.begin(), candidates.end(),
                   [](const Candidate& a, const Candidate& b) { return a.priority > b.priority; });
  std::vector<Victim> chosen;
  for (const Candidate& candidate : candidates) {
    if (fits()) break;
    load.dl -= candidate.load.dl;
    load.ul -= candidate.load.ul;
    chosen.push_back(candidate.victim);
  }
  if (!fits()) return false;
  victims_.insert(victims_.end(), chosen.begin(), chosen.end());
  return true;
}

void Rrc::release_victims() {
  for (const Victim& victim : std::exchange(victims_, {})) {
    Ue* const ue = find(victim.ue);
    if (ue == nullptr) continue;
    const NgapCause cause = radio_cause(RadioNetworkCause::ReleaseDueToPreemption);
    // Behind what the UE is at; if it is the UE of the new flow, that is this very request.
    ue->tasks.push_back(FlowRelease{victim.session, {{victim.qfi, cause}}});
  }
}

}  // namespace gstack::ran::rrc
