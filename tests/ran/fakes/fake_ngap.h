#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "ran/api/interfaces.h"
#include "tests/ran/fakes/fake_ran.h"

namespace gstack::ran::fakes {

// PDU sessions with their QoS flows.
using Sessions = std::map<PduSessionId, std::set<Qfi>>;
std::vector<PduSessionId> ids_of(const Sessions& sessions);

// NGAP and the AMF behind it, for tests of RRC. It holds RRC to the procedures of TS 38.413: every
// request gets exactly one result that covers all sessions and flows in it, results of one kind
// come in the order of the requests, and nothing is reported for a UE or a session that NGAP does
// not know. Requests may overlap; RRC has to queue them (ran-protocols.md 6.6).
class FakeNgap final : public INgap {
 public:
  struct Ue {
    InitialUeInfo initial;
    Sessions sessions;  // as reported by RRC
    bool context_setup = false, release_requested = false, release_commanded = false;
    // Requests without a result
    std::deque<ContextSetupRequest> context_setups;
    std::deque<SessionSetupRequest> session_setups;
    std::deque<SessionModifyRequest> session_modifies;
    std::deque<SessionReleaseCommand> session_releases;
    size_t context_modifications = 0, capability_checks = 0;
  };
  struct Nas {
    UeKey ue;
    Bytes nas;
  };
  struct Released {
    UeKey ue;
    std::vector<PduSessionId> sessions;
    bool commanded;  // answers a ContextReleaseCommand
  };
  struct ReleaseRequest {
    UeKey ue;
    NgapCause cause;
  };

  explicit FakeNgap(FakeRan& ran) : ran_(ran) {}
  void set_rrc(IRrc* rrc) noexcept { rrc_ = rrc; }

  // The AMF sends a message.
  void deliver(const NgapToRrc& message);

  bool knows(UeKey ue) const noexcept;
  const Ue& ue(UeKey ue) const;
  size_t ue_count() const noexcept { return ues_.size(); }
  // Requests to this UE without a result.
  size_t open_requests(UeKey ue) const;

  std::vector<Nas> uplink, not_delivered;
  std::vector<Nas> capabilities;
  std::vector<std::pair<UeKey, bool>> capability_checks;
  std::vector<ContextSetupResult> context_setups;
  std::vector<ContextModificationResult> context_modifications;
  std::vector<SessionSetupResult> session_setups;
  std::vector<SessionModifyResult> session_modifies;
  std::vector<SessionReleaseResult> session_releases;
  std::vector<SessionNotify> notifications;
  std::vector<ReleaseRequest> release_requests;
  std::vector<Released> released;

  void initial_ue(const InitialUeInfo& info) override;
  void uplink_nas(UeKey ue, std::span<const uint8_t> nas) override;
  void nas_not_delivered(UeKey ue, std::span<const uint8_t> nas, NgapCause cause) override;
  void radio_capability(UeKey ue, std::span<const uint8_t> container) override;
  void capability_check_result(UeKey ue, bool ims_voice_supported) override;
  void context_setup_result(const ContextSetupResult& result) override;
  void context_modification_result(const ContextModificationResult& result) override;
  void session_setup_result(const SessionSetupResult& result) override;
  void session_modify_result(const SessionModifyResult& result) override;
  void session_release_result(const SessionReleaseResult& result) override;
  void session_notify(const SessionNotify& notify) override;
  void request_release(UeKey ue, NgapCause cause, std::span<const PduSessionId> active) override;
  void context_released(UeKey ue, std::span<const PduSessionId> sessions) override;

 private:
  Ue& enter(const char* method, UeKey ue);
  void take_setup(Ue& ue, const std::vector<SessionSetup>& requested,
                  const std::vector<SessionResult>& results);
  void check_tunnel(const GtpTunnel& dl) const;

  FakeRan& ran_;
  IRrc* rrc_ = nullptr;
  std::map<UeIndex, Ue> ues_;
  std::map<std::pair<UeIndex, PduSessionId>, uint32_t> dl_teids_;
};

}  // namespace gstack::ran::fakes
