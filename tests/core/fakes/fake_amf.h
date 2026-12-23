#pragma once

#include <map>
#include <optional>
#include <string>
#include <vector>

#include "core/amf/api.h"
#include "tests/core/fakes/fake_core.h"

namespace gstack::core::fakes {

// AMF for tests of the SMF: connection state per UE and the outcome of paging.
class FakeAmfN1N2 final : public AmfN1N2 {
 public:
  enum class Ue { connected, idle, unreachable };
  struct TransferCall {
    N1N2Message message;
    N1N2Status status = N1N2Status::sent;
  };
  // What the AMF sends for one session when the UE is connected again.
  struct Delivery {
    PduSessionKey key;
    std::vector<Bytes> n1;               // the kept messages, in order
    std::optional<SmResponse> response;  // of the activation; empty: the session had N1 only
  };

  explicit FakeAmfN1N2(FakeCore& core) : core_(core) {}
  // UEs are connected unless set otherwise.
  void set_ue(const Supi& supi, Ue state) { ues_[supi.imsi] = state; }
  // As the real AMF, which keeps the SmContextRef of every session.
  void attach(const PduSessionKey& key, SmContextRef ref);
  // The UE sends a SERVICE REQUEST, as the answer to the paging or on its own.
  std::vector<Delivery> connect_ue(const Supi& supi, Smf& smf);
  // The UE did not answer and stays idle. The SMF learns it for every session that was paged for,
  // whose messages are dropped; deferred ones stay.
  void fail_paging(const Supi& supi, Smf& smf);
  // The last message with N1 for the session did not reach the UE.
  void fail_nas_delivery(const PduSessionKey& key, Smf& smf);

  N1N2Status n1n2_transfer(N1N2Message message) override;
  void sm_context_released(SmContextRef ref) override;

  std::vector<TransferCall> transfer_calls;
  std::vector<SmContextRef> released_calls;

 private:
  struct KeptN1 {
    Bytes message;
    OnIdle on_idle = OnIdle::page;
  };
  struct Session {
    PduSessionKey key;
    SmContextRef ref;
    std::vector<KeptN1> kept;
    bool paged = false;
    bool n2_wanted = false;
  };
  Session* find(const PduSessionKey& key);
  Ue ue(const Supi& supi) const;

  FakeCore& core_;
  std::map<std::string, Ue> ues_;
  std::vector<Session> sessions_;
};

}  // namespace gstack::core::fakes
