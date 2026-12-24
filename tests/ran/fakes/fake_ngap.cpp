#include "tests/ran/fakes/fake_ngap.h"

#include <algorithm>
#include <type_traits>

namespace gstack::ran::fakes {
namespace {

template <class T>
T take_front(std::deque<T>& requests) {
  GSTACK_ASSERT(!requests.empty() && "a result without a request");
  T request = std::move(requests.front());
  requests.pop_front();
  return request;
}

void take_one(size_t& requests) {
  GSTACK_ASSERT(requests > 0 && "a result without a request");
  --requests;
}

// Every flow of the request is in exactly one of the two lists, and nothing else is.
std::set<Qfi> check_flows(const std::vector<QosFlowSetup>& requested, const SessionResult& result) {
  std::multiset<Qfi> asked, answered;
  for (const QosFlowSetup& flow : requested) {
    asked.insert(flow.qfi);
  }
  std::set<Qfi> accepted;
  for (const Qfi qfi : result.flows) {
    answered.insert(qfi);
    accepted.insert(qfi);
  }
  for (const QosFlowCause& flow : result.failed) {
    answered.insert(flow.qfi);
  }
  GSTACK_ASSERT(asked == answered && "the result does not cover every requested flow once");
  return accepted;
}

template <class Requested>
void check_ids(const std::vector<Requested>& requested, const std::vector<SessionResult>& results) {
  std::multiset<PduSessionId> asked, answered;
  for (const Requested& session : requested) {
    asked.insert(session.id);
  }
  for (const SessionResult& result : results) {
    answered.insert(result.id);
  }
  GSTACK_ASSERT(asked == answered && "the result does not cover every requested session once");
}

bool same_sessions(std::span<const PduSessionId> ids, const Sessions& sessions) {
  return ids.size() == sessions.size() && std::all_of(ids.begin(), ids.end(), [&](PduSessionId id) {
           return sessions.contains(id);
         });
}

}  // namespace

std::vector<PduSessionId> ids_of(const Sessions& sessions) {
  std::vector<PduSessionId> ids;
  for (const auto& [id, flows] : sessions) {
    ids.push_back(id);
  }
  return ids;
}

bool FakeNgap::knows(UeKey key) const noexcept {
  const auto it = ues_.find(key.index);
  return it != ues_.end() && it->second.initial.ue == key;
}

const FakeNgap::Ue& FakeNgap::ue(UeKey key) const {
  GSTACK_ASSERT(knows(key) && "NGAP does not know this UE");
  return ues_.at(key.index);
}

size_t FakeNgap::open_requests(UeKey key) const {
  const Ue& known = ue(key);
  return known.context_setups.size() + known.session_setups.size() + known.session_modifies.size() +
         known.session_releases.size() + known.context_modifications + known.capability_checks +
         (known.release_commanded ? 1 : 0);
}

FakeNgap::Ue& FakeNgap::enter(const char* method, UeKey key) {
  ran_.record(std::string("Ngap.") + method);
  GSTACK_ASSERT(knows(key) && "NGAP does not know this UE");
  return ues_.at(key.index);
}

// --- From the AMF -----------------------------------------------------------------------------

void FakeNgap::deliver(const NgapToRrc& message) {
  GSTACK_ASSERT(rrc_ != nullptr && "test: set_rrc() first");
  std::visit(
      [&](const auto& msg) {
        using T = std::decay_t<decltype(msg)>;
        constexpr bool kOfCell = std::is_same_v<T, AmfAvailable> || std::is_same_v<T, AmfLost> ||
                                 std::is_same_v<T, Overload> || std::is_same_v<T, PagingRequest> ||
                                 std::is_same_v<T, ResetUes>;
        if constexpr (kOfCell) {
          GSTACK_ASSERT(message.ue == kNoUe && "test: this message has no UE");
        } else {
          GSTACK_ASSERT(knows(message.ue) && "test: the AMF does not know this UE");
          Ue& to = ues_.at(message.ue.index);
          if constexpr (std::is_same_v<T, ContextSetupRequest>) {
            GSTACK_ASSERT(!to.context_setup && "test: the UE has a context already");
            to.context_setup = true;
            to.context_setups.push_back(msg);
          } else if constexpr (std::is_same_v<T, ContextModificationRequest>) {
            ++to.context_modifications;
          } else if constexpr (std::is_same_v<T, ContextReleaseCommand>) {
            GSTACK_ASSERT(!to.release_commanded && "test: the UE is being released already");
            to.release_commanded = true;
          } else if constexpr (std::is_same_v<T, SessionSetupRequest>) {
            to.session_setups.push_back(msg);
          } else if constexpr (std::is_same_v<T, SessionModifyRequest>) {
            to.session_modifies.push_back(msg);
          } else if constexpr (std::is_same_v<T, SessionReleaseCommand>) {
            to.session_releases.push_back(msg);
          } else if constexpr (std::is_same_v<T, CapabilityCheckRequest>) {
            ++to.capability_checks;
          }
        }
      },
      message.msg);
  rrc_->on_ngap(message);
}

// --- From RRC ---------------------------------------------------------------------------------

void FakeNgap::initial_ue(const InitialUeInfo& info) {
  ran_.record("Ngap.initial_ue");
  GSTACK_ASSERT(info.ue != kNoUe && !info.nas.empty() && "a UE key and a NAS message are required");
  GSTACK_ASSERT(!ues_.contains(info.ue.index) &&
                "initial_ue() before context_released() for the last UE with this index");
  ues_[info.ue.index].initial = info;
}

void FakeNgap::uplink_nas(UeKey ue, std::span<const uint8_t> nas) {
  enter("uplink_nas", ue);
  GSTACK_ASSERT(!nas.empty() && "empty NAS message");
  uplink.push_back({ue, copy_of(nas)});
}

void FakeNgap::nas_not_delivered(UeKey ue, std::span<const uint8_t> nas, NgapCause) {
  enter("nas_not_delivered", ue);
  GSTACK_ASSERT(!nas.empty() && "empty NAS message");
  not_delivered.push_back({ue, copy_of(nas)});
}

void FakeNgap::radio_capability(UeKey ue, std::span<const uint8_t> container) {
  const Ue& from = enter("radio_capability", ue);
  // TS 33.501 V17.16.0 6.5.3
  GSTACK_ASSERT(from.context_setup && "the capability is asked for after AS security only");
  capabilities.push_back({ue, copy_of(container)});
}

void FakeNgap::capability_check_result(UeKey ue, bool ims_voice_supported) {
  take_one(enter("capability_check_result", ue).capability_checks);
  capability_checks.emplace_back(ue, ims_voice_supported);
}

void FakeNgap::check_tunnel(const GtpTunnel& dl) const {
  GSTACK_ASSERT((dl.peer.len == 4 || dl.peer.len == 16) && "no DL tunnel in a successful setup");
  GSTACK_ASSERT(std::none_of(dl_teids_.begin(), dl_teids_.end(),
                             [&](const auto& item) { return item.second == dl.teid; }) &&
                "the DL TEID belongs to another session");
}

void FakeNgap::take_setup(Ue& ue, const std::vector<SessionSetup>& requested,
                          const std::vector<SessionResult>& results) {
  check_ids(requested, results);
  for (const SessionSetup& session : requested) {
    const auto same_id = [&](const auto& other) { return other.id == session.id; };
    const SessionResult& result = *std::find_if(results.begin(), results.end(), same_id);
    if (!result.ok) {
      continue;
    }
    GSTACK_ASSERT(std::count_if(requested.begin(), requested.end(), same_id) == 1 &&
                  !ue.sessions.contains(session.id) && "success for a session that exists already");
    std::set<Qfi> flows = check_flows(session.flows, result);
    GSTACK_ASSERT(!flows.empty() && "a session without a flow has failed");
    check_tunnel(result.dl);
    dl_teids_[{ue.initial.ue.index, session.id}] = result.dl.teid;
    ue.sessions.emplace(session.id, std::move(flows));
  }
}

void FakeNgap::context_setup_result(const ContextSetupResult& result) {
  Ue& ue = enter("context_setup_result", result.ue);
  const ContextSetupRequest request = take_front(ue.context_setups);
  if (result.ok) {
    take_setup(ue, request.sessions, result.sessions);
  } else {
    GSTACK_ASSERT(std::none_of(result.sessions.begin(), result.sessions.end(),
                               [](const SessionResult& session) { return session.ok; }) &&
                  "a session was set up although the context was not");
  }
  context_setups.push_back(result);
}

void FakeNgap::context_modification_result(const ContextModificationResult& result) {
  take_one(enter("context_modification_result", result.ue).context_modifications);
  context_modifications.push_back(result);
}

void FakeNgap::session_setup_result(const SessionSetupResult& result) {
  Ue& ue = enter("session_setup_result", result.ue);
  take_setup(ue, take_front(ue.session_setups).sessions, result.sessions);
  session_setups.push_back(result);
}

void FakeNgap::session_modify_result(const SessionModifyResult& result) {
  Ue& ue = enter("session_modify_result", result.ue);
  const SessionModifyRequest request = take_front(ue.session_modifies);
  check_ids(request.sessions, result.sessions);
  for (const SessionModify& session : request.sessions) {
    const auto it =
        std::find_if(result.sessions.begin(), result.sessions.end(),
                     [&](const SessionResult& other) { return other.id == session.id; });
    if (!it->ok) {
      continue;
    }
    const auto known = ue.sessions.find(session.id);
    GSTACK_ASSERT(known != ue.sessions.end() && "success for a session that does not exist");
    known->second.merge(check_flows(session.add_or_modify, *it));
    for (const QosFlowCause& flow : session.release) {
      known->second.erase(flow.qfi);
    }
  }
  session_modifies.push_back(result);
}

void FakeNgap::session_release_result(const SessionReleaseResult& result) {
  Ue& ue = enter("session_release_result", result.ue);
  const SessionReleaseCommand request = take_front(ue.session_releases);
  const std::set<PduSessionId> answered(result.sessions.begin(), result.sessions.end());
  GSTACK_ASSERT(answered.size() == result.sessions.size() && "a session is in the result twice");
  std::set<PduSessionId> commanded;
  for (const SessionRelease& session : request.sessions) {
    commanded.insert(session.id);
    GSTACK_ASSERT((answered.contains(session.id) || !ue.sessions.contains(session.id)) &&
                  "a session of the command is missing in the result");
  }
  for (const PduSessionId id : answered) {
    GSTACK_ASSERT(commanded.contains(id) && "release of a session that was not asked for");
    ue.sessions.erase(id);
    dl_teids_.erase({result.ue.index, id});
  }
  session_releases.push_back(result);
}

void FakeNgap::session_notify(const SessionNotify& notify) {
  Ue& ue = enter("session_notify", notify.ue);
  const auto session = ue.sessions.find(notify.id);
  GSTACK_ASSERT(session != ue.sessions.end() && "notification for a session that does not exist");
  for (const auto& [qfi, fulfilled] : notify.flows) {
    GSTACK_ASSERT(session->second.contains(qfi) && "notification for a flow that does not exist");
  }
  for (const QosFlowCause& flow : notify.released) {
    GSTACK_ASSERT(session->second.erase(flow.qfi) == 1 &&
                  "notification for a flow that does not exist");
  }
  if (notify.session_released) {
    ue.sessions.erase(session);
    dl_teids_.erase({notify.ue.index, notify.id});
  }
  notifications.push_back(notify);
}

void FakeNgap::request_release(UeKey key, NgapCause cause, std::span<const PduSessionId> active) {
  Ue& ue = enter("request_release", key);
  GSTACK_ASSERT(!ue.release_requested && !ue.release_commanded && "release requested twice");
  GSTACK_ASSERT(same_sessions(active, ue.sessions) && "not the sessions that are active");
  ue.release_requested = true;
  release_requests.push_back({key, cause});
}

void FakeNgap::context_released(UeKey key, std::span<const PduSessionId> sessions) {
  const Ue& ue = enter("context_released", key);
  GSTACK_ASSERT(same_sessions(sessions, ue.sessions) && "not the sessions that were active");
  released.push_back({key, copy_of(sessions), ue.release_commanded});
  std::erase_if(dl_teids_, [&](const auto& item) { return item.first.first == key.index; });
  ues_.erase(key.index);
}

}  // namespace gstack::ran::fakes
