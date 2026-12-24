#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

// The state machine as a table: state x event -> action and the states it may lead to
// (core-network.md 2.3). Clauses are those of TS 24.501 V17.18.1.
namespace gstack::core::amf {

// 5GMM main states of the network, 5.1.3.2.3
enum class MmState : uint8_t {
  deregistered,
  common_procedure_initiated,
  registered,
  deregistered_initiated
};

// State of a NAS signalling connection: the main state with the procedure that waits for the UE.
enum class State : uint8_t {
  deregistered,          // no procedure; the UE is not verified or not registered
  identification,        // IDENTITY REQUEST, T3570
  authentication,        // AUTHENTICATION REQUEST, T3560
  security_mode,         // SECURITY MODE COMMAND, T3560
  voice_check,           // the REGISTRATION ACCEPT waits for VoiceSupport (core-network.md 1.3)
  accept_sent,           // REGISTRATION ACCEPT, T3550
  registered,            // no procedure
  configuration_update,  // CONFIGURATION UPDATE COMMAND, T3555
  deregistration         // DEREGISTRATION REQUEST, T3522
};
inline constexpr size_t kStates = 9;

constexpr MmState mm_state(State state) noexcept {
  switch (state) {
    case State::deregistered:
      return MmState::deregistered;
    case State::registered:
    case State::configuration_update:  // table 10.2.2, T3555
      return MmState::registered;
    case State::deregistration:
      return MmState::deregistered_initiated;
    default:
      return MmState::common_procedure_initiated;
  }
}

enum class Event : uint8_t {
  // Uplink messages that passed the rules of 4.4.4.3
  initial_registration,
  registration_update,  // mobility or periodic
  registration_complete,
  identity_response,
  authentication_response,
  authentication_failure,
  security_mode_complete,
  security_mode_reject,
  service_request,
  deregistration_request,
  deregistration_accept,
  configuration_update_complete,
  ul_nas_transport,
  mm_status,
  undecodable,
  // The timer of the procedure: expiries 1 to 4, and the fifth
  timer_expired,
  timer_exhausted,
  // N2
  context_ready,
  context_failed,
  key_updated,
  key_update_failed,
  release_requested,
  connection_lost,
  nas_not_delivered,
  // VoiceSupport has its answer.
  voice_known
};
inline constexpr size_t kEvents = 25;

enum class Action : uint8_t {
  undefined,  // no cell of the table
  ignore,
  start_registration,
  repeat_registration,        // ignored if it is the running one, else it replaces that one
  registration_after_accept,  // the same: the ACCEPT again; else it replaces the running one
  registration_instead,       // of the procedure of ConnectionProcedures that runs
  complete_registration,
  use_identity,
  check_response,
  handle_authentication_failure,
  complete_security_mode,
  abort_registration,           // SECURITY MODE REJECT
  drop_registration_and_serve,  // ends the registration first, then as `serve`
  deregister_after_accept,
  serve,  // ConnectionProcedures
  report_error,
  retransmit,
  give_up,
  procedure_failed,  // `serve` for the fifth expiry
  mark_context_ready,
  start_voice_check,
  release,
  lose_connection,
  accept_registration
};

// Set of states, with one bit more for "the connection is gone".
class Next {
 public:
  constexpr Next() noexcept = default;
  // NOLINTNEXTLINE(google-explicit-constructor)
  constexpr Next(State state) noexcept : bits_(bit(state)) {}
  static constexpr Next gone() noexcept {
    Next next;
    next.bits_ = 1U << kStates;
    return next;
  }
  constexpr bool contains(State state) const noexcept { return (bits_ & bit(state)) != 0; }
  constexpr bool may_be_gone() const noexcept { return (bits_ >> kStates & 1U) != 0; }
  friend constexpr Next operator|(Next a, Next b) noexcept {
    a.bits_ |= b.bits_;
    return a;
  }

 private:
  static constexpr uint32_t bit(State state) noexcept { return 1U << static_cast<unsigned>(state); }
  uint32_t bits_ = 0;
};

struct Transition {
  Action action = Action::undefined;
  Next next;
};
const Transition& transition(State state, Event event) noexcept;

}  // namespace gstack::core::amf
