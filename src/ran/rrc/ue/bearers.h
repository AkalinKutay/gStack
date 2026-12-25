#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <vector>

#include "ran/api/config.h"
#include "ran/api/ngap.h"
#include "ran/api/types.h"
#include "ran/api/ue_config.h"
#include "ran/rrc/codec/messages.h"

// The PDU sessions of a UE and the DRBs that carry their QoS flows (ran-protocols.md 5, 6.7, 6.8).
namespace gstack::ran::rrc {

// NOLINTBEGIN(cppcoreguidelines-pro-type-member-init): whoever makes one fills in all of it.
struct Session {
  PduSessionId id;
  GtpTunnel ul;
  uint32_t dl_teid;
  std::optional<Ambr> ambr;
  bool cipher, integrity;                                 // of all its DRBs, fixed at the setup
  uint32_t max_integrity_kbps_ul, max_integrity_kbps_dl;  // 0: no limit
};
struct Drb {
  DrbConfig config;  // as the UE and ran-up have it
  RlcConfig rlc;
  // Of the flows together: the strictest values (2.4.1). A default DRB that has lost its flows
  // keeps this and its place in SDAP.
  FlowQos qos;
  uint16_t epoch;                   // since the setup or the last change of the key (9.5)
  std::vector<QosFlowSetup> flows;  // as NGAP knows them
};
// NOLINTEND(cppcoreguidelines-pro-type-member-init)

struct Bearers {
  std::vector<Session> sessions;
  std::vector<Drb> drbs;

  Session* find_session(PduSessionId id);
  const Session* find_session(PduSessionId id) const;
  Drb* find_drb(DrbId id);
  const Drb* find_drb(DrbId id) const;
  const Drb* find_flow(PduSessionId session, Qfi qfi) const;
  std::vector<PduSessionId> session_ids() const;
  bool has_gbr() const;
};

LogicalChannelConfig channel_of(const Drb& drb);
inline uint32_t bit_of(DrbId drb) { return uint32_t{1} << drb; }
inline constexpr DrbId kLastDrbId = 29;  // LCID 32 (6.8.6)

constexpr NgapCause radio_cause(RadioNetworkCause cause) {
  return {NgapCause::Group::RadioNetwork, static_cast<uint8_t>(cause)};
}

// What decides about sessions and flows besides the request.
struct BearerRules {
  const CellConfig& cell;
  IpAddress n3_address;
  UeCapabilities capabilities;
  SecurityAlgorithms security;
  bool header_compression;  // ran-up has a compressor for ROHC
  std::function<uint32_t(PduSessionId)> new_teid;
  // Whether the cell can carry the GBR flow besides the ones in `planned`, which has not got it yet
  // (or has it with its old rates).
  std::function<bool(const Bearers& planned, PduSessionId, const QosFlowSetup& flow)> admit;
};

// The bearers that a UE shall have, worked out from the ones it has. Nothing happens to the UE: the
// caller sends the difference. A new DRB gets the epoch 0.
class BearerPlan {
 public:
  // used_ids: identities that were in use under the present K_gNB, bit = DrbId (6.8.6).
  BearerPlan(Bearers held, uint32_t used_ids, const BearerRules& rules);

  // One result for each session, in the order of the request.
  std::vector<SessionResult> set_up(const std::vector<SessionSetup>& sessions);
  std::vector<SessionResult> modify(const std::vector<SessionModify>& sessions);
  // false: there is no such session.
  bool release(PduSessionId id);
  // Those of the flows that were there.
  std::vector<QosFlowCause> release_flows(PduSessionId id, const std::vector<QosFlowCause>& flows);
  // The same flows on a DRB with another identity. false: there is none, or 16 DRBs already.
  bool replace(DrbId id);

  const Bearers& bearers() const noexcept { return bearers_; }
  uint32_t used_ids() const noexcept { return used_ids_; }
  // A DRB could not be set up because every identity was used; after a change of the key there are
  // identities again.
  bool out_of_ids() const noexcept { return out_of_ids_; }

 private:
  using Failure = std::optional<NgapCause>;

  SessionResult set_up(const SessionSetup& request, bool repeated);
  SessionResult modify(const SessionModify& request, bool repeated);
  Failure protect(Session& session, const std::optional<SecurityPolicy>& policy) const;
  void add_flows(const Session& session, std::vector<QosFlowSetup> flows, SessionResult& result);
  Failure add_flow(const Session& session, const QosFlowSetup& flow);
  Failure change_flow(const Session& session, Drb& drb, const QosFlowSetup& flow);
  Failure check_rates(const Session& session, const QosFlowSetup& flow) const;
  Failure add_drb(const Session& session, const std::vector<QosFlowSetup>& flows, bool default_drb);
  std::optional<DrbId> take_id();
  Drb make_drb(DrbId id, const Session& session, const std::vector<QosFlowSetup>& flows,
               bool default_drb) const;
  void remove_flow(Drb& drb, Qfi qfi);

  Bearers bearers_;
  uint32_t used_ids_;
  const BearerRules& rules_;
  bool out_of_ids_ = false;
};

}  // namespace gstack::ran::rrc
