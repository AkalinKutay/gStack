// What the AMF wants for a UE.

#include <algorithm>

#include "common/log/log.h"
#include "ran/ngap/proc/ngap.h"

namespace gstack::ran::ngap {
namespace {

template <class Session>
std::vector<PduSessionId> ids_of(const std::vector<Session>& sessions) {
  std::vector<PduSessionId> ids;
  ids.reserve(sessions.size());
  for (const Session& session : sessions) ids.push_back(session.id);
  return ids;
}

// The procedures that work on a UE context.
bool has_context(const UeContext& ue) noexcept { return ue.context && !ue.release; }

}  // namespace

Ngap::Refusal Ngap::handle(UeContext& ue, DownlinkNasTransport& message) {
  if (!message.radio_capability.empty()) ue.amf_capability = std::move(message.radio_capability);
  tell(ue.key, std::move(message.request));
  // Otherwise it follows when RRC has it (8.6.2.2).
  if (message.radio_capability_wanted && !ue.ue_capability.empty()) {
    send(ue, UeRadioCapabilityInfoIndication{ue.ids(), ue.ue_capability});
  }
  return std::nullopt;
}

Ngap::Refusal Ngap::handle(UeContext& ue, InitialContextSetupRequest& message) {
  if (ue.context || ue.release) return kIncompatible;
  ContextSetupRequest& request = message.request;
  // From now on RRC has it, and may get a newer one from the UE.
  Bytes stored = std::exchange(ue.amf_capability, {});
  if (request.radio_capability.empty()) request.radio_capability = std::move(stored);
  ue.context = true;
  Request& pending = ue.requests[Procedure::InitialContextSetup].emplace_back();
  pending.findings = std::move(message.findings);
  pending.sessions = ids_of(request.sessions);
  tell(ue.key, std::move(request));
  return std::nullopt;
}

Ngap::Refusal Ngap::handle(UeContext& ue, UeContextReleaseCommand& message) {
  if (ue.release) return kIncompatible;
  ue.release = std::move(message.findings);
  ue.release_answer.stop();
  tell(ue.key, ContextReleaseCommand{message.cause});
  return std::nullopt;
}

Ngap::Refusal Ngap::handle(UeContext& ue, UeContextModificationRequest& message) {
  if (!has_context(ue)) return kIncompatible;
  if (const auto id = message.new_amf_ue_id) {
    const UeContext* const owner =
        find_connected([&](const UeContext& other) { return other.amf == id; });
    if (owner != nullptr && owner != &ue) return cause_of(ProtocolCause::SemanticError);
    ue.amf = id;
  }
  ue.requests[Procedure::UeContextModification].emplace_back().findings =
      std::move(message.findings);
  tell(ue.key, message.request);
  return std::nullopt;
}

Ngap::Refusal Ngap::handle(UeContext& ue, PduSessionResourceSetupRequest& message) {
  if (!has_context(ue)) return kIncompatible;
  SessionSetupRequest& request = message.request;
  if (request.sessions.empty()) {
    // decode() has refused all of them. The rest is for the UE all the same (8.2.1.2).
    if (!request.nas.empty() || request.ue_ambr) {
      tell(ue.key, DownlinkNas{std::move(request.nas), request.ue_ambr});
    }
    answer_in_turn(
        ue, Procedure::PduSessionResourceSetup,
        PduSessionResourceSetupResponse{ue.ids(), {}, location(ue), std::move(message.findings)});
    return std::nullopt;
  }
  ue.requests[Procedure::PduSessionResourceSetup].emplace_back().findings =
      std::move(message.findings);
  tell(ue.key, std::move(request));
  return std::nullopt;
}

Ngap::Refusal Ngap::handle(UeContext& ue, PduSessionResourceReleaseCommand& message) {
  if (!has_context(ue)) return kIncompatible;
  Request& pending = ue.requests[Procedure::PduSessionResourceRelease].emplace_back();
  pending.findings = std::move(message.findings);
  pending.sessions = ids_of(message.request.sessions);
  tell(ue.key, std::move(message.request));
  return std::nullopt;
}

Ngap::Refusal Ngap::handle(UeContext& ue, PduSessionResourceModifyRequest& message) {
  if (!has_context(ue)) return kIncompatible;
  // No reason to refuse the session: the gNB needs its S-NSSAI only when it sets it up.
  for (const auto& [session, slice] : message.slices) {
    GSTACK_LOG(ngap, info, "ran_ue_id={} session={} new S-NSSAI sst={} sd={}", ue.ran, session,
               slice.sst, slice.has_sd ? static_cast<int64_t>(slice.sd) : int64_t{-1});
  }

  std::vector<SessionModify>& sessions = message.request.sessions;
  Request pending;
  pending.findings = std::move(message.findings);
  pending.without_qos = std::move(message.flows_without_qos);
  const auto only_names_flows = [&](const SessionModify& session) {
    return !session.ambr && !session.ul && !session.security && session.add_or_modify.empty() &&
           session.release.empty() &&
           std::any_of(pending.without_qos.begin(), pending.without_qos.end(),
                       [&](const auto& flow) { return flow.first == session.id; });
  };
  // A session fails if nothing that was asked for it can be done; its NAS message is not for the
  // UE then (8.2.3.2). An unknown session is for RRC to refuse.
  const auto is_impossible = [&](const SessionModify& session) {
    const auto known = ue.sessions.find(session.id);
    return known != ue.sessions.end() && only_names_flows(session) &&
           std::none_of(pending.without_qos.begin(), pending.without_qos.end(),
                        [&](const auto& flow) {
                          return flow.first == session.id && known->second.contains(flow.second);
                        });
  };
  // What RRC has not answered yet may still change the flows.
  const bool settled = !ue.waits_for(Procedure::PduSessionResourceSetup) &&
                       !ue.waits_for(Procedure::PduSessionResourceModify) &&
                       !ue.waits_for(Procedure::PduSessionResourceRelease);
  std::erase_if(sessions, [&](const SessionModify& session) {
    if (!settled || !is_impossible(session)) return false;
    pending.findings.sessions.push_back(
        {session.id, cause_of(RadioNetworkCause::UnknownQosFlowId), {}});
    return true;
  });
  if (sessions.empty()) {
    answer_in_turn(
        ue, Procedure::PduSessionResourceModify,
        PduSessionResourceModifyResponse{ue.ids(), {}, location(ue), std::move(pending.findings)});
    return std::nullopt;
  }
  for (const SessionModify& session : sessions) {
    if (only_names_flows(session)) pending.unchanged.push_back(session.id);
    for (const QosFlowCause& flow : session.release) {
      pending.released.emplace_back(session.id, flow.qfi);
    }
  }
  ue.requests[Procedure::PduSessionResourceModify].push_back(std::move(pending));
  tell(ue.key, std::move(message.request));
  return std::nullopt;
}

Ngap::Refusal Ngap::handle(UeContext& ue, UeRadioCapabilityCheckRequest& message) {
  // Also without a UE context: the request may be the first message of the AMF (8.14.2.2).
  if (ue.release) return kIncompatible;
  CapabilityCheckRequest& request = message.request;
  if (request.radio_capability.empty()) request.radio_capability = ue.amf_capability;
  ue.requests[Procedure::UeRadioCapabilityCheck].emplace_back().findings =
      std::move(message.findings);
  tell(ue.key, std::move(request));
  return std::nullopt;
}

}  // namespace gstack::ran::ngap
