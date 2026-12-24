// The actions of the transition tables and the calls to the other modules.

#include <algorithm>
#include <chrono>
#include <string_view>

#include "common/log/log.h"
#include "core/smf/session/flow_lists.h"
#include "core/smf/session/messages.h"
#include "core/smf/session/session_manager.h"

namespace gstack::core::smf {
namespace {

using nas::SmCause;

// TS 38.413 V17.15.0 9.4.5: position in Cause and in the enumeration
constexpr NgapCause kNormalRelease{2, 0};     // nas: normal-release
constexpr NgapCause kReleaseBy5gc{0, 4};      // radioNetwork: release-due-to-5gc-generated-reason
constexpr NgapCause kUnknownGnbTunnel{1, 1};  // transport: unspecified
constexpr NgapCause kUnusableSetup{3, 4};     // protocol: semantic-error

// After a refused setup; twice as long after each further one (core-network.md 7.4)
constexpr std::chrono::seconds kFirstSetupWait{2};
constexpr std::chrono::seconds kLongestSetupWait{32};

ModificationOutcome outcome_of(SmEvent event) {
  switch (event) {
    case SmEvent::modification_command_reject:
    case SmEvent::command_refused:
      return ModificationOutcome::refused_by_ue;
    case SmEvent::command_refused_by_gnb:
      return ModificationOutcome::refused_by_gnb;
    case SmEvent::command_undelivered:
      return ModificationOutcome::not_delivered;
    case SmEvent::timer_expired_finally:
      return ModificationOutcome::timeout;
    default:
      return ModificationOutcome::interrupted;
  }
}

}  // namespace

void SessionManager::run(Session& s, SmEvent event, const Input& input) {
  const SmTransition t = transition(s.state, event);
  s.state = t.next;
  switch (t.action) {
    case SmAction::undefined:
    case SmAction::ignore:
      break;
    case SmAction::tunnel:
      run(s, input.tunnel, input);
      break;
    case SmAction::refuse_unknown_session:
      break;  // there is no session to run: answer_without_session()
    case SmAction::refuse_establishment:
      input.reply->n1 = make_establishment_reject(
          input.header, SmCause::message_type_not_compatible_with_state, std::nullopt);
      break;
    case SmAction::refuse_modification:
      input.reply->n1 = make_modification_reject(input.header, input.cause);
      break;
    case SmAction::report_pti_mismatch:
      input.reply->n1 = make_status(input.header, SmCause::pti_mismatch);
      break;
    case SmAction::start_modification:
      start_modification(s, input);
      break;
    case SmAction::start_release:
      start_release(s, input);
      break;
    case SmAction::note_ue_answer:
      s.procedure->ue_answer_missing = false;
      end_if_answered(s, input);
      break;
    case SmAction::note_gnb_answer:
      note_gnb_answer(s, input);
      break;
    case SmAction::repeat_command:
      repeat_command(s);
      break;
    case SmAction::finish_modification:
      finish_modification(s);
      break;
    case SmAction::cancel_modification:
      cancel_modification(s, outcome_of(event));
      break;
    case SmAction::defer_modification:
      defer_modification(s);
      break;
    case SmAction::settle_deferred_command:
      settle_deferred_command(s, input.ue_accepted);
      break;
    case SmAction::reject_session:
      reject_session(s, input);
      break;
    case SmAction::end_session:
      end_session(s, input);
      break;
  }
}

void SessionManager::run(Session& s, TunnelEvent event, const Input& input) {
  const TunnelTransition t = transition(s.tunnel, event);
  const bool refused = t.next == TunnelState::refused && s.tunnel != TunnelState::refused;
  s.tunnel = t.next;
  if (t.next != TunnelState::refused) {
    timers_.cancel(s.setup_timer);
  }
  if (t.next != TunnelState::open) {
    s.late_gnb_answers.clear();  // the gNB has nothing left to modify
  }
  switch (t.action) {
    case TunnelAction::undefined:
    case TunnelAction::ignore:
      break;
    case TunnelAction::call_ue:
      call_ue(s, input);
      break;
    case TunnelAction::call_for_data:
      if (s.data_waiting) {
        run(s, TunnelEvent::downlink_data, input);
      }
      break;
    case TunnelAction::restart_setup: {
      RuleUpdate update;
      update.dl = DlForwarding{};
      (void)apply(s, update);
      [[fallthrough]];
    }
    case TunnelAction::offer_setup:
      input.reply->n2 = make_setup_request(s);
      break;
    case TunnelAction::forward:
      open_tunnel(s, input);
      break;
    case TunnelAction::refuse_setup:
      input.reply->n2 = N2ReleaseCommand{kUnusableSetup};
      close_tunnel(s, {});
      break;
    case TunnelAction::close: {
      const bool released = event == TunnelEvent::deactivate;
      close_tunnel(s, {.keep_gbr = event == TunnelEvent::paging_failed ||
                                   (released && input.an_cause != AnReleaseCause::other),
                       .keep_buffer = released});
      if (released && s.data_waiting) {
        call_ue_later(s);
      }
      break;
    }
    case TunnelAction::replace_tunnel:
      close_tunnel(s, {.new_ul_teid = true});
      break;
    case TunnelAction::release_tunnel:
      release_tunnel(s);
      break;
    case TunnelAction::drop_flows: {
      std::vector<Qfi> lost;
      for (const FailedFlow& flow : *input.failed) {
        if (contains(s.flows, flow.qfi) ||
            (s.procedure && contains(s.procedure->modification.add_or_modify, flow.qfi))) {
          lost.push_back(flow.qfi);
        }
      }
      drop_flows(s, lost);
      break;
    }
  }
  if (refused) {
    start_setup_wait(s);
  }
}

// ---- Actions of the session ----

void SessionManager::start_modification(Session& s, const Input& input) {
  s.procedure = std::move(*input.procedure);
  Procedure& p = *s.procedure;
  std::optional<N2SmRequest> n2;
  if (p.gnb_answer_missing == GnbAnswer::modify) {
    n2 = N2ModifyRequest{std::nullopt, p.modification.add_or_modify, p.modification.release};
  } else {
    // The gNB does not have the flows, so nobody has to answer for their end.
    remove_flows(s.flows, p.modification.release);
    if (p.gnb_answer_missing == GnbAnswer::setup) {
      n2 = make_setup_request(s);
    }
  }
  start_timer(s);
  if (p.command.empty() && !n2) {
    end_if_answered(s, input);
    return;
  }
  const bool setup = p.gnb_answer_missing == GnbAnswer::setup;
  std::optional<Bytes> n1 = p.command.empty() ? std::nullopt : std::optional(p.command);
  const N1N2Status status = send(s, std::move(n1), std::move(n2), nullptr, p.modification.on_idle);
  join_deferred(s, status);
  switch (status) {
    case N1N2Status::sent:
      if (setup) {
        run(s, TunnelEvent::setup_sent, {});
      }
      break;
    case N1N2Status::paging:
      p.paged = true;
      if (setup) {
        run(s, TunnelEvent::ue_paged, {});
      }
      break;
    case N1N2Status::deferred:
      run(s, SmEvent::command_deferred, {});
      break;
    case N1N2Status::not_reachable:
      handle_unreachable(s);
      break;
  }
}

// A deferred command whose answer was lost must not take the answer to this one. The command has
// the contents of the deferred ones, and to remove a rule or a flow twice is no error for the UE
// (TS 24.501 V17.18.1 6.3.2.4 a 11 and 14). Commands that the AMF still keeps get their own answer.
void SessionManager::join_deferred(Session& s, N1N2Status status) {
  if (s.procedure->command.empty() || status == N1N2Status::not_reachable) {
    return;
  }
  std::vector<ModificationId>& joined = s.procedure->joined;
  while (!s.deferred.empty() && (status == N1N2Status::sent || s.deferred.front().sent)) {
    const DeferredCommand& command = s.deferred.front();
    joined.insert(joined.end(), command.joined.begin(), command.joined.end());
    joined.push_back(command.id);
    s.deferred.pop_front();
  }
}

void SessionManager::start_release(Session& s, const Input& input) {
  std::optional<N2SmRequest> n2;
  Procedure p;
  if (s.tunnel == TunnelState::opening || s.tunnel == TunnelState::open) {
    n2 = N2ReleaseCommand{input.header.pti != 0 ? kNormalRelease : kReleaseBy5gc};
    p.gnb_answer_missing = GnbAnswer::release;
  } else if (s.tunnel == TunnelState::reopening) {
    p.gnb_answer_missing = GnbAnswer::release;  // is releasing them already
  }
  p.id = {++last_procedure_};
  p.pti = input.header.pti;
  p.command = make_release_command({s.key.pdu_session_id, p.pti}, input.cause);
  p.ue_answer_missing = true;
  stop_timer(s);  // of a modification
  s.procedure = std::move(p);
  // TS 23.502 V17.15.0 4.3.4.2 step 2
  free_resources(s, std::nullopt);
  start_timer(s);
  if (send(s, s.procedure->command, std::move(n2), input.reply) == N1N2Status::not_reachable) {
    handle_unreachable(s);
  }
}

void SessionManager::note_gnb_answer(Session& s, const Input& input) {
  Procedure& p = *s.procedure;
  if (s.state == SmState::modification_pending) {
    FlowList accepted;
    FailedList failed;
    for (const QosFlow& flow : p.modification.add_or_modify) {
      if (contains(*input.accepted, flow.qfi)) {
        (void)accepted.try_push_back(flow.qfi);
      }
    }
    for (const FailedFlow& flow : *input.failed) {
      if (contains(p.modification.add_or_modify, flow.qfi)) {
        (void)failed.try_push_back(flow);
      }
    }
    std::erase_if(p.modification.add_or_modify,
                  [&](const QosFlow& flow) { return !contains(accepted, flow.qfi); });
    // They are gone, whatever the UE answers.
    remove_flows(s.flows, p.modification.release);
    notify([ref = s.ref, id = p.id, accepted, failed](SessionObserver& observer) {
      observer.on_flows_answered(ref, id, accepted, failed);
    });
  }
  p.gnb_answer_missing = GnbAnswer::none;
  end_if_answered(s, input);
}

void SessionManager::end_if_answered(Session& s, const Input& input) {
  if (!s.procedure->ue_answer_missing && s.procedure->gnb_answer_missing == GnbAnswer::none) {
    run(s, SmEvent::procedure_done, input);
  }
}

void SessionManager::repeat_command(Session& s) {
  start_timer(s);
  // The timer also watches over the answer of the gNB. NGAP needs no repetition.
  if (!s.procedure->ue_answer_missing) {
    return;
  }
  const N1N2Status status = send(s, s.procedure->command, std::nullopt, nullptr);
  if (status == N1N2Status::not_reachable) {
    handle_unreachable(s);
  } else {
    join_deferred(s, status);
  }
}

void SessionManager::finish_modification(Session& s) {
  put_flows(s.flows, s.procedure->modification.add_or_modify);
  cancel_modification(s, ModificationOutcome::completed);
}

void SessionManager::cancel_modification(Session& s, ModificationOutcome outcome) {
  stop_timer(s);
  Procedure& p = *s.procedure;
  // After five expiries of T3591 a gNB that has not answered will not do it any more.
  if (p.gnb_answer_missing == GnbAnswer::modify &&
      (outcome == ModificationOutcome::refused_by_ue ||
       outcome == ModificationOutcome::not_delivered)) {
    s.late_gnb_answers.push_back(p.modification.release);
  }
  p.joined.push_back(p.id);
  report_end(s, std::move(p.joined), outcome);
  s.procedure.reset();
}

void SessionManager::defer_modification(Session& s) {
  stop_timer(s);
  Procedure& p = *s.procedure;
  remove_flows(s.flows, p.modification.release);  // an idle UE has no gNB that would have them
  s.deferred.push_back({p.id, std::move(p.modification), std::move(p.joined), false});
  s.procedure.reset();
}

void SessionManager::settle_deferred_command(Session& s, bool accepted) {
  DeferredCommand& command = s.deferred.front();
  command.joined.push_back(command.id);
  report_end(s, std::move(command.joined),
             accepted ? ModificationOutcome::completed : ModificationOutcome::refused_by_ue);
  s.deferred.pop_front();
}

void SessionManager::report_end(const Session& s, std::vector<ModificationId> ids,
                                ModificationOutcome outcome) {
  notify([ref = s.ref, ids = std::move(ids), outcome](SessionObserver& observer) {
    for (const ModificationId id : ids) {
      observer.on_modification_finished(ref, id, outcome);
    }
  });
}

void SessionManager::reject_session(Session& s, const Input& input) {
  Bytes reject = make_establishment_reject({s.key.pdu_session_id, s.establishment_pti},
                                           SmCause::insufficient_resources,
                                           back_off(SmCause::insufficient_resources));
  // If only the ACCEPT was lost, the gNB has the resources.
  std::optional<N2SmRequest> n2;
  if (input.reply == nullptr) {
    n2 = N2ReleaseCommand{kReleaseBy5gc};
  }
  (void)send(s, std::move(reject), std::move(n2), input.reply);
  s.tunnel = TunnelState::closed;
  end_session(s, input);
}

void SessionManager::end_session(Session& s, const Input& input) {
  stop_timer(s);
  s.procedure.reset();
  if (!input.amf_cause) {
    if (input.reply != nullptr) {
      input.reply->released = true;
      if (s.tunnel == TunnelState::opening || s.tunnel == TunnelState::open) {
        input.reply->n2 = N2ReleaseCommand{kReleaseBy5gc};
      }
    } else {
      events_.post([amf = amf_, ref = s.ref] { amf->sm_context_released(ref); });
    }
  }
  if (s.has_resources) {
    free_resources(s, input.amf_cause);
  }
  by_key_.erase({s.key.supi.imsi, s.key.pdu_session_id});
}

// ---- Actions of the user plane ----

void SessionManager::call_ue(Session& s, const Input& input) {
  switch (send(s, std::nullopt, make_setup_request(s), input.reply)) {
    case N1N2Status::sent:
      run(s, TunnelEvent::setup_sent, {});
      break;
    case N1N2Status::not_reachable:
      run(s, TunnelEvent::paging_failed, {});
      break;
    case N1N2Status::paging:
    case N1N2Status::deferred:
      break;
  }
}

void SessionManager::open_tunnel(Session& s, const Input& input) {
  std::vector<Qfi> lost;
  for (const QosFlow& flow : s.flows) {
    if (!contains(*input.accepted, flow.qfi)) {
      lost.push_back(flow.qfi);
    }
  }
  drop_flows(s, lost);
  RuleUpdate update;
  update.dl = DlForwarding{DlAction::forward, input.gnb};
  (void)apply(s, update);
  s.data_waiting = false;
  s.setup_wait = std::chrono::seconds(0);
  notify(
      [ref = s.ref](SessionObserver& observer) { observer.on_user_plane(ref, UpChange::opened); });
}

void SessionManager::close_tunnel(Session& s, Closing closing) {
  std::vector<Qfi> lost;
  for (const QosFlow& flow : s.flows) {
    if (flow.gbr && !closing.keep_gbr) {
      lost.push_back(flow.qfi);
    }
  }
  drop_flows(s, lost);
  RuleUpdate update;
  update.dl = DlForwarding{};
  if (!closing.keep_buffer) {
    // The UPF reports only the first packet of its buffer, so an old one would hide the next.
    update.drop_buffer = true;
    s.data_waiting = false;
  }
  update.new_ul_teid = closing.new_ul_teid;
  (void)apply(s, update);
  const UpChange change = closing.keep_gbr ? UpChange::closed : UpChange::closed_gbr_lost;
  notify([ref = s.ref, change](SessionObserver& observer) { observer.on_user_plane(ref, change); });
}

// For packets that wait after the connection has ended. From the queue: the AMF is in the middle of
// a call.
void SessionManager::call_ue_later(const Session& s) {
  events_.post([this, ref = s.ref] {
    Session* const waiting = session(ref);
    if (waiting != nullptr && waiting->data_waiting) {
      Input input;
      input.tunnel = TunnelEvent::downlink_data;
      run(*waiting, SmEvent::downlink_data, input);
    }
  });
}

// Every packet would otherwise start a setup that the gNB refuses again.
void SessionManager::start_setup_wait(Session& s) {
  s.setup_wait = std::clamp(2 * s.setup_wait, kFirstSetupWait, kLongestSetupWait);
  s.setup_timer = timers_.start(
      std::chrono::nanoseconds(s.setup_wait).count(),
      [](void* self, uint32_t ref) noexcept {
        auto* manager = static_cast<SessionManager*>(self);
        if (const Session* session = manager->session({ref})) {
          manager->post_setup_wait(*session);
        }
      },
      this, s.ref.value);
  if (s.setup_timer.generation == 0) {
    GSTACK_LOG(core, error, "smf: no timer left");
    post_setup_wait(s);
  }
}

void SessionManager::release_tunnel(Session& s) {
  RuleUpdate update;
  update.dl = DlForwarding{};
  (void)apply(s, update);
  switch (send(s, std::nullopt, N2ReleaseCommand{kUnknownGnbTunnel}, nullptr)) {
    case N1N2Status::sent:
    case N1N2Status::deferred:
      break;
    case N1N2Status::paging:
      run(s, TunnelEvent::ue_paged, {});
      break;
    case N1N2Status::not_reachable:
      run(s, TunnelEvent::paging_failed, {});
      break;
  }
}

void SessionManager::drop_flows(Session& s, const std::vector<Qfi>& flows) {
  if (flows.empty()) {
    return;
  }
  remove_flows(s.flows, flows);
  if (s.procedure) {
    remove_flows(s.procedure->modification.add_or_modify, flows);
  }
  notify([ref = s.ref, flows](SessionObserver& observer) { observer.on_flows_lost(ref, flows); });
}

// ---- Peers ----

N1N2Status SessionManager::send(Session& s, std::optional<Bytes> n1, std::optional<N2SmRequest> n2,
                                SmResponse* reply, OnIdle on_idle) {
  if (reply == nullptr) {
    GSTACK_ASSERT(amf_ != nullptr && "set_amf() first");
    return amf_->n1n2_transfer({s.key, std::move(n1), std::move(n2), on_idle});
  }
  if (n1) {
    reply->n1 = std::move(n1);
  }
  if (n2) {
    reply->n2 = std::move(n2);
  }
  return N1N2Status::sent;
}

Result<void> SessionManager::apply(Session& s, const RuleUpdate& update) {
  const Result<UpSessionInfo> info = upf_.modify(s.up_id, update);
  if (info) {
    s.cn = info.value().cn;
    return {};
  }
  GSTACK_LOG(core, error, "smf: the UPF refuses the rules of PDU session {} of {}: {}",
             s.key.pdu_session_id, std::string_view(s.key.supi.imsi),
             std::string_view(info.error().message));
  events_.post([this, ref = s.ref] { (void)release(ref, SmCause::network_failure); });
  return info.error();
}

void SessionManager::free_resources(Session& s, std::optional<SmReleaseCause> cause) {
  upf_.release(s.up_id);
  by_up_id_.erase(s.up_id.value);
  // Before the address goes to another session: the PCF finds sessions by their address.
  pcf_.session_released(s.key);
  pools_[s.dnn_index].release(s.ue_ip);
  s.has_resources = false;
  s.tunnel = TunnelState::closed;
  s.data_waiting = false;
  timers_.cancel(s.setup_timer);
  notify([ref = s.ref, key = s.key, ims = s.ims, cause](SessionObserver& observer) {
    observer.on_session_released(ref, key, ims, cause);
  });
}

void SessionManager::start_timer(Session& s) {
  const std::chrono::nanoseconds duration =
      s.state == SmState::inactive_pending ? config_.t3592 : config_.t3591;
  s.procedure->timer = timers_.start(
      duration.count(),
      [](void* self, uint32_t ref) noexcept {
        auto* manager = static_cast<SessionManager*>(self);
        if (const Session* session = manager->session({ref})) {
          manager->post_expiry(*session);
        }
      },
      this, s.ref.value);
  if (s.procedure->timer.generation == 0) {
    // Without a timer nobody would end the procedure.
    GSTACK_LOG(core, error, "smf: no timer left");
    s.procedure->expiries = kLastExpiry - 1;
    post_expiry(s);
  }
}

void SessionManager::stop_timer(Session& s) {
  if (s.procedure) {
    timers_.cancel(s.procedure->timer);
  }
}

// By way of the queue: the caller may be in the middle of a call.
void SessionManager::post_expiry(const Session& s) {
  if (s.procedure) {
    events_.post([this, ref = s.ref, id = s.procedure->id] { handle_timer(ref, id); });
  }
}

void SessionManager::post_setup_wait(const Session& s) {
  events_.post([this, ref = s.ref, timer = s.setup_timer] { handle_setup_wait(ref, timer); });
}

void SessionManager::notify(std::function<void(SessionObserver&)> call) {
  if (observer_ != nullptr) {
    events_.post([observer = observer_, call = std::move(call)] { call(*observer); });
  }
}

}  // namespace gstack::core::smf
