#pragma once

#include <functional>
#include <memory>
#include <type_traits>
#include <unordered_map>
#include <vector>

#include "core/amf/gmm/guti.h"
#include "core/amf/gmm/procedures.h"
#include "core/nas/codec.h"

namespace gstack::core::amf {

// 5GMM of the network side: registration, identification, 5G AKA, security mode control, 5G-GUTI
// and the UE contexts (core-network.md 1.3, 2.3 to 2.5). What an unverified UE sends changes only
// its connection, never a context. Runs on core-ctrl; no locks.
class Gmm {
 public:
  // `config` passed validate(). The wheel has timers(config) free timers for this class.
  Gmm(GmmConfig config, Udm& udm, Ausf& ausf, Smf& smf, N2Port& n2, TimerWheel& wheel,
      RandomSource random = secure_random);
  ~Gmm();
  Gmm(const Gmm&) = delete;
  Gmm& operator=(const Gmm&) = delete;
  static constexpr uint32_t timers(const GmmConfig& config) noexcept { return 2 * config.max_ues; }

  // Needed before the first message; without `voice` there is no IMS voice.
  void set_procedures(ConnectionProcedures* procedures) noexcept { procedures_ = procedures; }
  void set_voice(VoiceSupport* voice) noexcept { voice_ = voice; }
  // Shutdown (core-network.md 7.2): new connections are released at once.
  void stop_accepting() noexcept { accepting_ = false; }

  // ---- amf/ngap: what comes from the gNB. Unknown connections are ignored: they may have been
  // closed meanwhile.
  void on_initial_ue_message(ConnectionId id, const InitialUeMessage& message);
  void on_uplink_nas(ConnectionId id, std::span<uint8_t> nas, const nas::Tai& tai);
  void on_nas_not_delivered(ConnectionId id, BytesView nas);
  void on_context_setup(ConnectionId id, bool success);
  void on_key_update(ConnectionId id, bool success);
  // One for each session of each request of N2Port; when the gNB does not answer, the failure or,
  // for a release, N2ReleaseResponse. Requests for the same session wait for the latter.
  void on_session_report(ConnectionId id, uint8_t pdu_session_id, const N2SmReport& report);
  void on_radio_capability(ConnectionId id, BytesView capability, BytesView for_paging);
  void on_radio_capability_check(ConnectionId id, bool ims_voice_supported);
  // UE CONTEXT RELEASE REQUEST; `cause` goes back in the command. This and the end of the
  // connection deactivate every session, not only those that the gNB lists (core-network.md 8.2).
  void on_release_request(ConnectionId id, NgapCause cause, AnReleaseCause sm_cause);
  // NG RESET or the end of the SCTP association
  void on_connection_lost(ConnectionId id);

  // ---- amf/service and amf/voice
  void voice_known(Connection& connection);
  // Protects the message as the connection needs it and sends it. false: the message was not sent
  // and the connection is closed, e.g. because the NAS COUNT is at its end.
  template <class Message>
  bool send(Connection& connection, const Message& message) {
    uint8_t pdu_session_id = 0;
    if constexpr (std::is_same_v<Message, nas::DlNasTransport>) {
      if (message.payload_type == nas::PayloadType::n1_sm_information && !message.cause) {
        pdu_session_id = message.pdu_session_id.value_or(0);
      }
    }
    return send_plain(connection, encoded(message), pdu_session_id);
  }
  // The same as the answer to a request, together with the user plane of `sessions` and, on a new
  // connection, the AS security context.
  template <class Message>
  bool send_with_resources(Connection& connection, const Message& message,
                           const std::vector<SessionSetup>& sessions) {
    return deliver(connection, encoded(message), sessions);
  }
  // The answer of the SMF for one session with N2 SM information; `n1` is a plain DL NAS TRANSPORT,
  // empty: none. The gNB has the AS security context of the UE: `access_stratum` is not `none`.
  // While the gNB releases the PDU session ID, the request waits.
  bool send_session_request(Connection& connection, uint8_t pdu_session_id, const Bytes& n1,
                            const N2SmRequest& n2);
  // Sends a command, enters `state` and repeats the command until finish_procedure().
  template <class Message>
  bool start_procedure(Connection& connection, State state, const Message& message,
                       std::chrono::seconds period) {
    return start_plain_procedure(connection, state, encoded(message), period);
  }
  void finish_procedure(Connection& connection, State next);
  // Asks the SMF to open the user plane. `failed` gets the sessions that stay without one.
  std::vector<SessionSetup> activate(UeContext& ue, nas::PduSessionSet sessions,
                                     nas::PduSessionSet& failed);
  // Releases the NG connection; the UE becomes CM-IDLE.
  void close(Connection& connection, NgapCause cause, AnReleaseCause sm_cause);
  // Ends a session at the SMF and, if the UE is connected, at the gNB; the UE gets no message.
  // Without such a session nothing happens.
  void end_session(UeContext& ue, uint8_t pdu_session_id, SmReleaseCause cause);
  // RM-DEREGISTERED: releases the sessions, keeps 5G-GUTI and security context. The caller closes
  // the connection.
  void deregister(UeContext& ue, SmReleaseCause cause);
  // A new 5G-GUTI for the UE; it stays valid together with `used`, the one the UE has.
  nas::Guti assign_guti(UeContext& ue, const std::optional<nas::Guti>& used);
  void confirm_guti(UeContext& ue);

  // `visit` may close the connection of the UE and de-register it.
  void for_each_registered(const std::function<void(UeContext&)>& visit);
  Connection* find(ConnectionId id) const;
  UeContext* find(const Supi& supi) const;
  UeContext* find(const nas::STmsi& s_tmsi) const { return gutis_.find(s_tmsi); }
  size_t connection_count() const noexcept { return connections_.size(); }
  size_t registered_count() const noexcept { return registered_; }
  const GmmConfig& config() const noexcept { return config_; }

 private:
  struct InitialNas;
  struct Input;
  class Scope;

  template <class Message>
  static Bytes encoded(const Message& message) {
    Bytes plain;
    const Result<void> result = nas::append(message, plain);
    GSTACK_ASSERT(result && "a downlink NAS message has no coding");
    return plain;
  }

  // Uplink
  void receive(Connection& c, std::span<uint8_t> pdu);
  void dispatch(Connection& c, std::span<uint8_t> pdu, const UnprotectedNas& nas);
  template <class Message>
  InitialNas resolve(Connection& c, std::span<uint8_t> pdu, const UnprotectedNas& nas,
                     const Message& message);
  void attach(Connection& c, UeContext& ue);

  // State machine
  void handle(Connection& c, const Input& in);
  void perform(Connection& c, Action action, const Input& in);
  static bool mark_context_ready(Connection& c);
  void serve(Connection& c, const Input& in);
  void transport(Connection& c, const nas::UlNasTransport& message);
  void report_error(Connection& c, const Input& in);
  // NOLINTNEXTLINE(bugprone-exception-escape)
  static void on_timer(void* connection, uint32_t) noexcept;
  void start_timer(Connection& c, std::chrono::seconds period);
  void retransmit(Connection& c);
  void give_up(Connection& c);
  // Ends the registration, 5G AKA or security mode control that runs.
  void cancel(Connection& c, AbandonReason reason);
  void drop(Connection& c, AnReleaseCause sm_cause);

  // Downlink
  std::optional<Bytes> protect(Connection& c, const Bytes& plain, uint8_t pdu_session_id = 0);
  bool send_plain(Connection& c, const Bytes& plain, uint8_t pdu_session_id = 0);
  bool deliver(Connection& c, const Bytes& plain, std::vector<SessionSetup> requested);
  void release_at_gnb(UeContext& ue, nas::PduSessionSet ended);
  void release_sessions(Connection& c, const Bytes& nas,
                        const std::vector<SessionRelease>& releases);
  bool start_plain_procedure(Connection& c, State state, Bytes plain, std::chrono::seconds period);

  // Identification, 5G AKA, security mode control: security_procedures.cpp
  void identify(Connection& c);
  void use_identity(Connection& c, const nas::IdentityResponse& response);
  void authenticate(Connection& c, SuciOrSupi id, const std::optional<ResyncInfo>& resync = {});
  void challenge(Connection& c);
  static bool answers_replaced_challenge(Connection& c, const std::optional<Key128>& res_star);
  void check_response(Connection& c, const nas::AuthenticationResponse& response);
  void refuse_response(Connection& c);
  void handle_authentication_failure(Connection& c, const nas::AuthenticationFailure& failure);
  void abandon(Connection& c, AbandonReason reason);
  void reject_authentication(Connection& c);
  void fail_authentication(Connection& c, nas::MmCause cause);
  void rekey_if_needed(Connection& c);
  void command_security_mode(Connection& c, const Supi& supi, const Key256& kseaf);
  void complete_security_mode(Connection& c, const nas::SecurityModeComplete& message,
                              uint32_t ul_count);
  void refuse_security_mode(Connection& c, const nas::SecurityModeReject& message);

  // Registration: registration.cpp
  struct SecurityChoice {
    nas::UeSecurityCapability capability;
    SelectedAlgorithms algorithms;
  };
  // For a 5G AKA with the UE, which is `known` or not. Empty: the request is to be rejected.
  std::optional<SecurityChoice> choose_security(ConnectionId id,
                                                const nas::RegistrationRequest& request,
                                                const UeContext* known) const;
  void start_registration(Connection& c, InitialNas& in);
  void evaluate_registration(Connection& c);
  void send_accept(Connection& c);
  void complete_registration(Connection& c);
  void reject(Connection& c, nas::MmCause cause);
  nas::GprsTimer back_off() const;

  // Contexts
  UeContext& context_of(const Supi& supi);
  void forget(UeContext& ue);
  static void on_unreachable(void* ue, uint32_t) noexcept;
  static void on_implicit_deregistration(void* ue, uint32_t) noexcept;

  const GmmConfig config_;
  const std::string snn_;
  const nas::Plmn plmn_;
  Udm& udm_;
  Ausf& ausf_;
  Smf& smf_;
  N2Port& n2_;
  TimerWheel& wheel_;
  const RandomSource random_;
  ConnectionProcedures* procedures_ = nullptr;
  VoiceSupport* voice_ = nullptr;
  bool accepting_ = true;
  size_t reserved_ = 0;  // see Registration::place

  GutiTable gutis_;
  std::unordered_map<std::string, std::unique_ptr<UeContext>> contexts_;  // by IMSI
  std::unordered_map<uint64_t, std::unique_ptr<Connection>> connections_;
  size_t registered_ = 0;
  // What ended during a call stays alive until the outermost one returns.
  std::vector<std::unique_ptr<Connection>> closed_;
  std::vector<std::unique_ptr<UeContext>> forgotten_;
  int depth_ = 0;
};

}  // namespace gstack::core::amf
