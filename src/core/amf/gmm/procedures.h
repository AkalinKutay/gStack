#pragma once

#include "core/amf/gmm/ue_context.h"
#include "core/nas/messages.h"

// The parts of the AMF that the state machine calls for what is not registration or security.
namespace gstack::core::amf {

// Service request, de-registration, configuration update, paging and the transport of 5GSM
// messages; implemented by amf/service. The table in state.cpp says in which states an event comes
// here. `connection.ue` is null as long as the UE is not verified (TS 24.501 V17.18.1 4.4.4.3); if
// there is one, the message is its own.
class ConnectionProcedures {
 public:
  virtual ~ConnectionProcedures() = default;

  // A verified UE that is registered is in `registered`. In every other case the answer is
  // SERVICE REJECT with #9.
  virtual void on_service_request(Connection&, const nas::ServiceRequest&) = 0;
  // Ends with Gmm::close(), except for the collision in `deregistration` (5.5.2.3.5 c).
  virtual void on_deregistration_request(Connection&, const nas::UeDeregistrationRequest&) = 0;
  virtual void on_deregistration_accept(Connection&) = 0;
  virtual void on_configuration_update_complete(Connection&) = 0;
  // Fifth expiry of T3522 or T3555; `state` was left.
  virtual void on_procedure_failed(Connection&, State state) = 0;
  // The UE started a registration meanwhile; `state` was left.
  virtual void on_procedure_aborted(Connection&, State state) = 0;
  // For registered UEs only. A PDU session ID in the message is 1 to 15 (7.3.2 c). Of 5GSM messages
  // (core-network.md 8.2):
  // - Gmm::end_session(replaced) comes before a second create_sm_context() with the same key.
  // - A CreateSmResponse without `ref` has a REJECT, a 5GSM STATUS or no message at all.
  // - N2 SM information goes to the gNB with Gmm::send_session_request().
  virtual void on_ul_nas_transport(Connection&, const nas::UlNasTransport&) = 0;
  // The UE did not get a DL NAS TRANSPORT with a message of the SMF for this session (TS 38.413
  // V17.15.0 8.6.4). The session may have ended meanwhile.
  virtual void on_nas_not_delivered(Connection&, uint8_t pdu_session_id) = 0;
  // About the present session of this ID, if there is one; reports about the one before it do not
  // come here. What the SMF answers goes back to the gNB, also after N2ReleaseResponse (TS 23.527
  // V17.6.0 5.3.2.1).
  virtual void on_session_report(Connection&, uint8_t pdu_session_id, const N2SmReport&) = 0;

  // Sessions whose user plane the network wants (core-network.md 8.2, OnIdle::page). The
  // REGISTRATION ACCEPT activates them together with those of the Uplink data status.
  virtual nas::PduSessionSet wanted_sessions(const UeContext&) = 0;
  // The first message for a session that is being activated, as a plain DL NAS TRANSPORT; empty:
  // none. `n1` is the one the SMF gave with the activation, it comes after those kept before.
  virtual Bytes first_message(UeContext&, uint8_t pdu_session_id, std::optional<Bytes> n1) = 0;
  // The session is gone while the UE stays registered; so is what was kept for it.
  virtual void on_session_ended(UeContext&, uint8_t pdu_session_id) = 0;
  // A 5GSM message that the SMF gave without resources for the session, which may have ended just
  // before. It goes to the UE with the next chance, after the REGISTRATION ACCEPT.
  virtual void keep_message(UeContext&, uint8_t pdu_session_id, Bytes n1) = 0;

  // The UE has to register again to get another IMS voice indication: CONFIGURATION UPDATE COMMAND
  // with "registration requested", after paging if it is idle, and later if another procedure runs
  // (core-network.md 2.5). For registered UEs; called by amf/voice.
  virtual void request_registration(UeContext&) = 0;

  // The registration is finished; what was kept for the UE can go.
  virtual void on_connected(Connection&) = 0;
  // The connection of the UE is gone. Its sessions are deactivated.
  virtual void on_idle(UeContext&) = 0;
  // The UE is no longer registered. Its sessions are released. Not the place to close its
  // connection: whoever de-registers it may still have an answer to send.
  virtual void on_deregistered(UeContext&) = 0;
};

// IMS voice of core-network.md 1.3 and 2.5; implemented by amf/voice.
class VoiceSupport {
 public:
  virtual ~VoiceSupport() = default;
  // true: the REGISTRATION ACCEPT waits for the check of the radio capability.
  virtual bool needs_check(const UeContext&) = 0;
  // AS security is active. Ends with Gmm::voice_known(), at once or later.
  virtual void start_check(Connection&) = 0;
  // The registration ended while the check was running.
  virtual void cancel_check(Connection&) = 0;
  // UE RADIO CAPABILITY CHECK RESPONSE
  virtual void on_check_response(Connection&, bool ims_voice_supported) = 0;
  // IMS-VoPS-3GPP of the REGISTRATION ACCEPT
  virtual bool grant(const UeContext&) = 0;
};

}  // namespace gstack::core::amf
