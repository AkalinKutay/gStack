// What RRC has to say about a UE: INgap.

#include <algorithm>

#include "common/log/log.h"
#include "ran/ngap/proc/ngap.h"

namespace gstack::ran::ngap {
namespace {

// A UE that waits for the first answer of the AMF has little to say; more than this is not normal.
constexpr size_t kMaxEarlyNas = 8;

constexpr NgapCause kNoTransport{NgapCause::Group::Transport, 0};

void add_sessions(UeContext& ue, const std::vector<SessionResult>& results) {
  for (const SessionResult& session : results) {
    if (session.ok) ue.sessions[session.id] = {session.flows.begin(), session.flows.end()};
  }
}

}  // namespace

// --- UE contexts ------------------------------------------------------------------------------

UeContext* Ngap::find(UeKey key) noexcept {
  const auto index = static_cast<size_t>(key.index);
  if (index >= ues_.size() || !ues_[index] || !(ues_[index]->key == key)) return nullptr;
  return &*ues_[index];
}

UeContext& Ngap::at(UeKey key) {
  UeContext* const ue = find(key);
  GSTACK_ASSERT(ue != nullptr && "RRC calls for a UE between initial_ue() and context_released()");
  return *ue;
}

Location Ngap::location(const UeContext& ue) const noexcept {
  return {setup_.plmn, nr_cell_identity_, {ue.selected_plmn, tac_}};
}

void Ngap::release_locally(UeContext& ue, NgapCause cause) {
  if (!std::exchange(ue.connected, false)) return;
  if (!ue.release) tell(ue.key, ContextReleaseCommand{cause});
}

void Ngap::abandon(UeContext& ue, NgapCause cause) {
  // The gNB has no more use for the connection, and the AMF may name it no longer (8.7.4.2.2).
  if (send(0, NgReset{cause, {{ue.amf, ue.ran}}, {}})) release_locally(ue, cause);
}

void Ngap::initial_ue(const InitialUeInfo& info) {
  const auto index = static_cast<size_t>(info.ue.index);
  GSTACK_ASSERT(index < ues_.size() && !ues_[index] && "context_released() comes first");
  UeContext& ue = ues_[index].emplace();
  ue.key = info.ue;
  // Not used again for a long time (10.6), and a stream of its own for every UE if there are enough
  // (ran-protocols.md 7.1).
  ue.ran = static_cast<RanUeId>(allocated_++ * kMaxUe + index);
  ue.selected_plmn = info.selected_plmn;
  if (state_ != State::Ready) {
    tell(ue.key, ContextReleaseCommand{kNoTransport});
    return;
  }
  ue.connected = true;
  send(ue, InitialUeMessage{ue.ran, info.nas, location(ue), info.cause, info.tmsi,
                            /*context_request=*/true});
}

void Ngap::request_release(UeKey key, NgapCause cause, std::span<const PduSessionId> active) {
  UeContext& ue = at(key);
  if (!ue.connected || ue.release) return;  // RRC hears of the release soon
  if (!ue.amf) return abandon(ue, cause);   // the message needs the AMF UE NGAP ID
  // The AMF should start the release now (8.3.2.2), but no timer of the standard watches over it.
  ue.release_answer.start(kAnswerLimitUs);
  send(ue, UeContextReleaseRequest{ue.ids(), cause, {active.begin(), active.end()}});
}

void Ngap::context_released(UeKey key, std::span<const PduSessionId> released) {
  UeContext& ue = at(key);
  const RanUeId ran = ue.ran;
  if (ue.release) {
    send(ue,
         UeContextReleaseComplete{
             ue.ids(), location(ue), {released.begin(), released.end()}, std::move(*ue.release)});
  } else if (ue.connected) {
    const NgapCause cause = cause_of(RadioNetworkCause::ReleaseDueToNgranReason);
    send(0, NgReset{cause, {{ue.amf, ran}}, {}});
  }
  ues_[static_cast<size_t>(key.index)].reset();

  for (Reset& reset : resets_) std::erase(reset.ues, ran);
  while (!resets_.empty() && resets_.front().ues.empty()) {
    const NgResetAcknowledge answer = std::move(resets_.front().answer);
    resets_.pop_front();
    send(0, answer);
  }
}

// --- NAS and capabilities ---------------------------------------------------------------------

void Ngap::uplink_nas(UeKey key, std::span<const uint8_t> nas) {
  UeContext& ue = at(key);
  if (!ue.connected) return;
  Bytes message(nas.begin(), nas.end());
  if (ue.amf) {
    send(ue, UplinkNasTransport{ue.ids(), std::move(message), location(ue)});
  } else if (ue.early_nas.size() < kMaxEarlyNas) {
    ue.early_nas.push_back(std::move(message));  // until the AMF has answered
  } else {
    GSTACK_LOG(ngap, warn, "ran_ue_id={} too many NAS messages before the AMF answers", ue.ran);
  }
}

void Ngap::nas_not_delivered(UeKey key, std::span<const uint8_t> nas, NgapCause cause) {
  UeContext& ue = at(key);
  if (!ue.connected) return;
  GSTACK_ASSERT(ue.amf && "the NAS message came from the AMF");
  send(ue, NasNonDeliveryIndication{ue.ids(), {nas.begin(), nas.end()}, cause});
}

void Ngap::radio_capability(UeKey key, std::span<const uint8_t> container) {
  UeContext& ue = at(key);
  if (!ue.connected) return;
  GSTACK_ASSERT(ue.amf && "the capability is asked for after AS security only");
  ue.amf_capability.clear();  // is older
  ue.ue_capability.assign(container.begin(), container.end());
  send(ue, UeRadioCapabilityInfoIndication{ue.ids(), ue.ue_capability});
}

void Ngap::capability_check_result(UeKey key, bool ims_voice_supported) {
  UeContext& ue = at(key);
  if (!ue.connected) return;
  Request request = take(ue, Procedure::UeRadioCapabilityCheck);
  answer(
      ue, Procedure::UeRadioCapabilityCheck,
      UeRadioCapabilityCheckResponse{ue.ids(), ims_voice_supported, std::move(request.findings)});
}

// --- Answers to the AMF -----------------------------------------------------------------------

Request Ngap::take(UeContext& ue, Procedure procedure) {
  std::deque<Request>& requests = ue.requests[procedure];
  GSTACK_ASSERT(!requests.empty() && "a result without a request");
  Request request = std::move(requests.front());
  requests.pop_front();
  return request;
}

void Ngap::answer(UeContext& ue, Procedure procedure, UplinkMessage message) {
  send(ue, std::move(message));
  std::deque<Request>& requests = ue.requests[procedure];
  while (!requests.empty() && requests.front().answer) {
    send(ue, std::move(*requests.front().answer));
    requests.pop_front();
  }
}

void Ngap::answer_in_turn(UeContext& ue, Procedure procedure, UplinkMessage message) {
  if (ue.waits_for(procedure)) {
    ue.requests[procedure].emplace_back().answer = std::move(message);
  } else {
    send(ue, std::move(message));
  }
}

// --- Context and sessions ---------------------------------------------------------------------

void Ngap::context_setup_result(const ContextSetupResult& result) {
  UeContext& ue = at(result.ue);
  if (!ue.connected) return;
  Request request = take(ue, Procedure::InitialContextSetup);
  if (result.ok) {
    add_sessions(ue, result.sessions);
    answer(ue, Procedure::InitialContextSetup,
           InitialContextSetupResponse{ue.ids(), result.sessions, std::move(request.findings)});
    return;
  }
  ue.context = false;
  // The answer covers all sessions of the request (8.3.1.3), those too that RRC never came to.
  std::vector<SessionResult> sessions = result.sessions;
  for (const PduSessionId id : request.sessions) {
    const bool covered = std::any_of(sessions.begin(), sessions.end(),
                                     [&](const SessionResult& other) { return other.id == id; });
    if (!covered) sessions.push_back(failed_session(id, result.cause));
  }
  answer(ue, Procedure::InitialContextSetup,
         InitialContextSetupFailure{ue.ids(), result.cause, std::move(sessions),
                                    std::move(request.findings)});
}

void Ngap::context_modification_result(const ContextModificationResult& result) {
  UeContext& ue = at(result.ue);
  if (!ue.connected) return;
  Request request = take(ue, Procedure::UeContextModification);
  if (result.ok) {
    answer(ue, Procedure::UeContextModification,
           UeContextModificationResponse{ue.ids(), std::move(request.findings)});
  } else {
    answer(ue, Procedure::UeContextModification,
           UeContextModificationFailure{ue.ids(), result.cause, std::move(request.findings)});
  }
}

void Ngap::session_setup_result(const SessionSetupResult& result) {
  UeContext& ue = at(result.ue);
  if (!ue.connected) return;
  Request request = take(ue, Procedure::PduSessionResourceSetup);
  add_sessions(ue, result.sessions);
  answer(ue, Procedure::PduSessionResourceSetup,
         PduSessionResourceSetupResponse{ue.ids(), result.sessions, location(ue),
                                         std::move(request.findings)});
}

void Ngap::session_modify_result(const SessionModifyResult& result) {
  UeContext& ue = at(result.ue);
  if (!ue.connected) return;
  Request request = take(ue, Procedure::PduSessionResourceModify);
  std::vector<SessionResult> sessions = result.sessions;
  for (SessionResult& session : sessions) {
    if (!session.ok) continue;
    std::set<Qfi>& flows = ue.sessions[session.id];
    const std::vector<Qfi> done = session.flows;
    // Without QoS parameters a flow stays as it is, and a new one cannot be set up.
    for (const auto& [id, qfi] : request.without_qos) {
      if (id != session.id) continue;
      if (flows.contains(qfi)) {
        session.flows.push_back(qfi);
      } else {
        session.failed.push_back({qfi, cause_of(RadioNetworkCause::UnknownQosFlowId)});
      }
    }
    flows.insert(done.begin(), done.end());
    for (const auto& [id, qfi] : request.released) {
      if (id == session.id) flows.erase(qfi);
    }
    const bool unchanged = std::find(request.unchanged.begin(), request.unchanged.end(),
                                     session.id) != request.unchanged.end();
    if (unchanged && session.flows.empty()) {  // nothing was done for it (8.2.3.2)
      session = failed_session(session.id, cause_of(RadioNetworkCause::UnknownQosFlowId));
    }
  }
  answer(ue, Procedure::PduSessionResourceModify,
         PduSessionResourceModifyResponse{ue.ids(), std::move(sessions), location(ue),
                                          std::move(request.findings)});
}

void Ngap::session_release_result(const SessionReleaseResult& result) {
  UeContext& ue = at(result.ue);
  if (!ue.connected) return;
  Request request = take(ue, Procedure::PduSessionResourceRelease);
  for (const PduSessionId id : request.sessions) ue.sessions.erase(id);
  // All of the command: a session that the UE did not have is not there either (8.2.2.2), and the
  // list of the answer must not be empty.
  answer(ue, Procedure::PduSessionResourceRelease,
         PduSessionResourceReleaseResponse{ue.ids(), std::move(request.sessions), location(ue),
                                           std::move(request.findings)});
}

void Ngap::session_notify(const SessionNotify& notify) {
  UeContext& ue = at(notify.ue);
  if (!ue.connected) return;
  if (notify.session_released) {
    ue.sessions.erase(notify.id);
  } else {
    for (const QosFlowCause& flow : notify.released) ue.sessions[notify.id].erase(flow.qfi);
  }
  send(ue, PduSessionResourceNotify{ue.ids(), {notify}, location(ue)});
}

}  // namespace gstack::ran::ngap
