#pragma once

#include <chrono>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <vector>

#include "common/time/timer_wheel.h"
#include "core/amf/api.h"
#include "core/nas/qos.h"
#include "core/smf/api.h"
#include "core/smf/session/state_machine.h"
#include "core/upf/api.h"

namespace gstack::core::smf {

// Contents of one network-requested modification (TS 24.501 V17.18.1 6.3.2, TS 23.502 V17.15.0
// 4.3.3.2). SessionManager::modify() sends both parts together and waits for both answers.
struct Modification {
  // PDU SESSION MODIFICATION COMMAND; all empty: only the gNB is asked
  std::vector<nas::QosRule> rules;
  std::vector<nas::QosFlowDescription> flow_descriptions;
  Bytes pco;  // nas::Pco::contents
  // N2. While the user plane is closed a new flow goes to the gNB with the setup request.
  std::vector<QosFlow> add_or_modify;
  FailedList release;
  // defer: an idle UE is not paged, the AMF keeps the command until it connects (core-network.md
  // 8.2). Without add_or_modify.
  OnIdle on_idle = OnIdle::page;
};
using ModificationId = Id<struct ModificationTag, uint32_t>;

enum class ModificationOutcome : uint8_t {
  completed,
  refused_by_ue,
  refused_by_gnb,  // the UE did not get the command
  not_delivered,   // the UE did not get the command or did not answer the paging
  timeout,         // T3591 expired five times: it is unknown what the UE did
  interrupted      // the connection is gone; on_user_plane() follows, then try again
};

// TS 24.501 V17.18.1 6.3.2.5 a, 6.3.3.5 a: four repetitions, the end with the fifth expiry
inline constexpr uint8_t kLastExpiry = 5;

// The answers that are missing before a command in progress is done.
enum class GnbAnswer : uint8_t { none, setup, modify, release };

// PDU SESSION MODIFICATION COMMAND or RELEASE COMMAND in progress
struct Procedure {
  ModificationId id;
  uint8_t pti = 0;  // 0: requested by the network
  Bytes command;    // empty: the UE is not asked
  bool ue_answer_missing = false;
  GnbAnswer gnb_answer_missing = GnbAnswer::none;
  bool paged = false;  // the AMF keeps the command until the UE answers the paging
  uint8_t expiries = 0;
  TimerWheel::Handle timer;
  Modification modification;  // of a RELEASE COMMAND: empty
  // Deferred commands whose contents this one repeats: its answer ends them, too.
  std::vector<ModificationId> joined;
};

// A command that the AMF keeps, or that the UE got without an answer so far
struct DeferredCommand {
  ModificationId id;
  Modification modification;  // with the contents of the older deferred commands
  std::vector<ModificationId> joined;
  bool sent = false;  // on a connection that has ended: no answer will come
};

struct Session {
  SmContextRef ref;
  PduSessionKey key;
  SNssai snssai;
  std::string dnn;  // as configured
  uint8_t dnn_index = 0;
  bool ims = false;  // the IMS DNN
  Ipv4 ue_ip;
  BitRates session_ambr;
  UpSecurity security;
  IntegrityRates max_integrity;
  std::vector<QosFlow> flows;  // the default flow first

  // From the PDU SESSION ESTABLISHMENT REQUEST
  uint16_t max_packet_filters = 16;
  bool pcscf_requested = false;
  bool pcscf_reselection = false;  // selects the P-CSCF restoration (core-network.md 7.4)
  bool ims_signalling = false;
  uint8_t establishment_pti = 0;
  bool establishment_pti_reused = false;  // for another request of the UE

  SmState state = SmState::inactive;
  TunnelState tunnel = TunnelState::closed;
  bool has_resources = false;  // UE address, UPF session, record in the PCF
  UpSessionId up_id;
  GtpTunnel cn;  // UL
  std::optional<Procedure> procedure;
  std::deque<DeferredCommand> deferred;  // oldest first
  // What the modifications that ended before the answer of the gNB took away, oldest first
  std::deque<FailedList> late_gnb_answers;

  bool data_waiting = false;           // the UPF has reported a packet of its buffer
  std::chrono::seconds setup_wait{0};  // the last one; 0: the gNB has not refused since a success
  TimerWheel::Handle setup_timer;      // in TunnelState::refused
};

// Why the user plane changed.
enum class UpChange : uint8_t {
  opened,
  closed,          // GBR flows stay and are set up again with the next activation
  closed_gbr_lost  // GBR flows end (core-network.md 7.4); on_flows_lost() named those there were
};

// The part of the SMF that owns the dynamic QoS flows (smf/qos_flow). Every call comes from the
// EventQueue, so it may use the SessionManager; the session may be gone by then.
class SessionObserver {
 public:
  virtual ~SessionObserver() = default;
  // N2 part of a modification, before its end; at least one flow was accepted or released.
  virtual void on_flows_answered(SmContextRef, ModificationId, const FlowList& accepted,
                                 const FailedList& failed) = 0;
  // Once for every modify() that returned an identifier, unless the session was released before.
  // Deferred modifications without an answer end together with the next command, with its outcome.
  // Session::flows has lost the flows that the gNB released, whatever the outcome is.
  virtual void on_modification_finished(SmContextRef, ModificationId, ModificationOutcome) = 0;
  // Flows of the session that the gNB released or that ended with the connection. They are not in
  // Session::flows any more; the UPF and the UE still have them.
  virtual void on_flows_lost(SmContextRef, const std::vector<Qfi>&) = 0;
  virtual void on_user_plane(SmContextRef, UpChange) = 0;
  // The address and the UPF session are gone and the PCF knows it. `cause`: the AMF released the
  // context; empty: the UE or the SMF released the session.
  virtual void on_session_released(SmContextRef, const PduSessionKey&, bool ims,
                                   std::optional<SmReleaseCause> cause) = 0;
};

}  // namespace gstack::core::smf
