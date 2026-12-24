#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "common/time/timer_wheel.h"
#include "core/amf/api.h"
#include "core/nas/messages.h"
#include "core/pcf/api.h"
#include "core/smf/ip_pool/ipv4_pool.h"
#include "core/smf/session/config.h"
#include "core/smf/session/establishment.h"
#include "core/smf/session/session.h"
#include "core/udm/api.h"
#include "core/upf/api.h"

namespace gstack::core::smf {

// PDU sessions: 5GSM procedures, user plane and UE addresses (core-network.md 1.3, 2.3, 2.6, 6.5,
// 7.4). Runs on core-ctrl; no locks.
//
// A call of the AMF gets its messages in the SmResponse. Timers and notifications go through the
// EventQueue, so nobody is called back while a call is running; the AMF is called only from there
// and from modify() and release().
class SessionManager final : public Smf, public UpReportSink {
 public:
  // They live longer than this object, and it lives longer than its events in the queue.
  struct Peers {
    EventQueue& events;
    TimerWheel& timers;  // up to two timers for each session
    Udm& udm;
    SmPolicyControl& pcf;
    UserPlane& upf;
  };

  SessionManager(SmfConfig config, const Peers& peers);
  ~SessionManager() override;
  SessionManager(const SessionManager&) = delete;
  SessionManager& operator=(const SessionManager&) = delete;
  // Needed before the first session
  void set_amf(AmfN1N2* amf) { amf_ = amf; }
  void set_observer(SessionObserver* observer) { observer_ = observer; }

  // Smf. A create without a reference may also have a 5GSM STATUS as its n1, or none at all, if
  // the message is no correct PDU SESSION ESTABLISHMENT REQUEST (TS 24.501 V17.18.1 clause 7).
  CreateSmResponse create_sm_context(const CreateSmContext& request) override;
  SmResponse update_sm_context(SmContextRef ref, const UpdateSmContext& request) override;
  void release_sm_context(SmContextRef ref, SmReleaseCause cause) override;
  void n1n2_failed(SmContextRef ref, N1N2Failure failure) override;

  // UpReportSink
  void on_downlink_data(UpSessionId id, Qfi qfi) override;
  void on_error_indication(UpSessionId id) override;

  // For the owner of the dynamic flows. Null: no such session; valid until the next call that
  // is not const.
  const Session* find(SmContextRef ref) const;
  const Session* find(const PduSessionKey& key) const;
  std::vector<SmContextRef> sessions() const;

  // Starts a modification; the outcome comes from the EventQueue. invalid_state: a command is in
  // progress, the session is not established yet, or the gNB is setting up or releasing the tunnel
  // that the flows need (on_user_plane() tells the end). invalid_argument: empty, or without a
  // coding.
  Result<ModificationId> modify(SmContextRef ref, Modification modification);
  // Starts the network-requested release; without effect if the session is being released.
  Result<void> release(SmContextRef ref, nas::SmCause cause);
  // Changes PDRs and QERs. If the UPF refuses, its rules are unknown and the session is released.
  Result<void> update_rules(SmContextRef ref, const RuleUpdate& update);

 private:
  // What an event carries for its action
  struct Input {
    SmResponse* reply = nullptr;  // null: messages go through n1n2_transfer()
    nas::SmHeader header{};       // of the message of the UE; PTI 0: requested by the network
    bool ue_accepted = false;     // answer to a deferred command
    nas::SmCause cause = nas::SmCause::regular_deactivation;  // of a release or a REJECT
    std::optional<SmReleaseCause> amf_cause{};                // the AMF has released the context
    TunnelEvent tunnel = TunnelEvent::activate;               // for SmAction::tunnel
    AnReleaseCause an_cause = AnReleaseCause::other;          // of a deactivation
    GtpTunnel gnb{};
    const FlowList* accepted = nullptr;
    const FailedList* failed = nullptr;
    Procedure* procedure = nullptr;  // to be started
  };

  Session* session(SmContextRef ref);
  void erase_if_ended(SmContextRef ref);
  void run(Session& session, SmEvent event, const Input& input);
  void run(Session& session, TunnelEvent event, const Input& input);

  // From the outside to events
  void handle_n1(Session* session, BytesView n1, SmResponse& reply);
  void handle_n2(Session& session, const N2SmReport& report, SmResponse& reply);
  void handle_activation(Session& session, SmResponse& reply);
  void lose_gnb_command(Session& session, const Input& input);
  void handle_unreachable(Session& session);
  void handle_timer(SmContextRef ref, ModificationId procedure);
  void handle_setup_wait(SmContextRef ref, TimerWheel::Handle timer);
  bool take_late_answer(Session& session, bool modified);

  // Actions of the session
  void start_modification(Session& session, const Input& input);
  void join_deferred(Session& session, N1N2Status status);
  void start_release(Session& session, const Input& input);
  void note_gnb_answer(Session& session, const Input& input);
  void end_if_answered(Session& session, const Input& input);
  void repeat_command(Session& session);
  void finish_modification(Session& session);
  void cancel_modification(Session& session, ModificationOutcome outcome);
  void defer_modification(Session& session);
  void settle_deferred_command(Session& session, bool accepted);
  void report_end(const Session& session, std::vector<ModificationId> ids,
                  ModificationOutcome outcome);
  void reject_session(Session& session, const Input& input);
  void end_session(Session& session, const Input& input);

  // Actions of the user plane
  struct Closing {
    bool keep_gbr = false;
    bool keep_buffer = false;
    bool new_ul_teid = false;
  };
  void call_ue(Session& session, const Input& input);
  void open_tunnel(Session& session, const Input& input);
  void close_tunnel(Session& session, Closing closing);
  void call_ue_later(const Session& session);
  void start_setup_wait(Session& session);
  void release_tunnel(Session& session);
  void drop_flows(Session& session, const std::vector<Qfi>& flows);

  std::optional<std::chrono::seconds> back_off(nas::SmCause cause) const;
  Result<void> open_session(Session& session, const Admission& admission);
  N1N2Status send(Session& session, std::optional<Bytes> n1, std::optional<N2SmRequest> n2,
                  SmResponse* reply, OnIdle on_idle = OnIdle::page);
  Result<void> apply(Session& session, const RuleUpdate& update);
  void free_resources(Session& session, std::optional<SmReleaseCause> cause);
  void start_timer(Session& session);
  void stop_timer(Session& session);
  void post_expiry(const Session& session);
  void post_setup_wait(const Session& session);
  void notify(std::function<void(SessionObserver&)> call);

  const SmfConfig config_;
  EventQueue& events_;
  TimerWheel& timers_;
  Udm& udm_;
  SmPolicyControl& pcf_;
  UserPlane& upf_;
  AmfN1N2* amf_ = nullptr;
  SessionObserver* observer_ = nullptr;
  std::vector<Ipv4Pool> pools_;  // by dnn_index
  std::map<uint32_t, Session> sessions_;
  std::map<std::pair<std::string, uint8_t>, uint32_t> by_key_;
  std::unordered_map<uint32_t, uint32_t> by_up_id_;
  uint32_t last_ref_ = 0;
  uint32_t last_procedure_ = 0;
};

}  // namespace gstack::core::smf
