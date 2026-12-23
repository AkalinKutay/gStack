#include "tests/core/fakes/fake_amf.h"

#include <algorithm>
#include <utility>

namespace gstack::core::fakes {

FakeAmfN1N2::Session* FakeAmfN1N2::find(const PduSessionKey& key) {
  const auto it = std::find_if(sessions_.begin(), sessions_.end(),
                               [&](const Session& session) { return session.key == key; });
  return it == sessions_.end() ? nullptr : &*it;
}

FakeAmfN1N2::Ue FakeAmfN1N2::ue(const Supi& supi) const {
  const auto it = ues_.find(supi.imsi);
  return it == ues_.end() ? Ue::connected : it->second;
}

void FakeAmfN1N2::attach(const PduSessionKey& key, SmContextRef ref) {
  std::erase_if(sessions_, [&](const Session& session) { return session.key == key; });
  sessions_.push_back({key, ref, {}, false, false});
}

N1N2Status FakeAmfN1N2::n1n2_transfer(N1N2Message message) {
  core_.record("AmfN1N2.n1n2_transfer");
  GSTACK_ASSERT((message.n1 || message.n2) && "nothing to transfer");
  GSTACK_ASSERT((message.on_idle == OnIdle::page || message.n1) && "only N1 can be deferred");
  Session* session = find(message.key);
  GSTACK_ASSERT(session != nullptr && "the AMF does not know the session; attach() it");
  const Ue state = ue(message.key.supi);
  N1N2Status status = N1N2Status::sent;
  if (state != Ue::connected) {
    if (message.on_idle == OnIdle::defer) {
      status = N1N2Status::deferred;
    } else if (state == Ue::idle) {
      status = N1N2Status::paging;
      session->paged = true;
      session->n2_wanted = session->n2_wanted || message.n2.has_value();
    } else {
      status = N1N2Status::not_reachable;
    }
    if (message.n1 && status != N1N2Status::not_reachable) {
      session->kept.push_back({*message.n1, message.on_idle});
    }
  }
  transfer_calls.push_back({std::move(message), status});
  return status;
}

void FakeAmfN1N2::sm_context_released(SmContextRef ref) {
  core_.record_event("AmfN1N2.sm_context_released");
  released_calls.push_back(ref);
  std::erase_if(sessions_, [&](const Session& session) { return session.ref == ref; });
}

std::vector<FakeAmfN1N2::Delivery> FakeAmfN1N2::connect_ue(const Supi& supi, Smf& smf) {
  GSTACK_ASSERT(ue(supi) != Ue::connected && "the UE is connected already");
  set_ue(supi, Ue::connected);
  const FakeCore::DirectCall direct(core_);
  std::vector<Delivery> deliveries;
  // Taken out first: update_sm_context() may change the sessions.
  std::vector<Session> waiting;
  for (Session& session : sessions_) {
    if (session.key.supi == supi && (session.n2_wanted || !session.kept.empty())) {
      waiting.push_back(session);
      session = {session.key, session.ref, {}, false, false};
    }
  }
  for (Session& session : waiting) {
    Delivery delivery{session.key, {}, std::nullopt};
    for (KeptN1& kept : session.kept) {
      delivery.n1.push_back(std::move(kept.message));
    }
    if (session.n2_wanted) {
      UpdateSmContext update;
      update.up = UpAction::activate;
      delivery.response = smf.update_sm_context(session.ref, update);
      if (delivery.response->released) {
        delivery.n1.clear();
        std::erase_if(sessions_, [&](const Session& s) { return s.ref == session.ref; });
      }
    }
    deliveries.push_back(std::move(delivery));
  }
  return deliveries;
}

void FakeAmfN1N2::fail_paging(const Supi& supi, Smf& smf) {
  for (Session& session : sessions_) {
    if (session.key.supi == supi && session.paged) {
      std::erase_if(session.kept, [](const KeptN1& k) { return k.on_idle == OnIdle::page; });
      session.paged = false;
      session.n2_wanted = false;
      core_.post(
          [&smf, ref = session.ref] { smf.n1n2_failed(ref, N1N2Failure::paging_no_response); });
    }
  }
}

void FakeAmfN1N2::fail_nas_delivery(const PduSessionKey& key, Smf& smf) {
  const Session* session = find(key);
  GSTACK_ASSERT(session != nullptr && "the AMF does not know the session; attach() it");
  core_.post([&smf, ref = session->ref] { smf.n1n2_failed(ref, N1N2Failure::nas_not_delivered); });
}

}  // namespace gstack::core::fakes
