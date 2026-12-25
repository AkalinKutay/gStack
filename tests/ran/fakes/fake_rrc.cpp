#include "tests/ran/fakes/fake_rrc.h"

#include <algorithm>
#include <type_traits>
#include <utility>
#include <variant>

namespace gstack::ran::fakes {
namespace {

NgapCause cause(RadioNetworkCause value) {
  return {.group = NgapCause::Group::RadioNetwork, .value = static_cast<uint8_t>(value)};
}

SessionResult failed(PduSessionId id, RadioNetworkCause why) {
  SessionResult result{};
  result.id = id;
  result.cause = cause(why);
  return result;
}

template <class T>
bool named_twice(const std::vector<T>& sessions, PduSessionId id) {
  return std::count_if(sessions.begin(), sessions.end(),
                       [&](const T& session) { return session.id == id; }) > 1;
}

}  // namespace

bool FakeRrc::knows(UeKey key) const noexcept {
  const auto it = ues_.find(key.index);
  return it != ues_.end() && it->second.initial.ue == key;
}

const FakeRrc::Ue& FakeRrc::ue(UeKey key) const {
  GSTACK_ASSERT(knows(key) && "RRC does not know this UE");
  return ues_.at(key.index);
}

// --- Towards NGAP -----------------------------------------------------------------------------

void FakeRrc::call(const std::function<void(INgap&)>& f) {
  GSTACK_ASSERT(ngap_ != nullptr && "test: set_ngap() first");
  const Entered entered(in_ngap_, "INgap");
  f(*ngap_);
}

void FakeRrc::attach(const InitialUeInfo& info) {
  GSTACK_ASSERT(!ues_.contains(info.ue.index) && "test: the UE index is in use");
  ues_[info.ue.index].initial = info;
  call([&](INgap& ngap) { ngap.initial_ue(info); });
}

std::vector<SessionResult> FakeRrc::set_up(Ue& ue, const std::vector<SessionSetup>& sessions) {
  std::vector<SessionResult> results;
  for (const SessionSetup& session : sessions) {
    if (ue.sessions.contains(session.id) || named_twice(sessions, session.id)) {
      results.push_back(failed(session.id, RadioNetworkCause::MultiplePduSessionIdInstances));
      continue;
    }
    SessionResult result{};
    result.id = session.id;
    result.ok = true;
    result.dl = {.peer = {.bytes = {127, 0, 0, 2}, .len = 4}, .teid = next_teid_++};
    for (const QosFlowSetup& flow : session.flows) {
      result.flows.push_back(flow.qfi);
      ue.sessions[session.id].insert(flow.qfi);
    }
    results.push_back(std::move(result));
  }
  return results;
}

std::vector<SessionResult> FakeRrc::modify(Ue& ue, const std::vector<SessionModify>& sessions) {
  std::vector<SessionResult> results;
  for (const SessionModify& session : sessions) {
    const auto known = ue.sessions.find(session.id);
    if (known == ue.sessions.end()) {
      results.push_back(failed(session.id, RadioNetworkCause::UnknownPduSessionId));
      continue;
    }
    if (named_twice(sessions, session.id)) {
      results.push_back(failed(session.id, RadioNetworkCause::MultiplePduSessionIdInstances));
      continue;
    }
    SessionResult result{};
    result.id = session.id;
    result.ok = true;
    for (const QosFlowSetup& flow : session.add_or_modify) {
      result.flows.push_back(flow.qfi);
      known->second.insert(flow.qfi);
    }
    for (const QosFlowCause& flow : session.release) {
      known->second.erase(flow.qfi);
    }
    results.push_back(std::move(result));
  }
  return results;
}

void FakeRrc::release(UeKey key) {
  const std::vector<PduSessionId> sessions = ids_of(ue(key).sessions);
  ues_.erase(key.index);
  std::erase_if(requests_, [&](const NgapToRrc& request) { return request.ue == key; });
  call([&](INgap& ngap) { ngap.context_released(key, sessions); });
}

std::deque<NgapToRrc>::iterator FakeRrc::next_request() {
  return std::find_if(requests_.begin(), requests_.end(), [&](const NgapToRrc& request) {
    return !knows(request.ue) || !ue(request.ue).failed_us ||
           std::holds_alternative<ContextReleaseCommand>(request.msg);
  });
}

void FakeRrc::answer_all() {
  while (next_request() != requests_.end()) {
    answer_next();
  }
}

void FakeRrc::answer_next() {
  const auto next = next_request();
  GSTACK_ASSERT(next != requests_.end() && "test: no request can be answered");
  const NgapToRrc request = std::move(*next);
  requests_.erase(next);
  std::visit(
      [&](const auto& msg) {
        using T = std::decay_t<decltype(msg)>;
        const UeKey key = request.ue;
        if constexpr (std::is_same_v<T, ContextSetupRequest>) {
          const ContextSetupResult result{.ue = key,
                                          .ok = true,
                                          .cause = {},
                                          .sessions = set_up(ues_.at(key.index), msg.sessions)};
          call([&](INgap& ngap) { ngap.context_setup_result(result); });
        } else if constexpr (std::is_same_v<T, ContextModificationRequest>) {
          call([&](INgap& ngap) {
            ngap.context_modification_result({.ue = key, .ok = true, .cause = {}});
          });
        } else if constexpr (std::is_same_v<T, ContextReleaseCommand>) {
          release(key);
        } else if constexpr (std::is_same_v<T, SessionSetupRequest>) {
          const SessionSetupResult result{.ue = key,
                                          .sessions = set_up(ues_.at(key.index), msg.sessions)};
          call([&](INgap& ngap) { ngap.session_setup_result(result); });
        } else if constexpr (std::is_same_v<T, SessionModifyRequest>) {
          const SessionModifyResult result{.ue = key,
                                           .sessions = modify(ues_.at(key.index), msg.sessions)};
          call([&](INgap& ngap) { ngap.session_modify_result(result); });
        } else if constexpr (std::is_same_v<T, SessionReleaseCommand>) {
          SessionReleaseResult result{.ue = key, .sessions = {}};
          for (const SessionRelease& session : msg.sessions) {
            if (ues_.at(key.index).sessions.erase(session.id) == 1) {
              result.sessions.push_back(session.id);
            }
          }
          call([&](INgap& ngap) { ngap.session_release_result(result); });
        } else if constexpr (std::is_same_v<T, CapabilityCheckRequest>) {
          call([&](INgap& ngap) { ngap.capability_check_result(key, true); });
        } else if constexpr (std::is_same_v<T, ResetUes>) {
          std::vector<UeKey> ues = msg.ues;
          if (msg.all) {
            for (const auto& [index, known] : ues_) {
              ues.push_back(known.initial.ue);
            }
          }
          for (const UeKey gone : ues) {
            release(gone);
          }
        } else if constexpr (std::is_same_v<T, AmfLost>) {
          while (msg.release_all && !ues_.empty()) {
            release(ues_.begin()->second.initial.ue);
          }
        }
      },
      request.msg);
}

// --- From NGAP --------------------------------------------------------------------------------

void FakeRrc::on_ngap(const NgapToRrc& message) {
  ran_.record("Rrc.on_ngap");
  GSTACK_ASSERT(!in_ngap_ && "on_ngap() from inside a call to INgap");
  std::visit(
      [&](const auto& msg) {
        using T = std::decay_t<decltype(msg)>;
        constexpr bool kNotice = std::is_same_v<T, AmfAvailable> || std::is_same_v<T, Overload> ||
                                 std::is_same_v<T, PagingRequest>;
        constexpr bool kOfCell =
            kNotice || std::is_same_v<T, AmfLost> || std::is_same_v<T, ResetUes>;
        if constexpr (kOfCell) {
          GSTACK_ASSERT(message.ue == kNoUe && "a message without a UE carries kNoUe");
        } else {
          GSTACK_ASSERT(knows(message.ue) && "message for a UE that RRC does not know");
        }
        if constexpr (std::is_same_v<T, ResetUes>) {
          GSTACK_ASSERT((!msg.all || msg.ues.empty()) && "a reset of everything names no UE");
          GSTACK_ASSERT(
              std::all_of(msg.ues.begin(), msg.ues.end(), [&](UeKey ue) { return knows(ue); }) &&
              "reset of a UE that RRC does not know");
        }
        if constexpr (!kNotice && !std::is_same_v<T, DownlinkNas>) {
          requests_.push_back(message);
        }
      },
      message.msg);
  from_ngap.push_back(message);
}

// --- From the other threads -------------------------------------------------------------------

void FakeRrc::on_l2(const L2Event& event) {
  ran_.record("Rrc.on_l2");
  if (event.type == L2Event::Type::UlCcch) {
    GSTACK_ASSERT(event.ue == kNoUe && "UlCcch has no UE yet");
    const BufferPtr message = BufferPtr::adopt(event.ul_ccch.sdu);
    GSTACK_ASSERT(message && "UlCcch without a message");
    ul_ccch.push_back(copy_of(message.bytes()));
  }
  if (knows(event.ue)) {
    std::optional<uint64_t>& failed_us = ues_.at(event.ue.index).failed_us;
    if (event.type == L2Event::Type::RadioLinkFailure) {
      GSTACK_ASSERT(!failed_us && "RadioLinkFailure twice");
      failed_us = now_us_.value_or(0);
    } else if (event.type == L2Event::Type::RadioLinkRecovered) {
      GSTACK_ASSERT(failed_us && "RadioLinkRecovered without a failure");
      failed_us.reset();
    }
  }
  l2_events.push_back(event);
}

void FakeRrc::on_ul_srb(const RlcRxSdu& sdu) {
  ran_.record("Rrc.on_ul_srb");
  const BufferPtr data = BufferPtr::adopt(sdu.sdu);
  GSTACK_ASSERT(sdu.barrier != static_cast<bool>(data) && "a barrier has no data, an SDU has");
  ul_srb.push_back({.bearer = sdu.bearer,
                    .barrier = sdu.barrier,
                    .bytes = data ? copy_of(data.bytes()) : std::vector<uint8_t>{}});
}

void FakeRrc::on_up(const UpEvent& event) {
  ran_.record("Rrc.on_up");
  up_events.push_back(event);
}

void FakeRrc::tick(uint64_t now_us) {
  ran_.record("Rrc.tick");
  GSTACK_ASSERT((!now_us_ || now_us >= *now_us_) && "the time runs backwards");
  now_us_ = now_us;
  for (auto& [index, ue] : ues_) {
    constexpr uint64_t kHeldUs = 5'000'000;
    if (ue.failed_us && now_us - *ue.failed_us >= kHeldUs && !ue.release_requested) {
      ue.release_requested = true;
      const UeKey key = ue.initial.ue;
      const std::vector<PduSessionId> active = ids_of(ue.sessions);
      call([&](INgap& ngap) {
        ngap.request_release(key, cause(RadioNetworkCause::RadioConnectionWithUeLost), active);
      });
    }
  }
}

void FakeRrc::set_radio(bool available) {
  ran_.record("Rrc.set_radio");
  radio.push_back(available);
}

void FakeRrc::set_admission(bool allowed) {
  ran_.record("Rrc.set_admission");
  admission.push_back(allowed);
}

void FakeRrc::on_srb_sdu(UeKey ue, Lcid lcid, const BufferView& message) {
  ran_.record("Rrc.on_srb_sdu");
  srb_sdus.push_back({.ue = ue, .lcid = lcid, .bytes = copy_of(message.bytes())});
  if (on_srb) {
    on_srb(ue, lcid, message.bytes());
  }
}

void FakeRrc::on_srb_integrity_failure(UeKey ue, Lcid lcid) {
  ran_.record("Rrc.on_srb_integrity_failure");
  srb_integrity_failures.emplace_back(ue, lcid);
}

void FakeRrc::on_srb_stuck(UeKey ue, Lcid lcid) {
  ran_.record("Rrc.on_srb_stuck");
  srbs_stuck.emplace_back(ue, lcid);
}

}  // namespace gstack::ran::fakes
