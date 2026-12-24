#pragma once

#include <cstddef>
#include <cstdint>

// Transition tables of a PDU session (core-network.md 2.3). Clauses without a document number are
// those of TS 24.501 V17.18.1. A message from outside becomes one or more events; the session
// manager runs them through the tables in order.
namespace gstack::core::smf {

// 5GSM sublayer states of the network, 6.1.3.3. `establishing` is the first part of PDU SESSION
// ACTIVE: the ACCEPT is on its way and the gNB may still refuse the session (6.4.1.7 e).
enum class SmState : uint8_t {
  inactive,
  establishing,
  active,
  modification_pending,
  inactive_pending
};
inline constexpr size_t kSmStates = 5;

enum class SmEvent : uint8_t {
  // From the UE
  establishment_request,  // for a session that exists; a new one has no state yet
  modification_request,
  release_request,
  release_complete,  // these three answer the command in progress
  modification_complete,
  modification_command_reject,
  deferred_command_answered,  // COMPLETE or COMMAND REJECT for the oldest deferred command
  unmatched_answer,           // the PTI is not that of a command in progress
  session_unknown_to_ue,      // 5GSM STATUS after which the session is released locally, 6.5.3
  command_refused,            // 5GSM STATUS that ends the procedure in progress, 6.5.3
  // From the gNB
  setup_response,
  setup_failure,
  command_accepted_by_gnb,  // these two answer the N2 part of the command in progress
  command_refused_by_gnb,
  release_response,
  flows_released,
  resources_released,
  // From the AMF
  activate,
  deactivate,
  context_released,
  paging_failed,
  command_undelivered,
  // From the UPF
  downlink_data,
  error_indication,
  // T3591 in modification_pending, T3592 in inactive_pending
  timer_expired,
  timer_expired_finally,  // the fifth time
  // Of the SMF itself
  command_lost,      // the connection that carried the command is gone
  command_deferred,  // the AMF keeps it until the UE connects for another reason
  procedure_done,    // UE and gNB have answered
  modify,
  release
};
inline constexpr size_t kSmEvents = static_cast<size_t>(SmEvent::release) + 1;

enum class SmAction : uint8_t {
  undefined,
  ignore,
  tunnel,  // the event belongs to the second table
  refuse_unknown_session,
  refuse_establishment,
  refuse_modification,
  report_pti_mismatch,
  start_modification,
  start_release,
  note_ue_answer,
  note_gnb_answer,
  repeat_command,
  finish_modification,
  cancel_modification,
  defer_modification,
  settle_deferred_command,
  reject_session,
  end_session
};

struct SmTransition {
  SmAction action = SmAction::undefined;
  SmState next = SmState::inactive;
};
SmTransition transition(SmState, SmEvent) noexcept;

// N3 tunnel and the resources of the gNB, for establishing, active and modification_pending. In
// every state but `open` the UPF buffers downlink packets.
enum class TunnelState : uint8_t {
  closed,
  paging,   // the AMF pages the UE and will ask for the setup (activate)
  opening,  // the gNB has the setup request
  open,
  reopening,  // the gNB is releasing a tunnel it does not know any more; then a new setup
  refused     // the gNB has not set the tunnel up; downlink data waits before it asks again
};
inline constexpr size_t kTunnelStates = 6;

enum class TunnelEvent : uint8_t {
  setup_accepted,
  setup_unusable,  // accepted without the default flow or without a valid tunnel
  setup_failed,
  release_done,
  flows_released,
  default_flow_released,
  resources_released,
  activate,
  deactivate,
  paging_failed,
  downlink_data,
  error_indication,
  setup_sent,  // these two are the answers of the AMF to a transfer
  ue_paged,
  wait_over  // of `refused`
};
inline constexpr size_t kTunnelEvents = static_cast<size_t>(TunnelEvent::wait_over) + 1;

enum class TunnelAction : uint8_t {
  undefined,
  ignore,
  call_ue,        // setup request through the AMF, which pages an idle UE
  call_for_data,  // the same if downlink data waits
  offer_setup,    // setup request as the answer to the AMF
  restart_setup,  // the same, but packets still go to the old tunnel
  forward,
  refuse_setup,  // the gNB releases what it has set up
  close,
  replace_tunnel,  // close, and the gNB must not use the old UL TEID again
  release_tunnel,
  drop_flows
};

struct TunnelTransition {
  TunnelAction action = TunnelAction::undefined;
  TunnelState next = TunnelState::closed;
};
TunnelTransition transition(TunnelState, TunnelEvent) noexcept;

}  // namespace gstack::core::smf
